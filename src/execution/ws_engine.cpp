#include "execution/ws_engine.hpp"
#include "execution/ws_codec.hpp"
#include <qxs/json.hpp>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

namespace quaxis::gateway::execution {
    namespace cat=catalog;
    namespace bj=boost::json;
    using namespace std::chrono_literals;
    namespace {
        // Глобальные ID физических соединений не переиспользуются между
        // HTTP/WS runtime или экземплярами engine с общим limiter.
        std::atomic<std::uint64_t> next_session{1};
        std::uint64_t allocate_session() {
            auto n=next_session.load(std::memory_order_relaxed);
            while(n<UINT64_MAX && !next_session.compare_exchange_weak(n,n+1,std::memory_order_relaxed)){}
            return n==UINT64_MAX?0:n;
        }
        std::int64_t utc_seconds(){return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();}
        bool options_ok(const WsOptions& o){return o.max_sessions>0&&o.max_sessions<=64&&o.max_channels_per_session>0&&o.max_channels_per_session<=1024&&
            o.max_consumers>0&&o.max_consumers<=4096&&o.max_per_principal>0&&o.max_per_principal<=o.max_consumers&&
            o.max_queue_messages>0&&o.max_queue_messages<=1024&&o.max_queue_bytes>0&&o.max_queue_bytes<=o.max_total_queue_bytes&&
            o.max_total_queue_bytes<=128U*1024U*1024U&&o.max_message_bytes>0&&o.max_message_bytes<=o.max_queue_bytes&&
            o.ack_timeout>0ms&&o.ack_timeout<=60s&&o.snapshot_timeout>0ms&&o.snapshot_timeout<=5min&&
            o.unsubscribe_grace>=0ms&&o.unsubscribe_grace<=1min&&o.idle_timeout>0ms&&o.idle_timeout<=5min&&
            o.reconnect_min>0ms&&o.reconnect_min<=o.reconnect_max&&o.reconnect_max<=5min&&o.max_reconnects>0&&o.max_reconnects<=100&&
            valid_identifier(o.egress)&&o.enabled_operations.size()<=1024&&(!o.trusted_operations||o.trusted_operations->size()<=1024);}
        bool same_profile(const cat::ProtocolProfile& p,const cat::ProtocolProfile& q){return p==q;}
        const bj::value* field(const bj::value& v,const char* key){return v.is_object()?v.as_object().if_contains(key):nullptr;}
        bool eq(const bj::value* v,std::string_view s){return v&&v->is_string()&&std::string_view(v->as_string().data(),v->as_string().size())==s;}
        bool yes(const bj::value* v){return v&&v->is_bool()&&v->as_bool();}
        bool is_pong(const bj::value& v){return (eq(field(v,"op"),"ping")&&yes(field(v,"success"))&&eq(field(v,"ret_msg"),"pong"))||eq(field(v,"op"),"pong");}
    }
    struct WsEngine::Impl {
        enum class Stage { waiting, pending, syncing, live, removing, done };
        struct Consumer {
            std::string principal;std::uint64_t channel=0;WsConsumerState state;
            std::deque<WsPacket> queue;std::size_t bytes=0;
            // Тип сохраняется после удаления завершённого канала RPC.
            bool rpc=false;
        };
        struct Channel {
            Clock::time_point quota_retry{};
            struct EarlyFrame {
                std::string raw;
                Clock::time_point at;
                std::int64_t utc_ms;
                std::uint64_t update=0,sequence=0;
            };
            std::vector<EarlyFrame> early;
            std::size_t early_bytes=0;
            struct Bootstrap {
                std::future<HttpResult> pending;
                std::shared_ptr<const Payload> snapshot;
                std::stop_source stop;
                Clock::time_point retry{};
                ~Bootstrap(){stop.request_stop();}
            };
            std::unique_ptr<Bootstrap> bootstrap;
            bool full_book()const{return stream&&stream->rule.wire==cat::StreamWire::bybit_args&&
                stream->rule.channel=="orderbook.full";}
            std::uint64_t id=0,session=0,epoch=1,sequence=0;
            cat::Revision::Ptr revision;
            std::string operation,symbol,instrument_type,interval;
            cat::StreamData data=cat::StreamData::snapshot;
            std::optional<std::uint64_t> upstream_sequence;
            std::optional<std::uint64_t> book_update;
            bool resync_requested=false,json_first_delta=false;
            std::size_t binary_failures=0;
            cat::ProtocolProfile profile;
            std::optional<cat::PreparedStream> stream;
            std::optional<cat::PreparedRpc> rpc;
            const WsOperationContract* trusted=nullptr;
            bool needs_baseline()const{
                return data==cat::StreamData::delta||(trusted&&!is_rpc&&!trusted->quiet_events);
            }
            std::shared_ptr<WsBinding> binding{};
            std::string raw_params;
            std::optional<WsWireCommand> wire{};
            bj::value params;
            Stage stage=Stage::waiting;
            std::set<std::uint64_t> consumers;
            std::vector<cat::CapacityClaim> held;
            Clock::time_point due{},deadline{},empty_since{},last_data{},signing_deadline{};
            std::size_t failures=0;
            Clock::time_point proof_deadline{};
            std::stop_source proof_stop;
            bool is_rpc=false,stale_reported=false,connect_blocked=false,retiring=false;
            Status last_failure=Status::ok;
        };
        struct Session {
            std::uint64_t id=0,connect_ticket=0,generation=0;
            std::string exchange;
            cat::ProtocolProfile profile;
            QuotaContext context;
            std::shared_ptr<WsBinding> binding{};
            bool authenticated=false, trusted=false;
            std::uint64_t login_token=0;
            std::optional<WsLoginRequest> login_request{};
            Clock::time_point login_deadline{},auth_expiry{},renew_due{},upgrade_expiry{},login_expiry{},connect_due{};
            bool started=false,planned_renewal=false,provision_invoked=false;
            std::stop_source provision_stop;
            std::optional<WsUpgradeGrant> upgrade_grant{};
            bool open=false,closing=false,pong_expected=false,pong_due=false,quota_blocked=false,unmatched_reported=false;
            Clock::time_point opened{},next_ping{},pong_deadline{},idle_since{},connect_deadline{};
            std::optional<Clock::time_point> ban_until{};
            std::vector<cat::CapacityClaim> held;
            std::map<std::uint64_t,std::uint64_t> tickets;
        };
        cat::MultiRevision::Ptr snapshot;WsOptions options;std::shared_ptr<RateLimiter> limiter;
        std::unique_ptr<WsTransport> transport;
        mutable std::mutex mutex;std::mutex shutdown_mutex;std::jthread worker;
        bool closed=false;std::uint64_t next_id=1,next_wire=1,channel_cursor=0;
        std::map<std::uint64_t,Consumer> consumers;
        std::map<std::uint64_t,Channel> channels;
        std::map<std::uint64_t,Session> sessions;
        WsStats stats;
        std::deque<WsDiagnostic> trace;
        std::map<std::string,WsOperationStats,std::less<>> operations;
        // Ограниченный буфер событий, а не неограниченный лог каждого tick.
        // Вызывается только под mutex scheduler; reason — строковый литерал.
        void record(const Session& s,std::string_view reason,const Channel* ch=nullptr,
                    const WsTransportEvent* event=nullptr)noexcept{
            constexpr std::size_t limit=512;
            try{
                if(trace.size()==limit){trace.pop_front();++stats.diagnostics_dropped;}
                trace.push_back({s.exchange,s.profile.id,ch?ch->operation:std::string{},s.id,
                    s.generation,reason,event?event->stage:WsTransportStage::none,
                    event?event->error:std::error_code{},event?event->http_status:0U,
                    event?event->peer_close_code:std::uint16_t{0}});
            }catch(...){++stats.diagnostics_dropped;}
        }
        std::mt19937_64 random{std::random_device{}()};
        Impl(cat::MultiRevision::Ptr s,WsOptions o,std::shared_ptr<RateLimiter> l,std::unique_ptr<WsTransport> t)
            :snapshot(std::move(s)),options(std::move(o)),limiter(std::move(l)),transport(std::move(t)){
            for(const auto& op:options.enabled_operations)operations.try_emplace(op);
            if(options.trusted_operations)for(const auto& [id,contract]:*options.trusted_operations){
                (void)contract;operations.try_emplace(id);
            }
        }
        std::uint64_t wire_id(){if(next_wire>9007199254740991ULL)throw std::runtime_error("wire ID exhausted");return next_wire++;}
        void clear(Consumer& c){stats.queued_bytes-=c.bytes;c.bytes=0;c.queue.clear();}
        void publish(Channel& ch,StreamState state,Status status=Status::ok,bool terminal=false){
            for(auto id:ch.consumers){auto& c=consumers.at(id);if(c.state.terminal)continue;
                // Freshness alone does not invalidate packets already received.
                if(c.state.epoch!=ch.epoch||terminal||state==StreamState::reconnecting||state==StreamState::resync_required)clear(c);
                c.state.state=state;c.state.epoch=ch.epoch;c.state.status=status;c.state.terminal=terminal;}
        }
        // For deltas a late consumer or a sequence gap needs a fresh
        // snapshot. Reuse the same physical session; unsubscribe/subscribe
        // under the same quotas. No delta is delivered during resync.
        void request_resync(Channel& ch){
            if(ch.resync_requested)return;
            discard_early(ch);
            ch.resync_requested=true;ch.upstream_sequence.reset();
            publish(ch,StreamState::resync_required,Status::resync_required);
        }
        void discard_early(Channel& ch){
            ch.bootstrap.reset();
            stats.queued_bytes-=ch.early_bytes;ch.early_bytes=0;ch.early.clear();
        }
        static bool same_channel_key(const Channel& a,const Channel& b){
            return !a.is_rpc&&!b.is_rpc&&a.operation==b.operation&&a.symbol==b.symbol&&
                a.instrument_type==b.instrument_type&&a.interval==b.interval&&a.trusted==b.trusted&&
                ((!a.binding&&!b.binding)||(a.binding&&b.binding&&same_binding(*a.binding,*b.binding)));
        }
        void end(Channel& ch,Status status){(void)ch.proof_stop.request_stop();discard_early(ch);publish(ch,StreamState::unavailable,status,true);ch.stage=Stage::done;}
        // Isolate a single channel failure (bootstrap error/overflow or pre-ACK
        // burst) without tearing down healthy sibling streams on the session.
        void isolate_channel_failure(Channel& ch,Status status,Clock::time_point now){
            (void)ch.proof_stop.request_stop();
            ch.bootstrap.reset();
            discard_early(ch);
            publish(ch,StreamState::unavailable,status,true);
            ch.consumers.clear();
            ch.resync_requested=false;
            ch.retiring=true;
            ch.empty_since=now-options.unsubscribe_grace;
        }
        static std::int64_t received_at(){
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        }
        void deliver(Channel& ch,std::string bytes,Status status,Clock::time_point now,bool binary=false,
                     std::int64_t received_ms=received_at(),bool rest_snapshot=false){
            // RPC outcome may still be needed by the durable worker after
            // revocation. Private stream data must never be queued then.
            if(ch.binding&&!ch.is_rpc&&!ch.binding->authorized()){
                end(ch,Status::access_denied);return;
            }
            if(ch.sequence==UINT64_MAX){end(ch,Status::resync_required);return;}
            const bool had_consumers=!ch.consumers.empty();
            auto payload=std::make_shared<const std::string>(std::move(bytes));++ch.sequence;
            for(auto it=ch.consumers.begin();it!=ch.consumers.end();){auto& c=consumers.at(*it);
                if(c.state.terminal){it=ch.consumers.erase(it);continue;}
                if(c.queue.size()>=options.max_queue_messages||payload->size()>options.max_queue_bytes-c.bytes||
                    payload->size()>options.max_total_queue_bytes-stats.queued_bytes){
                    clear(c);c.state={StreamState::resync_required,ch.epoch,Status::resync_required,true,0};++stats.overflow;it=ch.consumers.erase(it);continue;
                }
                c.queue.push_back(WsPacket{ch.epoch,ch.sequence,payload,now,ch.is_rpc,status,binary,received_ms,rest_snapshot});c.bytes+=payload->size();stats.queued_bytes+=payload->size();
                c.state={StreamState::live,ch.epoch,status,ch.is_rpc,0};++stats.fanout;++it;
            }
            ch.last_data=now;
            if(had_consumers&&ch.consumers.empty())ch.empty_since=now;
        }
        // В public baseline допустимы только IP/connection capacity scopes.
        // Lease остаётся в Session/Channel до stopped/ACK unsubscribe.
        bool capacity(const Session& target,std::span<const cat::CapacityClaim> requested)const{
            for(const auto& q:requested){
                if(!same_capacity_scope(q.scope,target.context,target.context))return false;
                std::uint64_t used=0;
                const auto add=[&](const Session& owner,std::span<const cat::CapacityClaim> held){
                    if(!same_capacity_scope(q.scope,owner.context,target.context))return true;
                    for(const auto& h:held)if(h.scope==q.scope&&h.group==q.group){
                        if(h.maximum!=q.maximum||used>q.maximum||h.count>q.maximum-used)return false;
                        used+=h.count;}
                    return true;};
                for(const auto& [id,s]:sessions){(void)id;if(!add(s,s.held))return false;}
                for(const auto& [id,ch]:channels){(void)id;auto i=sessions.find(ch.session);if(i!=sessions.end()&&!add(i->second,ch.held))return false;}
                if(q.count>q.maximum||used>q.maximum-q.count)return false;
            }return true;
        }
        void finish_ticket(std::uint64_t& ticket){if(ticket){if(!limiter->complete_live(ticket))throw std::runtime_error("quota completion");ticket=0;}}
        void close(Session& s,std::string_view reason="close",Status cause=Status::unavailable){if(s.closing)return;record(s,reason);s.closing=true;s.open=false;
            (void)s.provision_stop.request_stop();s.upgrade_grant.reset();if(s.started)transport->abort(s.id);
            for(auto& [id,ch]:channels){(void)id;if(ch.session==s.id&&ch.stage!=Stage::done){
                ch.last_failure=cause;
                if(ch.is_rpc||requires_explicit_provision_recovery(s.started,s.provision_invoked,
                    s.binding&&s.binding->provision_has_side_effects)){
                    end(ch,cause);
                }else{publish(ch,StreamState::reconnecting,cause);}}}}
        std::chrono::milliseconds backoff(std::size_t failures){auto cap=options.reconnect_min;
            for(std::size_t n=1;n<failures&&cap<options.reconnect_max;++n)cap=std::min(cap*2,options.reconnect_max);
            std::uniform_int_distribution<std::chrono::milliseconds::rep> dist(cap.count()/2,cap.count());return std::chrono::milliseconds(std::max<std::chrono::milliseconds::rep>(1,dist(random)));}
        void stopped(std::uint64_t id,Clock::time_point now){auto it=sessions.find(id);if(it==sessions.end())return;
            auto& s=it->second;(void)s.provision_stop.request_stop();record(s,"stopped");finish_ticket(s.connect_ticket);for(auto& [token,ticket]:s.tickets){(void)token;finish_ticket(ticket);}
            // Connection-scoped rate counters safely retired only after stop.
            if(!limiter->retire_connection(s.context))throw std::runtime_error("quota retirement");
            for(auto& [cid,ch]:channels){(void)cid;if(ch.session!=id)continue;ch.session=0;ch.held.clear();ch.stream.reset();ch.rpc.reset();ch.wire.reset();ch.signing_deadline={};ch.proof_deadline={};(void)ch.proof_stop.request_stop();ch.proof_stop=std::stop_source{};ch.upstream_sequence.reset();ch.resync_requested=false;
                discard_early(ch);ch.book_update.reset();ch.quota_retry={};
                if(ch.stage==Stage::done||ch.consumers.empty()){ch.stage=Stage::done;continue;}
                if(ch.last_failure==Status::ok)ch.last_failure=Status::unavailable;
                if(ch.is_rpc||(!s.planned_renewal&&!s.ban_until&&++ch.failures>options.max_reconnects)||ch.epoch==UINT64_MAX){end(ch,ch.last_failure);continue;}
                ++ch.epoch;ch.sequence=0;ch.stage=Stage::waiting;ch.stale_reported=false;
                ch.due=s.ban_until?std::max(now,*s.ban_until):now+backoff(s.planned_renewal?1:ch.failures);
                ++stats.reconnects;++operations.at(ch.operation).reconnects;record(s,"reconnect_scheduled",&ch);
                publish(ch,s.ban_until?StreamState::rate_limited:StreamState::reconnecting,ch.last_failure);}
            sessions.erase(it);
        }
        bool send(Session& s,const cat::QuotaPlan& plan,std::uint64_t token,std::string message,Clock::time_point now,Channel* ch=nullptr,bool control=false){
            if(ch&&ch->is_rpc&&Clock::now()>=ch->deadline){end(*ch,Status::timeout);return false;}
            // QXS transport очередь <=128 сообщений. 8 мест оставляем
            // heartbeat/login/unsubscribe; они идут прежде data commands.
            if(s.tickets.size()>=(ch&&!control?120U:128U))return false;
            // Оставляем запас для автоматических protocol Ping/Pong Beast.
            // Не подменяем ими биржевой application heartbeat.
            auto rates=plan.rates;
            if(s.exchange=="binance")rates.push_back({"local.binance.ws.application",cat::Scope::connection,2,1,1s});
            auto decision=limiter->reserve_live(s.context,rates);
            if(!decision)throw std::runtime_error("quota reservation");
            if(!decision->admitted){++stats.quota_denials;if(ch)++operations.at(ch->operation).quota_denials;
                // A busy sibling can wake this session for every trade. Do not
                // rebuild a blocked command until its quota can change.
                if(ch)ch->quota_retry=decision->pending?std::min(decision->next,now+25ms):decision->next;
                if(!s.quota_blocked){record(s,"send_quota_denied",ch);s.quota_blocked=true;}return false;}
            s.quota_blocked=false;
            std::map<std::uint64_t,std::uint64_t>::iterator it;
            try{auto result=s.tickets.emplace(token,decision->ticket);if(!result.second)throw std::runtime_error("duplicate send");it=result.first;}
            catch(...){auto ticket=decision->ticket;finish_ticket(ticket);throw;}
            const auto deadline=ch&&ch->is_rpc?std::min(ch->deadline,now+options.ack_timeout):now+options.ack_timeout;
            const auto binding=ch?ch->binding:s.binding;
            bool deadline_expired=false;
            auto dispatch=[&]{
                if(ch&&ch->is_rpc&&Clock::now()>=deadline){deadline_expired=true;return false;}
                // Set conservatively before calling transport: if it throws
                // after admission, the durable gate cannot assert NOT_SENT.
                if(ch&&ch->is_rpc&&binding)binding->wire_admitted.store(true,std::memory_order_release);
                const bool accepted=transport->send(s.id,token,std::move(message),deadline);
                if(!accepted&&ch&&ch->is_rpc&&binding)binding->wire_admitted.store(false,std::memory_order_release);
                return accepted;
            };
            if(!(binding?binding->gate(dispatch):dispatch())){
                finish_ticket(it->second);s.tickets.erase(it);
                if(deadline_expired&&ch){end(*ch,Status::timeout);return false;}
                close(s,"send_admission_rejected",binding&&!binding->authorized()?Status::access_denied:Status::unavailable);return false;
            }
            return true;
        }
        bool heartbeat(Session& s,Clock::time_point now){
            using H=cat::Heartbeat;using QA=cat::QuotaAction;
            if(s.pong_expected&&now>=s.pong_deadline){close(s,"heartbeat_timeout",Status::timeout);return false;}
            if(s.pong_due){auto plan=cat::quota_plan(s.profile.quotas,QA::pong);if(!plan){close(s);return false;}
                if(send(s,*plan,wire_id(),"Pong",now)){s.pong_due=false;++stats.heartbeat_sent;record(s,"heartbeat_send_admitted");}
                else if(now>=s.pong_deadline)close(s,"heartbeat_quota_timeout",Status::rate_limited);
                return !s.closing&&!s.pong_due;}
            if((s.profile.heartbeat==H::client_text||s.profile.heartbeat==H::client_json)&&now>=s.next_ping&&!s.pong_expected){
                auto plan=cat::quota_plan(s.profile.quotas,QA::ping);if(!plan){close(s);return false;}
                if(send(s,*plan,wire_id(),s.profile.heartbeat==H::client_text?"ping":R"({"op":"ping"})",now)){
                    ++stats.heartbeat_sent;record(s,"heartbeat_send_admitted");s.pong_expected=true;s.pong_deadline=now+10s;s.next_ping=now+(s.profile.heartbeat==H::client_text?30s:20s);}
                else if(now>=s.next_ping+10s)close(s,"heartbeat_quota_timeout",Status::rate_limited);
                return !s.closing&&s.pong_expected;
            }return !s.closing;
        }
        // Login is a control-plane exchange. No data/operation before ACK.
        bool authenticate_session(Session& s,Clock::time_point now){
            if(!s.binding)return true;
            if(!s.binding->authorized()){close(s,"auth_revoked",Status::access_denied);return false;}
            if(s.authenticated){if(now>=s.renew_due){s.planned_renewal=true;close(s,"auth_renewal",Status::unavailable);return false;}return true;}
            if(s.upgrade_expiry!=Clock::time_point{}&&now>=s.upgrade_expiry){close(s,"upgrade_expired",Status::auth_failed);return false;}
            if(!s.binding->login){close(s,"missing_upgrade_auth",Status::config_error);return false;}
            if(now>=s.login_deadline){close(s,"login_timeout",Status::timeout);return false;}
            if(s.login_request)return false;
            if(!s.login_token)s.login_token=wire_id();
            auto prepared=s.binding->login(s.login_token,s.login_deadline);
            if(!prepared){close(s,"login_prepare_failed",prepared.error());return false;}
            if(!*prepared)return false;
            auto& login=**prepared;
            if(login.token!=s.login_token||login.message.empty()||login.message.size()>options.max_message_bytes||
                login.lifetime<=0ms||login.lifetime>24h){close(s,"login_contract_invalid",Status::config_error);return false;}
            auto plan=cat::quota_plan(s.profile.quotas,cat::QuotaAction::login);
            if(!plan||!plan->acquire.empty()){close(s,"login_quota_invalid",Status::config_error);return false;}
            if(send(s,*plan,login.token,std::move(login.message),now)){
                // TTL начинается при send admission, НЕ при позднем ACK.
                s.login_expiry=now+login.lifetime;s.login_request=std::move(login);
            }
            return false;
        }
        // A trusted binary/text classifier must match at most one channel.
        // Classification is not a wildcard route by connection or principal.
        bool trusted_message(Session& s,WsTransportEvent& event,Clock::time_point now){
            if(s.binding&&!s.authenticated){
                if(now>=s.login_deadline){close(s,"login_timeout",Status::timeout);return true;}
                if(!s.login_request)return true;
                const auto f=s.binding->login_result(*s.login_request,event.bytes,event.text);
                if(f==WsFrameClass::unrelated)return true;
                if(f==WsFrameClass::ack){
                    s.auth_expiry=s.upgrade_expiry==Clock::time_point{}?s.login_expiry:std::min(s.login_expiry,s.upgrade_expiry);
                    if(now>=s.auth_expiry){close(s,"late_login_ack",Status::auth_failed);return true;}
                    s.authenticated=true;s.renew_due=renewal_at(now,s.auth_expiry);s.login_request.reset();record(s,"login_ack");return true;
                }
                for(auto& [id,ch]:channels){(void)id;if(ch.session==s.id&&ch.stage!=Stage::done)end(ch,Status::auth_failed);}
                close(s,"login_rejected",Status::auth_failed);return true;
            }
            Channel* match=nullptr;WsFrameClass frame=WsFrameClass::unrelated;
            for(auto& [id,ch]:channels){
                (void)id;if(ch.session!=s.id||!ch.trusted||!ch.wire||ch.stage==Stage::done||ch.stage==Stage::waiting)continue;
                const auto f=ch.trusted->classify(*ch.wire,event.bytes,event.text);
                if(f==WsFrameClass::unrelated)continue;
                if(match||f==WsFrameClass::malformed){close(s,"trusted_frame_ambiguous",Status::schema_mismatch);return true;}
                match=&ch;frame=f;
            }
            if(!match)return false;
            auto& ch=*match;
            if(ch.is_rpc){
                if(Clock::now()>=ch.deadline){end(ch,Status::timeout);return true;}
                if(ch.stage!=Stage::pending||(frame!=WsFrameClass::rpc_success&&frame!=WsFrameClass::rpc_rejected&&frame!=WsFrameClass::rpc_unknown)){
                    close(s,"rpc_protocol_error",Status::protocol_error);return true;}
                const auto status=frame==WsFrameClass::rpc_success?Status::ok:
                    frame==WsFrameClass::rpc_rejected?Status::exchange_rejected:Status::unknown_outcome;
                deliver(ch,std::move(event.bytes),status,now,!event.text);ch.stage=Stage::done;return true;
            }
            if(frame==WsFrameClass::nack){++stats.nacks;++operations.at(ch.operation).nacks;end(ch,Status::exchange_rejected);close(s,"trusted_nack",Status::exchange_rejected);return true;}
            if(frame==WsFrameClass::ack){
                if((ch.stage==Stage::pending||ch.stage==Stage::removing)&&now>=ch.deadline){
                    close(s,"ack_timeout",Status::timeout);return true;
                }
                if(ch.stage==Stage::pending){++stats.subscribe_acks;++operations.at(ch.operation).subscribe_acks;ch.stage=ch.trusted->quiet_events?Stage::live:Stage::syncing;ch.stale_reported=false;ch.deadline=now+options.snapshot_timeout;publish(ch,ch.trusted->quiet_events?StreamState::live:StreamState::syncing);}
                else if(ch.stage==Stage::removing){++stats.unsubscribe_acks;++operations.at(ch.operation).unsubscribe_acks;ch.held.clear();ch.wire.reset();ch.session=0;ch.resync_requested=false;ch.stale_reported=false;ch.stage=ch.consumers.empty()?Stage::done:Stage::waiting;ch.due=now;
                    if(ch.stage==Stage::waiting){if(ch.epoch==UINT64_MAX){end(ch,Status::resync_required);return true;}++ch.epoch;ch.sequence=0;publish(ch,StreamState::connecting);}}
                return true;
            }
            if(frame==WsFrameClass::snapshot||frame==WsFrameClass::event){
                if(ch.resync_requested||(ch.stage!=Stage::syncing&&ch.stage!=Stage::live))return true;
                if(ch.stage==Stage::syncing&&frame!=WsFrameClass::snapshot&&!ch.trusted->quiet_events)return true;
                if(ch.sequence==0){if(frame==WsFrameClass::snapshot)++operations.at(ch.operation).snapshots;else ++operations.at(ch.operation).first_events;}
                ch.stage=Stage::live;ch.last_failure=Status::ok;ch.stale_reported=false;
                if(now-s.opened>=60s)ch.failures=0;
                deliver(ch,std::move(event.bytes),Status::ok,now,!event.text);return true;
            }
            close(s,"trusted_protocol_error",Status::protocol_error);return true;
        }
        bool trusted_send(Session& s,Channel& ch,Clock::time_point now,bool remove){
            // Login/connect and rate waits can outlive a previously cached UID proof.
            if(!remove&&!prepare_subscription_access(ch,now))return false;
            auto plan=cat::quota_plan(ch.profile.quotas,ch.is_rpc?cat::QuotaAction::rpc:
                remove?cat::QuotaAction::unsubscribe:cat::QuotaAction::subscribe);
            if(!plan||(ch.is_rpc&&!plan->acquire.empty())){end(ch,Status::unsupported_operation);return false;}
            if(ch.is_rpc&&ch.trusted->bind_request){
                if(!ch.binding||ch.binding->command_rates.empty()){end(ch,Status::config_error);return false;}
                plan->rates.insert(plan->rates.end(),ch.binding->command_rates.begin(),ch.binding->command_rates.end());
            }
            if(!capacity(s,plan->acquire)){++operations.at(ch.operation).capacity_denials;publish(ch,StreamState::rate_limited,Status::rate_limited);return false;}
            if(ch.binding&&ch.binding->signing_ready){
                if(ch.signing_deadline==Clock::time_point{})ch.signing_deadline=ch.is_rpc?ch.deadline:now+options.ack_timeout;
                // Не отправляем business command после renewal boundary.
                const auto deadline=std::min(ch.signing_deadline,s.renew_due);
                auto ready=ch.binding->signing_ready(s.id,deadline,s.provision_stop.get_token());
                if(!ready){end(ch,ready.error());if(remove)close(s,"unsubscribe_clock_failed");return false;}
                if(!*ready)return false;
            }
            const auto token=wire_id();auto prepared=ch.trusted->prepare(ch.raw_params,token,remove);
            if(!prepared){end(ch,prepared.error());if(remove)close(s,"unsubscribe_prepare_failed");return false;}
            if(prepared->token!=token||prepared->unsubscribe!=remove||prepared->message.empty()||
                prepared->message.size()>options.max_message_bytes||prepared->correlation.size()>4096){end(ch,Status::config_error);close(s,"wire_contract_invalid");return false;}
            if(ch.binding&&ch.binding->sign){
                auto signed_message=ch.binding->sign(*prepared);
                if(!signed_message){if(signed_message.error()==Status::unavailable&&Clock::now()<ch.signing_deadline)return false;end(ch,signed_message.error());if(remove)close(s,"unsubscribe_sign_failed");return false;}
                if(signed_message->empty()||signed_message->size()>options.max_message_bytes){end(ch,Status::config_error);close(s,"signature_contract_invalid");return false;}
                prepared->message=std::move(*signed_message);ch.signing_deadline={};
            }
            if(!send(s,*plan,token,std::move(prepared->message),now,&ch,remove)){
                if(!s.closing&&ch.stage!=Stage::done)publish(ch,StreamState::rate_limited,Status::rate_limited);
                return false;
            }
            ch.wire=std::move(*prepared);
            if(ch.is_rpc){ch.stage=Stage::pending;++stats.rpcs;publish(ch,StreamState::subscribing);}
            else if(remove){ch.stage=Stage::removing;ch.deadline=now+options.ack_timeout;++stats.unsubscribes;}
            else{ch.held=std::move(plan->acquire);ch.stage=Stage::pending;ch.deadline=now+options.ack_timeout;++stats.subscribes;publish(ch,StreamState::subscribing);}
            return true;
        }
        void binary_message(Session& s,WsTransportEvent& event,Clock::time_point now){
            if(!s.profile.binary_decoder){close(s,"binary_decoder_missing",Status::protocol_error);return;}
            const auto bytes=std::as_bytes(std::span(event.bytes.data(),event.bytes.size()));
            const auto decoded=s.profile.binary_decoder(s.profile,bytes,options.max_message_bytes);
            if(!decoded){close(s,"invalid_binary_frame",Status::schema_mismatch);return;}
            Channel* match=nullptr;
            for(auto& [id,ch]:channels){(void)id;
                if(ch.session!=s.id||!ch.stream||ch.stage==Stage::done||ch.stage==Stage::waiting)continue;
                if(ch.stream->rule.channel!=decoded->topic||ch.stream->symbol!=decoded->symbol||
                    ch.stream->instrument_type!=decoded->instrument_type)continue;
                if(match){close(s,"ambiguous_binary_frame",Status::protocol_error);return;}
                match=&ch;
            }
            if(!match){++stats.unmatched_frames;return;}
            auto& ch=*match;
            if(ch.resync_requested||(ch.stage!=Stage::syncing&&ch.stage!=Stage::live))return;
            const auto& d=*decoded;
            bool accepted=false;
            switch(ch.data){
            case cat::StreamData::delta:
                if(d.kind==cat::BinaryData::snapshot&&d.sequence&&d.previous==0){
                    accepted=!ch.upstream_sequence||*d.sequence>*ch.upstream_sequence;
                }else if(d.kind==cat::BinaryData::delta&&d.sequence&&d.previous&&ch.upstream_sequence){
                    accepted=*d.previous==*ch.upstream_sequence&&*d.sequence>*ch.upstream_sequence;
                }
                break;
            case cat::StreamData::snapshot:
                accepted=d.kind==cat::BinaryData::snapshot&&d.sequence&&
                    (!ch.upstream_sequence||*d.sequence>*ch.upstream_sequence);
                break;
            case cat::StreamData::event:
                accepted=d.kind==cat::BinaryData::event&&!d.sequence&&!d.previous;
                break;
            }
            if(!accepted){
                record(s,"binary_sequence_or_kind_mismatch",&ch);
                if(++ch.binary_failures>options.max_reconnects){end(ch,Status::resync_required);close(s,"binary_resync_exhausted",Status::resync_required);return;}
                request_resync(ch);return;
            }
            ch.upstream_sequence=d.sequence;ch.binary_failures=0;
            if(ch.stage==Stage::syncing){
                if(d.kind==cat::BinaryData::snapshot)++operations.at(ch.operation).snapshots;
                else if(d.kind==cat::BinaryData::event)++operations.at(ch.operation).first_events;
                record(s,d.kind==cat::BinaryData::event?"first_binary_event":"first_binary_snapshot",&ch);
            }
            ch.stage=Stage::live;ch.last_failure=Status::ok;ch.stale_reported=false;
            if(now-s.opened>=60s)ch.failures=0;
            deliver(ch,std::move(event.bytes),Status::ok,now,true);
        }
        static std::optional<std::uint64_t> counter(const bj::value* v){
            if(v&&v->is_uint64())return v->as_uint64();
            if(v&&v->is_int64()&&v->as_int64()>=0)return static_cast<std::uint64_t>(v->as_int64());
            return {};
        }
        static bool bybit_sequence(Channel& ch,const bj::value& frame,cat::FrameKind kind){
            const bool snapshot=kind==cat::FrameKind::snapshot;
            const bool ticker=ch.stream->rule.channel=="tickers";
            const auto* data=field(frame,"data");
            const auto seq=counter(ticker?field(frame,"cs"):data?field(*data,"seq"):nullptr);
            // Cross sequences compare ordering, not adjacent IDs on a single topic.
            if(!seq||(!snapshot&&(!ch.upstream_sequence||*seq<=*ch.upstream_sequence)))return false;
            if(!ticker){
                const auto update=counter(data?field(*data,"u"):nullptr);
                // A restart (u=1) must supply a full replacement book.
                if(!update||!*update||(!snapshot&&(!ch.book_update||*update<=*ch.book_update)))return false;
                ch.book_update=update;
            }
            ch.upstream_sequence=seq;
            return true;
        }
        void buffer_frame(Channel& ch,std::string raw,Clock::time_point now,
                          std::uint64_t update=0,std::uint64_t sequence=0){
            if(ch.retiring||ch.consumers.empty())return;
            if(ch.early.size()>=options.max_queue_messages||
               raw.size()>options.max_queue_bytes-ch.early_bytes||
               raw.size()>options.max_total_queue_bytes-stats.queued_bytes){
                ++stats.overflow;isolate_channel_failure(ch,Status::resync_required,now);return;
            }
            ch.early.push_back({std::move(raw),now,received_at(),update,sequence});
            ch.early_bytes+=ch.early.back().raw.size();
            stats.queued_bytes+=ch.early.back().raw.size();
        }
        void full_delta(Channel& ch,const bj::value& frame,std::string raw,Clock::time_point now,Clock::time_point opened){
            const auto& data=frame.as_object().at("data").as_object();
            const auto u=data.at("u").to_number<std::uint64_t>();
            const auto seq=data.at("seq").to_number<std::uint64_t>();
            if(ch.stage==Stage::live){
                if(u==1){request_resync(ch);return;}
                if(u<=*ch.book_update)return;
                if(u-*ch.book_update!=1||seq<*ch.upstream_sequence){request_resync(ch);return;}
                ch.book_update=u;ch.upstream_sequence=seq;
                if(now-opened>=60s)ch.failures=0;
                deliver(ch,std::move(raw),Status::ok,now);return;
            }
            if(u==1)discard_early(ch);
            if(!ch.early.empty()){
                const auto& last=ch.early.back();
                if(u<=last.update)return;
                if(seq<last.sequence){discard_early(ch);return;}
                if(u-last.update!=1)discard_early(ch);
            }
            buffer_frame(ch,std::move(raw),now,u,seq);
        }
        void bootstrap_full(Channel& ch,Clock::time_point now){
            if(ch.retiring||ch.early.empty()||ch.consumers.empty()||now>=ch.deadline)return;
            if(!ch.bootstrap){
                // Bound outstanding large REST payloads, including completed futures.
                if(std::ranges::count_if(channels,[](const auto& entry){return bool(entry.second.bootstrap);})>=2)return;
                ch.bootstrap=std::make_unique<Channel::Bootstrap>();
            }
            auto& boot=*ch.bootstrap;
            if(boot.pending.valid()){
                if(boot.pending.wait_for(0ms)!=std::future_status::ready)return;
                auto result=boot.pending.get();
                if(result.status!=Status::ok||!result.payload||!result.payload->book||
                   result.payload->book->symbol!=ch.symbol){
                    isolate_channel_failure(ch,result.status==Status::ok?Status::unavailable:result.status,now);
                    return;
                }
                if(result.payload->raw.size()>options.max_queue_bytes){
                    isolate_channel_failure(ch,Status::overloaded,now);
                    return;
                }
                boot.snapshot=std::move(result.payload);
            }
            if(!boot.snapshot){
                if(now<boot.retry)return;
                const std::string_view pid=ch.profile.id;
                if(!pid.starts_with("v5-ws-")){
                    isolate_channel_failure(ch,Status::config_error,now);return;
                }
                const auto category=pid.substr(sizeof("v5-ws-")-1);
                auto params=bj::serialize(bj::object{{"category",bj::string(category)},{"symbol",ch.symbol}});
                auto submitted=options.snapshot_engine->submit("bybit.v5.market.full-ob",params,
                    {"book-bootstrap",std::min(ch.deadline,now+options.snapshot_engine->max_timeout()),boot.stop.get_token()});
                if(!submitted){isolate_channel_failure(ch,submitted.error(),now);return;}
                boot.pending=std::move(*submitted);return;
            }
            const auto& version=*boot.snapshot->book;
            if(version.sequence>ch.early.back().sequence||
               (version.sequence==ch.early.back().sequence&&version.update>ch.early.back().update))return;
            const auto boundary=std::ranges::find_if(ch.early,[&](const auto& d){
                return d.sequence==version.sequence&&d.update==version.update;
            });
            if(boundary==ch.early.end()){
                boot.snapshot.reset();boot.retry=now+200ms;return;
            }
            // Validate combined snapshot + post-boundary tail against per-consumer
            // and global queue budgets before transitioning to LIVE or incrementing snapshots.
            const std::size_t snapshot_bytes=boot.snapshot->raw.size();
            std::size_t tail_count=0;
            std::size_t tail_bytes=0;
            for(auto it=std::next(boundary);it!=ch.early.end();++it){
                if(tail_count>=options.max_queue_messages||it->raw.size()>options.max_queue_bytes-tail_bytes){
                    isolate_channel_failure(ch,Status::overloaded,now);
                    return;
                }
                ++tail_count;
                tail_bytes+=it->raw.size();
            }
            if(tail_count>=options.max_queue_messages||snapshot_bytes>options.max_queue_bytes-tail_bytes){
                isolate_channel_failure(ch,Status::overloaded,now);
                return;
            }
            const std::size_t total_messages=1+tail_count;
            const std::size_t per_consumer=snapshot_bytes+tail_bytes;
            std::size_t active_consumers=0;
            for(const auto cid:ch.consumers){
                const auto& c=consumers.at(cid);
                if(c.state.terminal)continue;
                if(c.queue.size()>options.max_queue_messages-total_messages||
                   per_consumer>options.max_queue_bytes-c.bytes){
                    isolate_channel_failure(ch,Status::overloaded,now);
                    return;
                }
                ++active_consumers;
            }
            const std::size_t base_queued=stats.queued_bytes-ch.early_bytes;
            const std::size_t available_total=options.max_total_queue_bytes-base_queued;
            if(per_consumer>0&&active_consumers>available_total/per_consumer){
                isolate_channel_failure(ch,Status::overloaded,now);
                return;
            }
            ch.book_update=ch.early.back().update;ch.upstream_sequence=ch.early.back().sequence;
            ch.stage=Stage::live;ch.last_failure=Status::ok;ch.stale_reported=false;
            ++operations.at(ch.operation).snapshots;
            stats.queued_bytes-=ch.early_bytes;ch.early_bytes=0;
            deliver(ch,boot.snapshot->raw,Status::ok,version.received,false,version.utc_ms,true);
            for(auto it=std::next(boundary);it!=ch.early.end();++it)
                deliver(ch,std::move(it->raw),Status::ok,it->at,false,it->utc_ms);
            ch.early.clear();ch.bootstrap.reset();
        }
        void message(Session& s,WsTransportEvent event,Clock::time_point now){
            if(!s.open||s.closing)return;
            if(s.pong_expected&&now>=s.pong_deadline){close(s,"heartbeat_timeout",Status::timeout);return;}
            if(event.bytes.empty()||event.bytes.size()>options.max_message_bytes){close(s,"frame_size",Status::protocol_error);return;}
            if(s.binding&&s.authenticated&&now>=s.renew_due){s.planned_renewal=true;close(s,"auth_renewal",Status::unavailable);return;}
            if(trusted_message(s,event,now))return;
            if(!event.text&&s.profile.encoding==cat::FrameEncoding::json_sbe){binary_message(s,event,now);return;}
            std::string raw;
            if(s.profile.encoding==cat::FrameEncoding::gzip_json&&!event.text){auto decoded=gunzip_message(event.bytes,options.max_message_bytes);if(!decoded){close(s,"invalid_gzip",Status::protocol_error);return;}raw=std::move(*decoded);}
            else if(event.text&&event.bytes.size()<=options.max_message_bytes)raw=std::move(event.bytes);
            else{close(s,"invalid_frame_encoding",Status::protocol_error);return;}
            if(s.profile.heartbeat==cat::Heartbeat::client_text&&raw=="pong"){
                // Quiet subscriptions can stay healthy without business events.
                if(s.pong_expected&&now<s.pong_deadline&&now-s.opened>=60s&&s.authenticated){
                    for(auto& [id,ch]:channels){
                        (void)id;
                        if(ch.session==s.id&&ch.stage==Stage::live&&ch.trusted&&ch.trusted->quiet_events)
                            ch.failures=0;
                    }
                }
                ++stats.heartbeat_received;record(s,"heartbeat_received");s.pong_expected=false;return;
            }
            if(s.profile.heartbeat==cat::Heartbeat::server_text&&raw=="Ping"){++stats.heartbeat_received;record(s,"heartbeat_received");if(!s.pong_due){s.pong_due=true;s.pong_deadline=now+10s;}return;}
            qxs::JsonLimits limits;limits.max_bytes=options.max_message_bytes;limits.max_depth=32;limits.max_nodes=131072;
            const auto parsed=qxs::parse_json(raw,limits);
            if(!parsed||!parsed->is_object()){close(s,"invalid_json",Status::protocol_error);return;}
            if(s.profile.heartbeat==cat::Heartbeat::client_json&&is_pong(*parsed)){++stats.heartbeat_received;record(s,"heartbeat_received");s.pong_expected=false;return;}
            for(auto& [id,ch]:channels){(void)id;if(ch.session!=s.id||ch.stage==Stage::done||ch.stage==Stage::waiting)continue;
                if(ch.is_rpc){if(!ch.rpc)continue;const auto f=cat::classify_rpc_frame(*ch.rpc,*parsed);
                    if(f==cat::RpcFrame::unrelated)continue;
                    if(f==cat::RpcFrame::malformed){end(ch,Status::schema_mismatch);close(s);return;}
                    if(f==cat::RpcFrame::error){const auto* v=field(*parsed,"status");if(v&&v->is_int64()&&(v->as_int64()==429||v->as_int64()==418)){
                        // Unknown/ban response: conservative local cooldown.
                        auto delay=v->as_int64()==418?std::chrono::milliseconds(72h):std::chrono::milliseconds(60s);
                        const auto* error=field(*parsed,"error");const auto* data=error?field(*error,"data"):nullptr;
                        const auto* retry=data?field(*data,"retryAfter"):nullptr;if(!retry)retry=field(*parsed,"retryAfter");
                        const auto wall_ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                        if(retry&&retry->is_int64()&&retry->as_int64()>wall_ms&&wall_ms>0){const auto diff=retry->as_int64()-wall_ms;
                            // Далёкие даты ограничиваются безопасным представлением; в пределах горизонта не уменьшаем server delay.
                            delay=std::max(delay,std::chrono::milliseconds(std::min<std::int64_t>(diff,3153600000000LL)));}
                        const auto ok=v->as_int64()==418?limiter->ban_live(s.context,now+delay):limiter->block_live(s.context,now+delay);
                        if(!ok)throw std::runtime_error("quota block");}}
                    if(Clock::now()>=ch.deadline){end(ch,Status::timeout);return;}
                    deliver(ch,std::move(raw),f==cat::RpcFrame::success?Status::ok:Status::exchange_rejected,now);ch.stage=Stage::done;return;}
                if(!ch.stream)continue;
                const auto f=cat::classify_stream_frame(*ch.stream,*parsed);
                if(f==cat::FrameKind::unrelated)continue;
                if(f==cat::FrameKind::ignored)return;
                if(f==cat::FrameKind::malformed){record(s,"malformed_stream_frame",&ch);close(s,"protocol_error",Status::schema_mismatch);return;}
                if(f==cat::FrameKind::access_denied){
                    record(s,"subscription_access_denied",&ch);
                    for(auto& [other_id,other]:channels){
                        (void)other_id;
                        if(other.session!=s.id||other.stage==Stage::done)continue;
                        if(other.stage==Stage::pending){++stats.nacks;++operations.at(other.operation).nacks;}
                        end(other,Status::access_denied);
                    }
                    close(s,"subscription_access_denied",Status::access_denied);
                    return;
                }
                if(f==cat::FrameKind::nack){++stats.nacks;++operations.at(ch.operation).nacks;record(s,"nack",&ch);end(ch,Status::exchange_rejected);close(s,"subscription_rejected",Status::exchange_rejected);return;}
                if(f==cat::FrameKind::ack){
                    if((ch.stage==Stage::pending||ch.stage==Stage::removing)&&now>=ch.deadline){
                        close(s,"ack_timeout",Status::timeout);return;
                    }
                    if(ch.stage==Stage::removing){++stats.unsubscribe_acks;++operations.at(ch.operation).unsubscribe_acks;record(s,"unsubscribe_ack",&ch);ch.held.clear();ch.stream.reset();ch.upstream_sequence.reset();ch.resync_requested=false;ch.stale_reported=false;ch.session=0;ch.stage=ch.consumers.empty()?Stage::done:Stage::waiting;ch.due=now;
                        discard_early(ch);ch.book_update.reset();
                        if(ch.stage==Stage::waiting){if(ch.epoch==UINT64_MAX){end(ch,Status::resync_required);return;}++ch.epoch;ch.sequence=0;publish(ch,StreamState::connecting);}}
                    else if(ch.stage==Stage::pending){
                        ++stats.subscribe_acks;++operations.at(ch.operation).subscribe_acks;
                        record(s,"subscribe_ack",&ch);ch.stage=Stage::syncing;ch.stale_reported=false;
                        if(ch.retiring){discard_early(ch);return;}
                        ch.deadline=now+options.snapshot_timeout;publish(ch,StreamState::syncing);
                        if(!ch.full_book()&&!ch.early.empty()){
                            if(ch.data==cat::StreamData::event)++operations.at(ch.operation).first_events;
                            else ++operations.at(ch.operation).snapshots;
                            ch.stage=Stage::live;ch.last_failure=Status::ok;ch.stale_reported=false;
                            // Drain accounting before deliver() so an allocation
                            // failure cannot double-subtract early_bytes on shutdown.
                            auto buffered=std::move(ch.early);
                            ch.early.clear();
                            stats.queued_bytes-=ch.early_bytes;
                            ch.early_bytes=0;
                            for(auto& packet:buffered){
                                deliver(ch,std::move(packet.raw),Status::ok,packet.at,false,packet.utc_ms);
                            }
                        }
                    }
                    return;}
                const bool bybit=ch.stream->rule.wire==cat::StreamWire::bybit_args;
                const bool bybit_delta=ch.data==cat::StreamData::delta&&bybit;
                if((f==cat::FrameKind::snapshot||f==cat::FrameKind::event||f==cat::FrameKind::delta)&&
                    !ch.resync_requested&&(ch.stage==Stage::syncing||ch.stage==Stage::live||
                        (bybit&&ch.stage==Stage::pending))){
                    if(ch.retiring||ch.consumers.empty())return;
                    if(bybit&&!bybit_delta&&ch.stage==Stage::pending){
                        buffer_frame(ch,std::move(raw),now);return;
                    }
                    if(bybit_delta){
                        if(ch.full_book()){
                            full_delta(ch,*parsed,std::move(raw),now,s.opened);
                            return;
                        }
                        if(!bybit_sequence(ch,*parsed,f)){
                            if(ch.stage==Stage::pending){
                                discard_early(ch);ch.upstream_sequence.reset();ch.book_update.reset();return;
                            }
                            record(s,"bybit_sequence_resync",&ch);
                            if(++ch.binary_failures>options.max_reconnects){end(ch,Status::resync_required);close(s);return;}
                            request_resync(ch);return;
                        }
                        ch.binary_failures=0;
                        // Bybit can push its only baseline before subscribe ACK.
                        // Keep it private to the pending generation until ACK.
                        if(ch.stage==Stage::pending){
                            if(f==cat::FrameKind::snapshot)discard_early(ch);
                            buffer_frame(ch,std::move(raw),now);return;
                        }
                    }else if(ch.data==cat::StreamData::delta){
                        const auto seq=cat::bitget_depth_sequence(*parsed);
                        const bool accepted=seq&&((f==cat::FrameKind::snapshot&&seq->second==0&&(!ch.upstream_sequence||seq->first>*ch.upstream_sequence))||
                            (f==cat::FrameKind::delta&&ch.upstream_sequence&&seq->first>*ch.upstream_sequence&&
                             (seq->second==*ch.upstream_sequence||(ch.json_first_delta&&seq->second<*ch.upstream_sequence))));
                        if(!accepted){
                            record(s,"json_sequence_or_kind_mismatch",&ch);
                            if(++ch.binary_failures>options.max_reconnects){end(ch,Status::resync_required);close(s,"json_resync_exhausted",Status::resync_required);return;}
                            request_resync(ch);return;
                        }
                        ch.upstream_sequence=seq->first;ch.json_first_delta=f==cat::FrameKind::snapshot;ch.binary_failures=0;
                    }else if(f==cat::FrameKind::delta)return;
                    if(ch.stage==Stage::syncing){
                        if(f==cat::FrameKind::event){++operations.at(ch.operation).first_events;record(s,"first_event",&ch);}
                        else{++operations.at(ch.operation).snapshots;record(s,"first_snapshot",&ch);}
                    }
                    ch.stage=Stage::live;ch.stale_reported=false;ch.last_failure=Status::ok;if(now-s.opened>=60s)ch.failures=0;deliver(ch,std::move(raw),Status::ok,now);return;}
                // Data before ACK or during resync is never delivered.
                return;
            }
            ++stats.unmatched_frames;
            if(!s.unmatched_reported){record(s,"unmatched_frame");s.unmatched_reported=true;}
        }
        // Не выдаём ошибку TLS/DNS за успешное подключение. Stage —
        // наблюдаемая стадия, не доказательство конкретной сетевой причины.
        static Status transport_status(const WsTransportEvent& e)noexcept{
            if(e.http_status==429||e.http_status==418)return Status::rate_limited;
            if(e.error==std::errc::timed_out)return Status::timeout;
            switch(e.stage){
            case WsTransportStage::dns:return Status::dns_error;
            case WsTransportStage::tls:return Status::tls_error;
            case WsTransportStage::upgrade:return e.http_status>=400?Status::upstream_error:Status::protocol_error;
            case WsTransportStage::tcp:case WsTransportStage::read:case WsTransportStage::write:case WsTransportStage::close:return Status::network_error;
            case WsTransportStage::callback:return Status::internal_error;
            case WsTransportStage::none:return Status::unavailable;
            }
            return Status::unavailable;
        }
        void event(WsTransportEvent e,Clock::time_point now){auto i=sessions.find(e.session);if(i==sessions.end())return;auto& s=i->second;
            switch(e.kind){
            case WsEventKind::connecting:
                // Один transport handle на физическую попытку, automatic reconnect=0.
                if(s.generation&&s.generation!=e.token)break;
                if(!s.generation)s.generation=e.token;
                record(s,"connecting",nullptr,&e);break;
            case WsEventKind::opened:
                if(!e.token||(s.generation&&s.generation!=e.token)||s.open)break;
                s.generation=e.token;
                finish_ticket(s.connect_ticket);if(s.closing){transport->abort(s.id);break;}
                ++stats.opened;record(s,"opened",nullptr,&e);
                s.open=true;s.opened=now;s.login_deadline=now+options.ack_timeout;s.next_ping=now+(s.profile.heartbeat==cat::Heartbeat::client_text?30s:20s);
                if(s.binding){
                    if(!s.binding->authorized()||(s.upgrade_expiry!=Clock::time_point{}&&now>=s.upgrade_expiry)){
                        close(s,"upgrade_expired_or_revoked",Status::auth_failed);break;
                    }
                    // Successful verified WSS Upgrade is the adapter's
                    // authentication proof only in explicit upgrade-only mode.
                    if(!s.binding->login){
                        if(s.upgrade_expiry==Clock::time_point{}){close(s,"missing_upgrade_grant",Status::config_error);break;}
                        s.authenticated=true;s.auth_expiry=s.upgrade_expiry;s.renew_due=renewal_at(now,s.auth_expiry);record(s,"upgrade_auth_ack");
                    }
                }break;
            case WsEventKind::sent:{auto t=s.tickets.find(e.token);if(t==s.tickets.end())break;finish_ticket(t->second);s.tickets.erase(t);
                if(!e.success){record(s,"write_failed",nullptr,&e);close(s,"write_failed",transport_status(e));}break;}
            case WsEventKind::message:
                if(e.token==s.generation&&s.generation)message(s,std::move(e),now);
                break;
            case WsEventKind::disconnected:
                if(s.generation&&e.token!=s.generation)break;
                if(!s.generation)s.generation=e.token;
                ++stats.disconnected;record(s,"disconnected",nullptr,&e);
                if(e.http_status==418||(s.exchange=="bybit"&&e.http_status==403)){
                    const auto until=now+(e.http_status==418?72h:10min);
                    if(!limiter->ban_live(s.context,until))throw std::runtime_error("quota ban");
                    s.ban_until=until;
                }else if(e.http_status==429){if(!limiter->block_live(s.context,now+60s))throw std::runtime_error("quota block");}
                close(s,"transport_disconnected",s.ban_until?Status::rate_limited:transport_status(e));break;
            case WsEventKind::stopped:
                if(!s.generation||e.token==s.generation)stopped(e.session,now);
                break;
            }
        }
        std::size_t assigned(std::uint64_t sid)const{return static_cast<std::size_t>(std::ranges::count_if(channels,[sid](const auto& p){return p.second.session==sid;}));}
        void start_session(Session& s,Clock::time_point now){
            if(s.started||s.closing||now<s.connect_due)return;
            if(now>=s.connect_deadline){close(s,"provision_deadline",Status::timeout);return;}
            if(s.binding&&!s.binding->authorized()){close(s,"provision_revoked",Status::access_denied);return;}
            if(s.binding&&s.binding->upgrade&&!s.upgrade_grant){
                s.provision_invoked=true;
                std::expected<std::optional<WsUpgradeGrant>,Status> grant=std::unexpected(Status::unavailable);
                try{grant=s.binding->upgrade(s.id,s.connect_deadline,s.provision_stop.get_token());}catch(...){grant=std::unexpected(Status::unavailable);}
                if(!grant){
                    // AUTH_REQUIRED/NACK не запускают reconnect storm. Новая
                    // авторизация требует нового явного consumer admission.
                    for(auto& [id,ch]:channels){(void)id;if(ch.session==s.id&&ch.stage!=Stage::done)end(ch,grant.error());}
                    close(s,"provision_failed",grant.error());return;
                }
                if(!*grant)return;
                if(!valid_upgrade_grant(**grant,now)){close(s,"invalid_upgrade_grant",Status::auth_failed);return;}
                s.upgrade_grant=std::move(**grant);
            }
            if(s.upgrade_grant&&!valid_upgrade_grant(*s.upgrade_grant,now)){close(s,"upgrade_grant_expired",Status::auth_failed);return;}
            const auto plan=cat::quota_plan(s.profile.quotas,cat::QuotaAction::connect);
            if(!plan){close(s,"connect_quota_invalid",Status::config_error);return;}
            auto decision=limiter->reserve_live(s.context,plan->rates);
            if(!decision){close(s,"connect_quota_error",Status::overloaded);return;}
            if(!decision->admitted){
                ++stats.quota_denials;s.connect_due=std::min(decision->next,now+1s);
                for(auto& [id,ch]:channels){(void)id;if(ch.session==s.id&&ch.stage!=Stage::done){
                    ++operations.at(ch.operation).quota_denials;publish(ch,StreamState::rate_limited,Status::rate_limited);}}
                return;
            }
            s.connect_ticket=decision->ticket;
            if(s.upgrade_grant)s.upgrade_expiry=s.upgrade_grant->expires;
            record(s,"connect_admission");
            auto open=[&]{return s.binding?transport->connect_authenticated(s.id,s.profile,
                s.upgrade_grant?&*s.upgrade_grant:nullptr):transport->connect(s.id,s.profile);};
            // No secret retained in scheduler after connection admission.
            const bool accepted=s.binding?s.binding->gate(open):open();s.upgrade_grant.reset();
            if(!accepted){++stats.connect_rejected;record(s,"connect_rejected");close(s,"connect_rejected",Status::unavailable);return;}
            s.started=true;++stats.connects;
        }
        bool prepare_subscription_access(Channel& ch,Clock::time_point now){
            if(!ch.binding||!ch.binding->preflight)return true;
            if(ch.proof_deadline==Clock::time_point{})ch.proof_deadline=ch.is_rpc?ch.deadline:now+options.ack_timeout;
            auto proof=ch.binding->preflight(ch.proof_deadline,ch.proof_stop.get_token());
            if(!proof){end(ch,proof.error());return false;}
            if(!*proof)return false;
            ch.proof_deadline={};
            return true;
        }
        void attach(Channel& ch,Clock::time_point now){
            if(ch.session||ch.due>now||ch.consumers.empty()||ch.stage!=Stage::waiting)return;
            // Enforce at most one active/removing/retiring channel per topic
            // so pending commands and unkeyed COMMAND_RESP never collide.
            if(!ch.is_rpc&&std::ranges::any_of(channels,[&](const auto& entry){
                const auto& other=entry.second;
                return other.id!=ch.id&&other.stage!=Stage::done&&same_channel_key(other,ch);
            }))return;
            if(!prepare_subscription_access(ch,now))return;
            const auto& id=ch.revision->exchange();
            auto channel_limit=options.max_channels_per_session;
            if(!ch.is_rpc){auto plan=cat::quota_plan(ch.profile.quotas,cat::QuotaAction::subscribe);if(!plan){end(ch,Status::unsupported_operation);return;}
                for(const auto& q:plan->acquire)if(q.scope==cat::Scope::connection)channel_limit=std::min(channel_limit,static_cast<std::size_t>(q.maximum/q.count));}
            for(auto& [sid,s]:sessions){if(!s.closing&&s.exchange==id&&same_profile(s.profile,ch.profile)&&s.trusted==(ch.trusted!=nullptr)&&
                ((!s.binding&&!ch.binding)||(s.binding&&ch.binding&&same_binding(*s.binding,*ch.binding)))&&assigned(sid)<channel_limit){ch.session=sid;s.idle_since={};return;}}
            if(sessions.size()>=options.max_sessions){++operations.at(ch.operation).capacity_denials;return;}
            const auto plan=cat::quota_plan(ch.profile.quotas,cat::QuotaAction::connect);if(!plan){end(ch,Status::unsupported_operation);return;}
            Session s;s.id=allocate_session();if(!s.id)throw std::runtime_error("session ID exhausted");
            s.exchange=id;s.profile=ch.profile;s.binding=ch.binding;s.trusted=ch.trusted!=nullptr;
            s.context=ch.binding?ch.binding->quota:QuotaContext{id,ch.profile.environment==Environment::live?"live":"demo",options.egress,{},{},{},{}};
            s.context.connection="ws-"+std::to_string(s.id);
            if(!capacity(s,plan->acquire)){++operations.at(ch.operation).capacity_denials;return;}
            if(ch.binding&&ch.binding->upgrade){
                // Slot and capacity reserved while a bounded provider poll is pending.
                // Rate charge occurs only immediately before physical connect.
                s.connect_deadline=now+20s;s.held=plan->acquire;const auto sid=s.id;
                auto [it,inserted]=sessions.emplace(sid,std::move(s));if(!inserted)throw std::runtime_error("duplicate session");
                ch.session=sid;publish(ch,StreamState::connecting,ch.last_failure);start_session(it->second,now);return;
            }
            // Public and signed-login sessions retain the accepted connect path.
            auto decision=s.exchange=="bybit"?limiter->reserve_connection_live(s.context,*plan):
                limiter->reserve_live(s.context,plan->rates);
            if(!decision)throw std::runtime_error("connect quota");
            if(!decision->admitted){++stats.quota_denials;++operations.at(ch.operation).quota_denials;
                if(!ch.connect_blocked){record(s,"connect_quota_denied",&ch);ch.connect_blocked=true;}ch.due=std::min(decision->next,now+1s);publish(ch,StreamState::rate_limited,Status::rate_limited);return;}
            ch.connect_blocked=false;s.connect_ticket=decision->ticket;s.connect_deadline=now+20s;
            const auto sid=s.id;
            const auto context=s.context;
            try{s.held=plan->acquire;sessions.emplace(sid,std::move(s));}
            catch(...){auto ticket=decision->ticket;finish_ticket(ticket);
                if(id=="bybit")(void)limiter->retire_connection(context);
                throw;}
            auto it=sessions.find(sid);ch.session=sid;publish(ch,StreamState::connecting,ch.last_failure);
            record(it->second,"connect_admission",&ch);
            auto open=[&]{return it->second.binding?transport->connect_authenticated(sid,it->second.profile):transport->connect(sid,it->second.profile);};
            if(!(it->second.binding?it->second.binding->gate(open):open())){++stats.connect_rejected;record(it->second,"connect_rejected",&ch);stopped(sid,now);return;}
            it->second.started=true;++stats.connects;
        }
        void step(Clock::time_point now){
            auto batch=transport->drain();if(batch.fatal)throw std::runtime_error("transport mailbox overflow");
            now=Clock::now();
            for(auto& e:batch.events)event(std::move(e),Clock::now());
            now=Clock::now();
            std::vector<std::uint64_t> unopened_closed;
            for(auto& [sid,s]:sessions){
                if(!s.started){
                    if(!s.closing&&assigned(sid)==0)close(s,"unused_provision");
                    if(!s.closing)start_session(s,now);
                    if(s.closing)unopened_closed.push_back(sid);
                    continue;
                }
                if(s.closing)continue;
                if(const auto ban=limiter->banned_until_live(s.context);!ban){close(s,"ban_check_failed",Status::internal_error);continue;}
                else if(*ban){s.ban_until=*ban;close(s,"ip_banned",Status::rate_limited);continue;}
                if(!s.open){if(now>=s.connect_deadline)close(s,"connect_deadline",Status::timeout);continue;}
                if(!authenticate_session(s,now))continue;
                if(s.exchange=="binance"&&now-s.opened>=std::chrono::hours(23)+50min){close(s,"scheduled_rollover");continue;}
                if(!heartbeat(s,now))continue;
                if(assigned(sid)==0){if(s.idle_since==Clock::time_point{})s.idle_since=now;if(now-s.idle_since>=options.idle_timeout)close(s,"idle_close");}
                else s.idle_since={};
            }
            for(auto id:unopened_closed)stopped(id,now);
            // Round-robin starting point across active channels. Every
            // pass considers each channel once; oldest ID cannot monopolize
            // shared quota. Session control work above retains precedence.
            auto channel=channels.upper_bound(channel_cursor);
            if(channel==channels.end())channel=channels.begin();
            if(channel!=channels.end())channel_cursor=channel->first;
            for(auto remaining=channels.size();remaining>0;--remaining){
                if(channel==channels.end())channel=channels.begin();
                auto& ch=(channel++)->second;
                if(ch.stage==Stage::done)continue;
                if(ch.binding&&!ch.binding->authorized()){
                    end(ch,Status::access_denied);
                    if(auto session=sessions.find(ch.session);session!=sessions.end())close(session->second,"credential_revoked",Status::access_denied);
                    continue;
                }
                if(ch.is_rpc&&now>=ch.deadline){end(ch,Status::timeout);continue;}
                if(ch.consumers.empty()&&!ch.session){(void)ch.proof_stop.request_stop();ch.stage=Stage::done;continue;}
                if(ch.consumers.empty()&&ch.stage==Stage::waiting){ch.stage=Stage::done;continue;}
                if(!ch.session)attach(ch,now);
                auto it=sessions.find(ch.session);if(it==sessions.end()||!it->second.open||it->second.closing)continue;
                auto& s=it->second;if(s.pong_due||(s.binding&&!s.authenticated))continue;
                if(!ch.is_rpc&&(ch.stage==Stage::pending||ch.stage==Stage::removing)&&now>=ch.deadline){record(s,ch.stage==Stage::pending?"subscribe_ack_timeout":"unsubscribe_ack_timeout",&ch);close(s,"ack_timeout",Status::timeout);continue;}
                if(ch.full_book()&&ch.stage==Stage::syncing&&!ch.resync_requested&&!ch.retiring){
                    bootstrap_full(ch,now);
                    if(s.closing)continue;
                }
                // Snapshot freshness != transport liveness. Изменяем статус,
                // но не создаём reconnect storm в тихом рынке. Новый snapshot
                // снова делает канал LIVE; heartbeat имеет отдельный таймер.
                if(!ch.is_rpc&&!(ch.trusted&&ch.trusted->quiet_events)&&!ch.consumers.empty()&&((ch.stage==Stage::syncing&&now>=ch.deadline)||
                    (ch.stage==Stage::live&&now-ch.last_data>=options.snapshot_timeout))){
                    if(!ch.stale_reported){record(s,ch.stage==Stage::syncing?"snapshot_timeout":"snapshot_stale",&ch);ch.stale_reported=true;}
                    if(ch.needs_baseline()){
                        if(ch.stage==Stage::syncing){
                            if(ch.full_book()){isolate_channel_failure(ch,Status::timeout,now);continue;}
                            close(s,"snapshot_timeout",Status::timeout);continue;
                        }
                        request_resync(ch);
                    }else publish(ch,StreamState::stale,Status::unavailable);
                }
                if(now<ch.quota_retry)continue;
                if(ch.trusted){
                    if(ch.stage==Stage::waiting)(void)trusted_send(s,ch,now,false);
                    else if(!ch.is_rpc&&(ch.stage==Stage::live||ch.stage==Stage::syncing)&&
                            (ch.resync_requested||(ch.consumers.empty()&&now-ch.empty_since>=options.unsubscribe_grace)))
                        (void)trusted_send(s,ch,now,true);
                    continue;
                }
                if(ch.stage==Stage::waiting){
                    if(ch.is_rpc){auto req=cat::prepare_rpc(ch.revision->protocols(),ch.operation,ch.params,wire_id());if(!req){end(ch,Status::unsupported_operation);continue;}
                        if(send(s,req->quota,std::stoull(req->request_id),req->message,now,&ch)){ch.rpc=std::move(*req);ch.stage=Stage::pending;++stats.rpcs;publish(ch,StreamState::subscribing);}continue;}
                    if(!prepare_subscription_access(ch,now))continue;
                    auto req=cat::prepare_stream(ch.revision->protocols(),ch.operation,ch.params,cat::StreamCommand::subscribe,{wire_id(),utc_seconds()});
                    if(!req){end(ch,Status::unsupported_operation);continue;}
                    if(!capacity(s,req->quota.acquire)){++operations.at(ch.operation).capacity_denials;publish(ch,StreamState::rate_limited,Status::rate_limited);continue;}
                    if(send(s,req->quota,req->numeric_id,req->message,now,&ch)){ch.held=req->quota.acquire;ch.stream=std::move(*req);ch.stage=Stage::pending;ch.deadline=now+options.ack_timeout;++stats.subscribes;record(s,"subscribe_send_admitted",&ch);publish(ch,StreamState::subscribing);}
                    else if(!s.closing)publish(ch,StreamState::rate_limited,Status::rate_limited);
                }else if(!ch.is_rpc&&(ch.stage==Stage::live||ch.stage==Stage::syncing)&&
                    (ch.resync_requested||(ch.consumers.empty()&&now-ch.empty_since>=options.unsubscribe_grace))){
                    auto req=cat::prepare_stream(ch.revision->protocols(),ch.operation,ch.params,cat::StreamCommand::unsubscribe,{wire_id(),utc_seconds()});
                    if(!req){close(s);continue;}
                    if(send(s,req->quota,req->numeric_id,req->message,now,&ch,true)){ch.stream=std::move(*req);ch.stage=Stage::removing;ch.deadline=now+options.ack_timeout;++stats.unsubscribes;record(s,"unsubscribe_send_admitted",&ch);}
                }
            }
            // Успешная RPC больше не держит канал. Failed subscribe с lease
            // остаётся до stop; никакого преждевременного release.
            std::erase_if(channels,[](const auto& p){return p.second.stage==Stage::done&&p.second.held.empty();});
        }
        void run(std::stop_token stop){std::unique_lock lock(mutex);
            try{while(!stop.stop_requested()&&!closed){step(Clock::now());const auto delay=sessions.empty()&&channels.empty()?1s:25ms;
                lock.unlock();try{transport->wait_for(delay);}catch(...){lock.lock();throw;}lock.lock();}}
            catch(...){closed=true;for(auto& [id,c]:consumers){(void)id;if(!c.state.terminal){clear(c);c.state={StreamState::unavailable,c.state.epoch,Status::internal_error,true,0};}}}
            closed=true;for(auto& [id,s]:sessions){(void)id;(void)s.provision_stop.request_stop();}
            lock.unlock();transport->shutdown();lock.lock();
            // Физический transport drain уже завершён; теперь можно release.
            for(auto& [id,s]:sessions){(void)id;try{finish_ticket(s.connect_ticket);for(auto& [token,ticket]:s.tickets){(void)token;finish_ticket(ticket);} (void)limiter->retire_connection(s.context);}catch(...){}}
            for(const auto& [id,ch]:channels){(void)id;stats.queued_bytes-=ch.early_bytes;}
            sessions.clear();channels.clear();for(auto& [id,c]:consumers){(void)id;if(!c.state.terminal){clear(c);c.state={StreamState::unavailable,c.state.epoch,Status::unavailable,true,0};}}
        }
        std::expected<std::uint64_t,Status> admit(std::string_view principal,std::string_view op,std::string_view raw,bool rpc,
            Clock::time_point deadline,std::shared_ptr<WsBinding> binding={}){
            if(!valid_identifier(principal)||raw.size()>4096)return std::unexpected(Status::invalid_request);
            if(!options.enabled_operations.contains(op))return std::unexpected(Status::access_denied);
            qxs::JsonLimits limits;limits.max_bytes=4096;limits.max_depth=8;limits.max_nodes=128;
            auto params=qxs::parse_json(raw,limits);if(!params)return std::unexpected(Status::invalid_request);
            Channel ch;ch.operation=op;ch.params=std::move(*params);ch.is_rpc=rpc;ch.deadline=deadline;
            if(rpc){auto r=snapshot->resolve_rpc(op);if(!r)return std::unexpected(Status::unsupported_operation);ch.revision=r->revision;
                auto p=cat::prepare_rpc(ch.revision->protocols(),op,ch.params,1);if(!p)return std::unexpected(Status::invalid_request);ch.profile=p->profile;
            }else{auto r=snapshot->resolve_stream(op);if(!r)return std::unexpected(Status::unsupported_operation);ch.revision=r->revision;
                auto p=cat::prepare_stream(ch.revision->protocols(),op,ch.params,cat::StreamCommand::subscribe,{1,utc_seconds()});if(!p)return std::unexpected(Status::invalid_request);
                const bool bingx_events=p->rule.wire==cat::StreamWire::bingx_data_type&&p->rule.data==cat::StreamData::event;
                if(p->rule.wire==cat::StreamWire::bybit_args&&p->rule.channel=="orderbook.full"&&
                   !options.snapshot_engine)return std::unexpected(Status::unsupported_operation);
                if(p->rule.data!=cat::StreamData::snapshot&&!p->profile.binary_decoder&&
                    p->rule.wire!=cat::StreamWire::bitget_args&&p->rule.wire!=cat::StreamWire::bybit_args&&
                    !bingx_events)return std::unexpected(Status::unsupported_operation);
                if(p->profile.access==Access::private_account){
                    if(!binding||binding->principal!=principal||!valid_binding(*binding,p->identity)||
                        !binding->authorized()||!binding->login||p->profile.auth!=cat::SessionAuth::signed_login)
                        return std::unexpected(Status::access_denied);
                    ch.binding=std::move(binding);
                }else if(binding)return std::unexpected(Status::access_denied);
                ch.symbol=p->symbol;ch.instrument_type=p->instrument_type;ch.interval=p->interval;ch.data=p->rule.data;ch.profile=p->profile;}
            if(ch.profile.environment==Environment::unspecified)return std::unexpected(Status::unsupported_operation);
            return admit_channel(principal,std::move(ch));
        }
        std::expected<std::uint64_t,Status> admit_trusted(std::string_view principal,std::string_view op,
            std::string_view raw,Clock::time_point deadline,std::shared_ptr<WsBinding> binding){
            if(!valid_identifier(principal)||raw.empty()||raw.size()>65536||!options.trusted_operations)return std::unexpected(Status::invalid_request);
            auto contract=options.trusted_operations->find(op);
            if(contract==options.trusted_operations->end())return std::unexpected(Status::unsupported_operation);
            const auto& id=contract->second.identity;
            auto revision=snapshot->exchange(id.exchange);
            if(!revision||revision->id()!=id.catalog_revision||id.id!=op||snapshot->resolve(op)||snapshot->resolve_stream(op)||snapshot->resolve_rpc(op)||!contract->second.prepare||!contract->second.classify)return std::unexpected(Status::config_error);
            const auto* profile=revision->protocols().profile(id.profile);
            if(!profile||profile->environment!=id.environment||profile->access!=id.access||(profile->endpoint.empty()&&(!binding||binding->provisioned_endpoint.empty()))||
                (id.kind!=OperationKind::websocket_subscription&&id.kind!=OperationKind::websocket_rpc)||
                (id.kind==OperationKind::websocket_subscription&&profile->protocol!=cat::Protocol::websocket_stream)||
                (id.kind==OperationKind::websocket_rpc&&profile->protocol!=cat::Protocol::websocket_rpc&&
                 !(profile->protocol==cat::Protocol::websocket_stream&&profile->access==Access::private_account&&cat::quota_plan(profile->quotas,cat::QuotaAction::rpc))))return std::unexpected(Status::config_error);
            if(id.access==Access::private_account){
                if(!binding||binding->principal!=principal||!valid_binding(*binding,id)||!binding->authorized()||(id.effect!=Effect::read&&!binding->write_admitted.exchange(false))||
                    (profile->auth!=cat::SessionAuth::signed_login&&profile->auth!=cat::SessionAuth::api_key&&profile->auth!=cat::SessionAuth::listen_key&&profile->auth!=cat::SessionAuth::oauth))return std::unexpected(Status::access_denied);
            }else if(id.access!=Access::public_data||id.effect!=Effect::read||binding||profile->auth!=cat::SessionAuth::none||id.environment==Environment::unspecified)return std::unexpected(Status::access_denied);
            if(id.effect==Effect::unspecified||(id.kind==OperationKind::websocket_subscription&&id.effect!=Effect::read))return std::unexpected(Status::config_error);
            qxs::JsonLimits limits;limits.max_bytes=contract->second.bind_request?65536U:4096U;limits.max_depth=12;limits.max_nodes=contract->second.bind_request?4096U:128U;
            const auto params=qxs::parse_json(raw,limits);if(!params||!params->is_object())return std::unexpected(Status::invalid_request);
            // Validate before allocating consumer or connecting. This call
            // only compiles unsigned parameters, never dispatches anything.
            auto prepared=contract->second.prepare(raw,1,false);if(!prepared)return std::unexpected(prepared.error());
            Channel ch;ch.operation=op;ch.symbol=params->as_object().empty()?"{}":std::string(raw);ch.raw_params=raw;ch.revision=std::move(revision);
            ch.profile=*profile;
            if(ch.profile.endpoint.empty())ch.profile.endpoint=binding->provisioned_endpoint;
            ch.trusted=&contract->second;ch.binding=std::move(binding);ch.is_rpc=id.kind==OperationKind::websocket_rpc;ch.deadline=deadline;
            return admit_channel(principal,std::move(ch));
        }
        std::expected<std::uint64_t,Status> admit_channel(std::string_view principal,Channel ch){
            std::lock_guard lock(mutex);if(closed)return std::unexpected(Status::unavailable);
            const bool rpc=ch.is_rpc;const auto deadline=ch.deadline;
            if(rpc&&(deadline<=Clock::now()||deadline>Clock::now()+60s))return std::unexpected(Status::invalid_request);
            if(consumers.size()>=options.max_consumers||static_cast<std::size_t>(std::ranges::count_if(consumers,[principal](const auto& p){return p.second.principal==principal;}))>=options.max_per_principal||next_id>=UINT64_MAX-2)return std::unexpected(Status::overloaded);
            // Same snapshot stream shares exactly one upstream subscription;
            // no reuse of terminal or removing channels until ACK received.
            auto found=channels.end();if(!rpc)found=std::ranges::find_if(channels,[&](const auto& p){const auto& old=p.second;return !old.retiring&&old.stage!=Stage::done&&same_channel_key(old,ch);});
            if(found==channels.end()){
                if(channels.size()>=options.max_consumers+options.max_sessions*options.max_channels_per_session)return std::unexpected(Status::overloaded);
                ch.id=next_id++;found=channels.emplace(ch.id,std::move(ch)).first;
            }
            const auto id=next_id++;Consumer c;c.principal=principal;c.channel=found->first;c.rpc=rpc;c.state.epoch=found->second.epoch;
            const auto& shared=found->second;
            const auto session=sessions.find(shared.session);
            const bool attached=session!=sessions.end()&&session->second.open&&!session->second.closing&&
                (!shared.binding||session->second.authenticated);
            c.state.state=StreamState::connecting;
            if(attached&&(shared.stage==Stage::live||shared.stage==Stage::syncing)){
                c.state.state=shared.trusted&&shared.trusted->quiet_events&&shared.stage==Stage::live?
                    StreamState::live:StreamState::syncing;
                if(shared.stale_reported&&!shared.needs_baseline()){
                    c.state.state=StreamState::stale;
                    c.state.status=Status::unavailable;
                }
                if(shared.needs_baseline()&&shared.resync_requested){
                    c.state.state=StreamState::resync_required;
                    c.state.status=Status::resync_required;
                }
            }
            consumers.emplace(id,std::move(c));try{found->second.consumers.insert(id);}catch(...){consumers.erase(id);throw;}
            // A new consumer may join a BBO/event stream at its next
            // packet. Depth deltas cannot be replayed without the baseline.
            if(attached&&shared.needs_baseline()&&shared.stage==Stage::live){
                if(found->second.resync_requested)publish(found->second,StreamState::resync_required,Status::resync_required);
                else request_resync(found->second);
            }
            transport->notify();return id;
        }
    };
    WsEngine::WsEngine(std::unique_ptr<Impl> p):impl_(std::move(p)){}
    std::expected<std::unique_ptr<WsEngine>,Status> WsEngine::create(cat::MultiRevision::Ptr s,WsOptions o,std::shared_ptr<RateLimiter> l,std::unique_ptr<WsTransport> t){
        if(!s||!l||!t||!options_ok(o))return std::unexpected(Status::config_error);
        try{auto p=std::make_unique<Impl>(std::move(s),std::move(o),std::move(l),std::move(t));auto result=std::unique_ptr<WsEngine>(new WsEngine(std::move(p)));
            auto* self=result->impl_.get();self->worker=std::jthread([self](std::stop_token stop){self->run(stop);});return result;}
        catch(...){return std::unexpected(Status::internal_error);}}
    WsEngine::~WsEngine(){shutdown();}
    std::expected<std::uint64_t,Status> WsEngine::subscribe(std::string_view principal,std::string_view op,std::string_view params,
        std::shared_ptr<WsBinding> binding){try{return impl_->admit(principal,op,params,false,{},std::move(binding));}catch(...){return std::unexpected(Status::overloaded);}}
    std::expected<std::uint64_t,Status> WsEngine::rpc(std::string_view principal,std::string_view op,std::string_view params,Clock::time_point deadline){try{return impl_->admit(principal,op,params,true,deadline);}catch(...){return std::unexpected(Status::overloaded);}}
    std::expected<std::uint64_t,Status> WsEngine::trusted(std::string_view principal,std::string_view op,
        std::string_view params,Clock::time_point deadline,std::shared_ptr<WsBinding> binding){
        try{return impl_->admit_trusted(principal,op,params,deadline,std::move(binding));}
        catch(...){return std::unexpected(Status::overloaded);}
    }
    std::optional<WsConsumerState> WsEngine::state(std::string_view principal,std::uint64_t id)const{auto& p=*impl_;std::lock_guard lock(p.mutex);auto i=p.consumers.find(id);if(i==p.consumers.end()||i->second.principal!=principal)return {};auto state=i->second.state;state.queued=i->second.queue.size();return state;}
    std::optional<WsPacket> WsEngine::next(std::string_view principal,std::uint64_t id){
        return next_in_epoch(principal,id,{});
    }
    std::optional<WsPacket> WsEngine::next_in_epoch(std::string_view principal,std::uint64_t id,
                                                   std::optional<std::uint64_t> expected){
        auto& p=*impl_;std::lock_guard lock(p.mutex);auto i=p.consumers.find(id);
        if(i==p.consumers.end()||i->second.principal!=principal||i->second.queue.empty())return {};
        auto& c=i->second;
        if(expected&&c.queue.front().epoch!=*expected)return {};
        if(auto ch=p.channels.find(c.channel);ch!=p.channels.end()&&ch->second.binding&&!ch->second.is_rpc&&!ch->second.binding->authorized()){
            p.clear(c);c.state={StreamState::unavailable,c.state.epoch,Status::access_denied,true,0};return {};
        }
        if(auto ch=p.channels.find(c.channel);ch!=p.channels.end()&&ch->second.binding&&!ch->second.is_rpc){
            auto session=p.sessions.find(ch->second.session);
            if(session==p.sessions.end()||!session->second.authenticated||Clock::now()>=session->second.renew_due){
                p.clear(c);p.transport->notify();return {};
            }
        }
        auto packet=std::move(c.queue.front());c.queue.pop_front();c.bytes-=packet.raw->size();p.stats.queued_bytes-=packet.raw->size();return packet;}
    std::optional<WsRpcPoll> WsEngine::poll_rpc(std::string_view principal,std::uint64_t id){
        auto& p=*impl_;
        std::lock_guard lock(p.mutex);
        auto i=p.consumers.find(id);
        if(i==p.consumers.end()||i->second.principal!=principal||!i->second.rpc)return {};
        auto& c=i->second;
        // deliver() публикует пакет и terminal под тем же mutex. При
        // раздельном next()/state() можно потерять уже полученный ACK.
        WsRpcPoll out{c.state,{}};
        if(!c.queue.empty()){
            auto packet=std::move(c.queue.front());c.queue.pop_front();
            c.bytes-=packet.raw->size();p.stats.queued_bytes-=packet.raw->size();
            out.packet.emplace(std::move(packet));
        }
        out.state.queued=c.queue.size();
        // Durable evidence доступен доверенному worker после revoke;
        // выдача результата наружу по-прежнему проверяет актуальный ACL.
        return out;
    }
    bool WsEngine::unsubscribe(std::string_view principal,std::uint64_t id){auto& p=*impl_;std::lock_guard lock(p.mutex);auto i=p.consumers.find(id);if(i==p.consumers.end()||i->second.principal!=principal)return false;
        if(auto ch=p.channels.find(i->second.channel);ch!=p.channels.end()){
            ch->second.consumers.erase(id);
            if(ch->second.consumers.empty()){
                const auto now=Clock::now();
                const bool had_baseline=ch->second.stage==Impl::Stage::pending&&!ch->second.full_book()&&
                    ch->second.needs_baseline()&&(!ch->second.early.empty()||ch->second.upstream_sequence.has_value());
                ch->second.empty_since=now;
                p.discard_early(ch->second);
                if(ch->second.stage==Impl::Stage::pending){
                    ch->second.upstream_sequence.reset();
                    ch->second.book_update.reset();
                    if(had_baseline){
                        ch->second.retiring=true;
                        ch->second.empty_since=now-p.options.unsubscribe_grace;
                    }
                }
            }
        }
        p.clear(i->second);p.consumers.erase(i);p.transport->notify();return true;}
    WsStats WsEngine::statistics()const{auto& p=*impl_;std::lock_guard lock(p.mutex);auto s=p.stats;s.sessions=p.sessions.size();s.channels=p.channels.size();s.consumers=p.consumers.size();return s;}
    WsStats WsEngine::statistics(WsProfiles& profiles)const{
        auto& p=*impl_;std::lock_guard lock(p.mutex);
        const auto now=Clock::now();
        profiles.clear();
        for(const auto& [id,s]:p.sessions){
            (void)id;
            if(s.binding||s.profile.access!=Access::public_data)continue;
            auto& view=profiles[s.exchange+"."+s.profile.id];
            ++view.sessions;
            if(s.open&&!s.closing)++view.open;
        }
        for(const auto& [id,ch]:p.channels){
            (void)id;
            if(ch.binding||ch.is_rpc||ch.profile.access!=Access::public_data)continue;
            auto& view=profiles[ch.revision->exchange()+"."+ch.profile.id];
            ++view.channels;view.consumers+=ch.consumers.size();
            const auto session=p.sessions.find(ch.session);
            if(session!=p.sessions.end()&&session->second.open&&!session->second.closing&&
               ch.stage==Impl::Stage::live&&!ch.stale_reported&&!ch.resync_requested)++view.live;
            if(ch.last_data!=Clock::time_point{}){
                const auto age=std::chrono::duration_cast<std::chrono::milliseconds>(now-ch.last_data);
                if(!view.last_data_age||age<*view.last_data_age)view.last_data_age=age;
            }
        }
        auto total=p.stats;total.sessions=p.sessions.size();total.channels=p.channels.size();
        total.consumers=p.consumers.size();return total;
    }
    std::vector<WsDiagnostic> WsEngine::diagnostics()const{auto& p=*impl_;std::lock_guard lock(p.mutex);return {p.trace.begin(),p.trace.end()};}
    std::map<std::string,WsOperationStats,std::less<>> WsEngine::operation_statistics()const{auto& p=*impl_;std::lock_guard lock(p.mutex);return p.operations;}
    void WsEngine::shutdown()noexcept{auto& p=*impl_;std::lock_guard shutdown(p.shutdown_mutex);if(p.worker.joinable()){p.worker.request_stop();p.transport->notify();p.worker.join();}}
}
