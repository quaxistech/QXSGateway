#include "execution/http_engine.hpp"
#include "execution/http_response.hpp"
#include "exchanges/http_policy.hpp"
#include <algorithm>
#include <array>
#include <condition_variable>
#include <list>
#include <random>
#include <thread>

namespace quaxis::gateway::execution {
    namespace {
        using namespace std::chrono_literals;
        using Wall=std::chrono::system_clock;
        using Ms=std::chrono::milliseconds;
        // Отдельный wake gate: callback может выполняться inline внутри
        // submit/stop_callback. Он не захватывает mutex очереди диспетчера.
        using Wake=QuotaWake;
        struct Notify {std::shared_ptr<Wake> wake;void operator()() const noexcept {wake->signal();}};
        struct Waiter {
            Caller caller;
            std::promise<HttpResult> promise;
            std::stop_callback<Notify> notify;
            Waiter(Caller c,std::shared_ptr<Wake> wake)
                :caller(std::move(c)),notify(caller.stop,Notify{std::move(wake)}){}
        };
        struct Completed {
            WireOutcome outcome;
            Clock::time_point received;
            Wall::time_point wall_received;
        };
        struct Job {
            catalog::ResolvedOperation resolved;
            catalog::PreparedHttp prepared;
            QuotaContext quota;
            std::string key,principal;
            std::size_t bytes;
            Clock::time_point deadline,next;
            std::vector<std::unique_ptr<Waiter>> waiters;
            std::stop_source stop;
            std::mutex completion_mutex;
            std::optional<Completed> completion;
            Clock::time_point started{};
            Wall::time_point wall_started{};
            bool active=false,possibly_sent=false,quota_wait=false;
            bool active_control=false;
            bool control()const noexcept{return std::ranges::any_of(waiters,[](const auto& w){return w->caller.control;});}
            std::uint64_t ticket=0;
            std::size_t attempts=0;
            Job(catalog::ResolvedOperation r,catalog::PreparedHttp p,QuotaContext q,std::string k,
                std::string principal_id,std::size_t b,Clock::time_point end)
                :resolved(std::move(r)),prepared(std::move(p)),quota(std::move(q)),key(std::move(k)),
                 principal(std::move(principal_id)),bytes(b),deadline(end),next(Clock::now()){}
        };
        HttpResult failure(Status s,std::size_t attempts=0,bool possible=false) {
            HttpResult r;r.status=s;r.attempts=attempts;
            r.delivery=possible?DeliveryState::possibly_sent:DeliveryState::not_sent;return r;
        }
        bool reusable(const catalog::PreparedHttp& p) {
            return p.method==catalog::Method::get||p.method==catalog::Method::head;
        }
        std::string wire_key(const catalog::PreparedHttp& p) {
            // Length-prefix предотвращает коллизии на произвольном query/body.
            std::string key;
            const auto part=[&](std::string_view s){key+=std::to_string(s.size());key+=':';key+=s;};
            part(p.identity.exchange);part(p.identity.profile);part(p.identity.catalog_revision);part(p.identity.id);
            part(p.origin);part(p.path);part(p.query);part(p.body);part(p.content_type);
            for(const auto& [n,v]:p.headers){part(n);part(v);}return key;
        }
        std::size_t request_size(const catalog::PreparedHttp& p,const std::string& key) {
            std::size_t bytes=key.size()+p.origin.size()+p.path.size()+p.query.size()+p.body.size()+p.content_type.size();
            for(const auto& [n,v]:p.headers)bytes+=n.size()+v.size();
            return bytes+1024; // логический бюджет структур; не строгий RSS.
        }
        bool valid_options(const HttpOptions& o) {
            return valid_identifier(o.egress)&&!o.enabled_operations.empty()&&o.enabled_operations.size()<=10000&&o.max_pending>0&&o.max_pending<=65536&&o.max_per_principal>0&&
                o.max_per_principal<=o.max_pending&&o.max_active>0&&o.max_active<=128&&
                o.max_per_origin>0&&o.max_per_origin<=o.max_active&&o.max_request_bytes>0&&
                o.max_request_bytes<=2U*1024U*1024U&&o.max_response_bytes>0&&
                o.max_response_bytes<=16U*1024U*1024U&&o.max_queue_bytes>=1024&&
                o.max_queue_bytes<=128U*1024U*1024U&&o.max_cache_bytes<=128U*1024U*1024U&&
                o.max_cache_entries<=4096&&o.max_timeout>=1ms&&o.max_timeout<=60s&&o.retries<=2;
        }
        Status prepare_error(catalog::PrepareIssue e) {
            using I=catalog::PrepareIssue;
            switch(e){
            case I::unknown_operation:case I::unsupported:return Status::unsupported_operation;
            case I::invalid_parameters:case I::indeterminate_precision:return Status::invalid_request;
            case I::resource_limit:case I::memory_limit:return Status::overloaded;
            }return Status::internal_error;
        }
    }
    struct HttpEngine::Impl {
        struct CacheEntry {HttpResult result;Clock::time_point at,expires;std::size_t bytes;};
        const catalog::MultiRevision::Ptr snapshot;
        const HttpOptions options;
        const std::shared_ptr<RateLimiter> limiter;
        std::unique_ptr<Transport> transport;
        std::shared_ptr<Wake> wake=std::make_shared<Wake>();
        mutable std::mutex mutex;
        std::list<std::shared_ptr<Job>> jobs;
        std::map<std::string,std::size_t,std::less<>> principals;
        std::map<std::string,CacheEntry,std::less<>> cache;
        HttpStats stats;
        std::string last_principal;
        std::array<Clock::time_point,2> last_bybit_ban_{};
        bool closed=false;
        std::mt19937_64 random{std::random_device{}()};
        std::jthread worker;
        Impl(catalog::MultiRevision::Ptr s,HttpOptions o,std::shared_ptr<RateLimiter> l,std::unique_ptr<Transport> t)
            :snapshot(std::move(s)),options(std::move(o)),limiter(std::move(l)),transport(std::move(t)){}
        void start(){last_principal.reserve(128);worker=std::jthread([this]{run();});}
        void prune_cache(Clock::time_point now){
            for(auto i=cache.begin();i!=cache.end();){
                if(i->second.expires<=now){stats.cache_bytes-=i->second.bytes;i=cache.erase(i);}else ++i;
            }
        }
        void save_cache(const Job& j,const HttpResult& r,Clock::time_point now) {
            const auto ttl=j.resolved.operation->cache_ttl;
            if(r.status!=Status::ok||!r.payload||!ttl||!j.prepared.identity.cacheable||
                !reusable(j.prepared)||exchanges::is_server_time(j.prepared.identity.id)||options.max_cache_entries==0)return;
            const auto bytes=r.payload->raw.size()+j.key.size()+4096;
            if(bytes>options.max_cache_bytes)return;
            if(auto i=cache.find(j.key);i!=cache.end()){stats.cache_bytes-=i->second.bytes;cache.erase(i);}
            while(!cache.empty()&&(cache.size()>=options.max_cache_entries||bytes>options.max_cache_bytes-stats.cache_bytes)){
                auto oldest=std::min_element(cache.begin(),cache.end(),[](const auto& a,const auto& b){return a.second.at<b.second.at;});
                stats.cache_bytes-=oldest->second.bytes;cache.erase(oldest);
            }
            // Cache age от приёма ответа, не от чтения клиентом.
            cache.emplace(j.key,CacheEntry{r,now,now+*ttl,bytes});stats.cache_bytes+=bytes;
        }
        void finish_waiter(Waiter& w,HttpResult result) {
            w.promise.set_value(std::move(result));
            auto i=principals.find(w.caller.principal);
            if(i!=principals.end()&&--i->second==0)principals.erase(i);
            --stats.pending;++stats.completed;
        }
        void finish(Job& j,const HttpResult& result) {
            for(auto& w:j.waiters)finish_waiter(*w,result);
            j.waiters.clear();
        }
        void cancel_waiters(Job& j,Clock::time_point now) {
            for(auto i=j.waiters.begin();i!=j.waiters.end();){
                auto& w=**i;
                if(closed||w.caller.stop.stop_requested()||now>=w.caller.deadline){
                    const bool cancel=closed||w.caller.stop.stop_requested();
                    auto r=failure(cancel?Status::unavailable:(j.quota_wait?Status::rate_limited:Status::timeout),j.attempts,j.possibly_sent||j.active);
                    if(cancel)r.cause=std::make_error_code(std::errc::operation_canceled);
                    finish_waiter(w,std::move(r));i=j.waiters.erase(i);
                }else ++i;
            }
            if(j.waiters.empty())j.stop.request_stop();
        }
        void process_completion(Job& j,Completed completion) {
            j.active=false;--stats.active;
            const auto now=Clock::now();
            if(auto released=limiter->complete_live(j.ticket);!released)closed=true;
            j.ticket=0;
            // Re-evaluate reservations after actual completion; earlier
            // pending estimates may have become finite. Rate history remains.
            for(auto& waiting:jobs)if(waiting->quota_wait){waiting->next=now;waiting->quota_wait=false;}
            auto inspected=inspect_response(j.resolved,std::move(completion.outcome),options.max_response_bytes,
                j.started,completion.received,j.wall_started,completion.wall_received);
            auto& result=inspected.result;result.attempts=j.attempts;
            j.possibly_sent=j.possibly_sent||result.delivery!=DeliveryState::not_sent;
            if(j.possibly_sent&&result.delivery==DeliveryState::not_sent)result.delivery=DeliveryState::possibly_sent;
            // Public reads have no UID bucket. A provider UID error must not
            // suppress unrelated requests on this egress.
            if(inspected.uid_only)inspected.retry=false;
            else if(inspected.cooldown){
                const auto until=now+*inspected.cooldown;
                auto blocked=inspected.banned?limiter->ban_live(j.quota,until):limiter->block_live(j.quota,until);
                if(!blocked){
                    // Невозможно сохранить ban state -> закрыть admission.
                    closed=true;result.status=Status::internal_error;inspected.retry=false;
                }
            }
            cancel_waiters(j,Clock::now());
            if(j.waiters.empty())return;
            // Только явно safe read, GET/HEAD. Ошибка неизвестного code не
            // считается transient. Каждый retry вновь расходует quota.
            if(!closed&&inspected.retry&&j.resolved.operation->safe_read_retry&&reusable(j.prepared)&&j.attempts<=options.retries){
                const auto cap=250LL*(1LL<<static_cast<unsigned>(j.attempts-1));
                std::uniform_int_distribution<long long> jitter(cap/2,cap);
                auto delay=Ms(jitter(random));if(inspected.cooldown)delay=std::max(delay,*inspected.cooldown);
                if(now+delay<j.deadline){j.next=now+delay;return;}
            }
            save_cache(j,result,completion.received);finish(j,result);
        }
        std::shared_ptr<Job> select(Clock::time_point now) {
            std::shared_ptr<Job> first,alternative,control;
            const auto reserve=options.control_reserve&&options.max_active>1?std::size_t{1}:std::size_t{0};
            std::size_t normal_active=0,control_active=0;
            for(const auto& j:jobs)if(j->active){if(j->active_control)++control_active;else ++normal_active;}
            for(const auto& j:jobs){
                if(j->active||j->waiters.empty()||j->next>now)continue;
                std::size_t origin_active=0;
                for(const auto& other:jobs)if(other->active&&other->prepared.origin==j->prepared.origin)++origin_active;
                if(origin_active>=options.max_per_origin)continue;
                if(j->control()){if(!options.control_reserve||control_active==0){if(!control)control=j;}continue;}
                if(normal_active>=options.max_active-reserve)continue;
                if(!first||j->principal<first->principal)first=j;
                if(j->principal>last_principal&&(!alternative||j->principal<alternative->principal))alternative=j;
            }
            return control?control:alternative?alternative:first;
        }
        void send(std::shared_ptr<Job> j,std::unique_lock<std::mutex>& lock) {
            // j остаётся владеющим объектом и при отмене всех consumers.
            const auto now=Clock::now();
            if(now>=j->deadline){finish(*j,failure(Status::timeout,j->attempts,j->possibly_sent));return;}
            auto decision=limiter->reserve_live(j->quota,j->prepared.charges,wake);
            if(!decision){finish(*j,failure(decision.error()==LimitIssue::exhausted_resources?Status::overloaded:Status::config_error,j->attempts,j->possibly_sent));return;}
            if(!decision->admitted){
                if(!decision->pending&&decision->next>=j->deadline)finish(*j,failure(Status::rate_limited,j->attempts,j->possibly_sent));
                else {j->next=std::min(decision->next,j->deadline);j->quota_wait=true;}
                return;
            }
            j->ticket=decision->ticket;j->quota_wait=false;
            last_principal=j->principal;j->started=now;j->wall_started=Wall::now();
            j->active=true;++stats.active;++stats.dispatches;++j->attempts;
            if(j->attempts>1)++stats.retries;
            const bool control=j->control();j->active_control=control;
            lock.unlock();
            std::expected<void,WireFailure> admission;
            try {
                Transport::Completion done=[j,w=wake](WireOutcome outcome){
                    {std::lock_guard guard(j->completion_mutex);
                    j->completion.emplace(Completed{std::move(outcome),Clock::now(),Wall::now()});}
                    w->signal();
                };
                if(control)admission=transport->send_control(j->prepared,j->deadline,j->stop.get_token(),std::move(done));
                else admission=transport->send(j->prepared,j->deadline,j->stop.get_token(),std::move(done));
            } catch(...) {
                // Контракт Transport: исключение не допускается после
                // принятия. QXS adapter перехватывает allocation failures.
                admission=std::unexpected(WireFailure{Status::internal_error,DeliveryState::possibly_sent,{},false});
            }
            lock.lock();
            if(!admission){
                process_completion(*j,Completed{std::unexpected(admission.error()),Clock::now(),Wall::now()});
            }
        }
        void run() noexcept {
            try {
                for(;;){
                    auto next=Clock::now()+24h;
                    {
                        std::unique_lock lock(mutex);
                        auto now=Clock::now();prune_cache(now);
                        constexpr std::array<std::string_view,2> envs{"live","demo"};
                        std::optional<Clock::time_point> quarantine_until;
                        bool ban_check_failed=false;
                        for(std::size_t idx=0;idx<envs.size();++idx){
                            const auto ban=limiter->banned_until_live(
                                QuotaContext{"bybit",std::string(envs[idx]),options.egress,{},{},{},{}});
                            if(!ban){ban_check_failed=true;break;}
                            if(*ban&&**ban>last_bybit_ban_[idx]){
                                last_bybit_ban_[idx]=**ban;
                                quarantine_until=quarantine_until?std::max(*quarantine_until,**ban):**ban;
                            }
                        }
                        if(ban_check_failed){
                            closed=true;
                            lock.unlock();
                            transport->quarantine_exchange("bybit",now+10min);
                            lock.lock();
                        }else if(quarantine_until){
                            const auto until=*quarantine_until;
                            lock.unlock();
                            transport->quarantine_exchange("bybit",until);
                            lock.lock();
                        }
                        for(auto i=jobs.begin();i!=jobs.end();){
                            auto& j=**i;
                            // Сначала локальная отмена/дедлайн consumer;
                            // upstream completion всё равно учитывается в limiter.
                            cancel_waiters(j,now);
                            if(j.active){
                                std::optional<Completed> done;
                                {std::lock_guard guard(j.completion_mutex);done.swap(j.completion);}
                                if(done)process_completion(j,std::move(*done));
                            }
                            if(j.waiters.empty()&&!j.active){stats.queue_bytes-=j.bytes;i=jobs.erase(i);continue;}
                            for(const auto& w:j.waiters)next=std::min(next,w->caller.deadline);
                            ++i;
                        }
                        if(closed&&jobs.empty())break;
                        if(!closed&&stats.active<options.max_active){
                            if(auto j=select(Clock::now())){send(std::move(j),lock);continue;}
                            for(const auto& j:jobs)if(!j->active&&!j->waiters.empty()&&j->next>now)next=std::min(next,j->next);
                        }
                        // Нет busy loop для готового Job при заполненном
                        // per-origin/active limit: ждём completion/deadline.
                    }
                    if(wake->wait(next)){
                        std::lock_guard lock(mutex);
                        for(auto& job:jobs)if(job->quota_wait)job->next=Clock::now();
                    }
                }
            } catch(...) {
                // Fail closed; при исключении в обработке ответа ни один
                // принятый future не остаётся без результата. Callback держит
                // собственный Job, не this, до остановки транспорта.
                std::lock_guard lock(mutex);closed=true;
                for(auto& j:jobs){j->stop.request_stop();finish(*j,failure(Status::internal_error,j->attempts,j->active||j->possibly_sent));}
                jobs.clear();stats.active=0;stats.queue_bytes=0;
            }
            transport->request_stop();
        }
    };
    HttpEngine::HttpEngine(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
    std::expected<std::unique_ptr<HttpEngine>,Status> HttpEngine::create(catalog::MultiRevision::Ptr s,HttpOptions o,
        std::shared_ptr<RateLimiter> l,std::unique_ptr<Transport> t) {
        if(!s||!l||!t||!valid_options(o))return std::unexpected(Status::config_error);
        try {
            auto impl=std::make_unique<Impl>(std::move(s),std::move(o),std::move(l),std::move(t));
            if(!impl->limiter->register_ban_wake(impl->wake))return std::unexpected(Status::overloaded);
            auto engine=std::unique_ptr<HttpEngine>(new HttpEngine(std::move(impl)));
            engine->impl_->start();return engine;
        }catch(...){return std::unexpected(Status::internal_error);}
    }
    HttpEngine::~HttpEngine(){shutdown();}
    std::expected<std::future<HttpResult>,Status> HttpEngine::submit(std::string_view id,std::string_view params,Caller caller) {
        auto& self=*impl_;
        const auto reject=[&](Status s)->std::expected<std::future<HttpResult>,Status>{std::lock_guard lock(self.mutex);++self.stats.rejected;return std::unexpected(s);};
        const auto now=Clock::now();
        if(!valid_identifier(caller.principal)||!valid_identifier(id)||caller.deadline>now+self.options.max_timeout||
            (caller.max_age&&(*caller.max_age<0ms||*caller.max_age>24h)))return reject(Status::invalid_request);
        if(caller.stop.stop_requested())return reject(Status::unavailable);
        if(caller.deadline<=now)return reject(Status::timeout);
        try {
            if(!self.options.enabled_operations.contains(id))return reject(Status::access_denied);
            auto resolved=self.snapshot->resolve(id);if(!resolved)return reject(Status::unsupported_operation);
            using Coverage=catalog::Coverage;
            if(resolved->operation->coverage==Coverage::deprecated||resolved->operation->coverage==Coverage::no_documented_api||
                resolved->operation->coverage==Coverage::access_required)return reject(Status::unsupported_operation);
            auto prepared=catalog::prepare_public_http(*resolved->revision,id,params,self.options.max_request_bytes);
            if(!prepared)return reject(prepare_error(prepared.error()));
            // Только idempotent public GET/HEAD; signed/public POST потребует
            // отдельной подтверждённой семантики и admission policy.
            if(!reusable(*prepared)||prepared->charges.empty()||prepared->identity.environment==Environment::unspecified||
                std::ranges::any_of(prepared->charges,[](const auto& q){return q.scope!=catalog::Scope::ip;}))
                return reject(Status::unsupported_operation);
            if(resolved->operation->timeout)caller.deadline=std::min(caller.deadline,now+*resolved->operation->timeout);
            auto key=wire_key(*prepared);const auto bytes=request_size(*prepared,key);
            auto waiter=std::make_unique<Waiter>(std::move(caller),self.wake);auto future=waiter->promise.get_future();
            std::lock_guard lock(self.mutex);
            const auto denied=[&](Status s)->std::expected<std::future<HttpResult>,Status>{++self.stats.rejected;return std::unexpected(s);};
            if(self.closed||waiter->caller.stop.stop_requested())return denied(Status::unavailable);
            const auto admission_time=Clock::now();if(waiter->caller.deadline<=admission_time)return denied(Status::timeout);
            self.prune_cache(admission_time);
            if(waiter->caller.max_age){
                if(auto i=self.cache.find(key);i!=self.cache.end()&&admission_time-i->second.at<=*waiter->caller.max_age){
                    auto r=i->second.result;r.cached=true;r.attempts=0;r.delivery=DeliveryState::not_sent;
                    waiter->promise.set_value(std::move(r));++self.stats.accepted;++self.stats.completed;++self.stats.cache_hits;return future;
                }
            }
            auto principal=self.principals.find(waiter->caller.principal);
            const auto pending_reserve=self.options.control_reserve&&self.options.max_pending>1?std::size_t{1}:std::size_t{0};
            const auto pending_limit=self.options.max_pending-(waiter->caller.control?0:pending_reserve);
            if(self.stats.pending>=pending_limit||
                (principal!=self.principals.end()&&principal->second>=self.options.max_per_principal))return denied(Status::overloaded);
            // Создаём счётчик заранее; rollback при любом allocation failure.
            auto [entry,inserted]=self.principals.try_emplace(waiter->caller.principal,0);
            try {
                for(const auto& j:self.jobs){
                    // Раздельный deadline каждого клиента; поздний consumer
                    // с большим deadline не прикрепляется к короткому job.
                    if(!j->waiters.empty()&&!j->stop.stop_requested()&&j->key==key&&waiter->caller.deadline<=j->deadline){
                        j->waiters.push_back(std::move(waiter));++entry->second;++self.stats.pending;++self.stats.accepted;
                        ++self.stats.coalesced;self.wake->signal();return future;
                    }
                }
                if(self.jobs.size()>=self.options.max_pending||bytes>self.options.max_queue_bytes-self.stats.queue_bytes){
                    if(inserted)self.principals.erase(entry);
                    return denied(Status::overloaded);
                }
                QuotaContext q{prepared->identity.exchange,prepared->identity.environment==Environment::demo?"demo":"live",self.options.egress,{},{},{},{}};
                auto j=std::make_shared<Job>(std::move(*resolved),std::move(*prepared),std::move(q),std::move(key),
                    waiter->caller.principal,bytes,waiter->caller.deadline);
                j->waiters.push_back(std::move(waiter));self.jobs.push_back(std::move(j));
                ++entry->second;++self.stats.pending;++self.stats.accepted;self.stats.queue_bytes+=bytes;
            }catch(...){if(inserted)self.principals.erase(entry);throw;}
            self.wake->signal();return future;
        }catch(const std::bad_alloc&){return reject(Status::overloaded);}
        catch(...){return reject(Status::internal_error);}
    }
    HttpStats HttpEngine::statistics() const {std::lock_guard lock(impl_->mutex);return impl_->stats;}
    std::chrono::milliseconds HttpEngine::max_timeout()const noexcept{return impl_->options.max_timeout;}
    void HttpEngine::request_stop() noexcept {{std::lock_guard lock(impl_->mutex);impl_->closed=true;}impl_->wake->signal();}
    void HttpEngine::shutdown() noexcept {
        request_stop();if(impl_->worker.joinable())impl_->worker.join();
        impl_->transport.reset();
        // QXS Client destructor joins its network/DNS workers. После stop
        // producer вызовы должны быть завершены владельцем engine.
    }
}
