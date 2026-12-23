#include "execution/rate_limiter.hpp"
#include <algorithm>
#include <new>
#include <stdexcept>

namespace quaxis::gateway::execution {
    namespace {
        using namespace std::chrono_literals;
        bool id(std::string_view s) {
            return !s.empty() && s.size()<=128 && std::ranges::all_of(s,[](char c){
                return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c=='_';
            });
        }
        bool context_ok(const QuotaContext& c) {
            return id(c.exchange)&&id(c.environment)&&id(c.egress);
        }
        std::string_view subject(const QuotaContext& c,catalog::Scope scope) {
            switch(scope) {
            case catalog::Scope::ip:return c.egress;
            case catalog::Scope::uid:return c.uid;
            case catalog::Scope::account:return c.account;
            case catalog::Scope::api_key:return c.credential;
            case catalog::Scope::connection:return c.connection;
            case catalog::Scope::master_account:return c.master_account;
            }
            return {};
        }
        auto invalid() {return std::unexpected(LimitIssue::invalid_context);}
        auto exhausted() {return std::unexpected(LimitIssue::exhausted_resources);}
    }
    RateLimiter::RateLimiter(std::size_t max_buckets,std::size_t max_events)
        :max_buckets_(max_buckets),max_events_(max_events) {
        if (!max_buckets||!max_events) throw std::invalid_argument("invalid rate limiter bounds");
    }
    QuotaSnapshot RateLimiter::statistics(){
        std::lock_guard lock(mutex_);
        const auto now=Clock::now();
        QuotaSnapshot out;
        out.connection_leases=connections_.size();
        for(const auto& [key,block]:blocks_){
            (void)key;
            if(block.max_until()>now)++out.blocked_domains;
        }
        for(const auto& [key,bucket]:buckets_){
            std::uint64_t used=0;
            for(const auto& e:bucket.events)
                if(e.ticket||now-e.at<std::get<5>(key))used+=e.weight;
            if(!used&&bucket.blocked_until<=now)continue;
            ++out.active_buckets;
            const auto left=bucket.blocked_until>now?0:bucket.maximum-used;
            if(!left)++out.exhausted;
            const auto name=std::get<0>(key)+"."+std::get<1>(key)+"."+std::get<4>(key)+
                "."+std::to_string(std::get<5>(key).count())+"ms";
            if(auto i=out.remaining.find(name);i!=out.remaining.end())i->second=std::min(i->second,left);
            else if(out.remaining.size()<64)out.remaining.emplace(name,left);
            else out.truncated=true;
        }
        return out;
    }
    void RateLimiter::prune(Clock::time_point now) {
        for (auto& [key,bucket]:buckets_) {
            const auto window=std::get<5>(key);
            std::erase_if(bucket.events,[&](const Event& event){
                if(event.ticket!=0||now-event.at<window)return false;
                bucket.used-=event.weight;--events_;return true;
            });
        }
        std::erase_if(blocks_,[now](auto& entry){
            auto& b=entry.second;
            if(b.soft_until<=now)b.soft_until=Clock::time_point::min();
            if(b.hard_until<=now)b.hard_until=Clock::time_point::min();
            return b.max_until()<=now;
        });
        // Пустые buckets сохраняют определения до смены доверенной политики.
        // Нельзя удалять активную квоту ради допуска нового ключа.
    }
    std::expected<RateDecision,LimitIssue> RateLimiter::acquire(const QuotaContext& c,
        std::span<const catalog::QuotaCharge> charges,Clock::time_point now) {
        return take(c,charges,now,false);
    }
    std::expected<RateDecision,LimitIssue> RateLimiter::reserve(const QuotaContext& c,
        std::span<const catalog::QuotaCharge> charges,Clock::time_point now) {
        return take(c,charges,now,true);
    }
    std::expected<RateDecision,LimitIssue> RateLimiter::reserve_live(const QuotaContext& c,
        std::span<const catalog::QuotaCharge> charges,std::shared_ptr<QuotaWake> wake) {
        return take(c,charges,std::nullopt,true,{},std::move(wake));
    }
    std::expected<RateDecision,LimitIssue> RateLimiter::reserve_connection_live(
        const QuotaContext& c,const catalog::QuotaPlan& plan) {
        if(!id(c.connection)||plan.acquire.empty()||plan.acquire.size()>64)return invalid();
        return take(c,plan.rates,std::nullopt,true,plan.acquire);
    }
    std::expected<RateDecision,LimitIssue> RateLimiter::take(const QuotaContext& c,
        std::span<const catalog::QuotaCharge> charges,std::optional<Clock::time_point> time,bool reserve_ticket,
        std::span<const catalog::CapacityClaim> capacity,std::shared_ptr<QuotaWake> wake) {
        if (!context_ok(c)||charges.empty()||charges.size()>64) return invalid();
        try {
            std::lock_guard lock(mutex_);
            const auto now=time.value_or(Clock::now());
            if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
            last_=now;prune(now);
            auto next=now;
            if(auto i=blocks_.find(Domain{c.exchange,c.environment,c.egress});i!=blocks_.end())
                next=std::max(next,i->second.max_until());
            struct Pending { std::uint64_t maximum,weight; };
            std::map<Key,Pending> requested;
            for(const auto& q:charges) {
                const auto s=subject(c,q.scope);
                if(!id(s)||!id(q.group)||q.maximum==0||q.maximum>1000000000ULL||q.weight==0||
                    q.weight>q.maximum||q.window<=0ms||q.window>24h)return invalid();
                // IP не размножается по credential, а UID не размножается по egress.
                Key key{c.exchange,c.environment,q.scope,std::string(s),q.group,q.window};
                if(!requested.emplace(std::move(key),Pending{q.maximum,q.weight}).second)return invalid();
            }
            std::size_t missing=0;
            bool pending=false;
            for(const auto& [key,r]:requested) {
                auto i=buckets_.find(key);
                if(i==buckets_.end()){++missing;continue;}
                const auto& b=i->second;
                if(b.maximum!=r.maximum)return std::unexpected(LimitIssue::incompatible_rule);
                next=std::max(next,b.blocked_until);
                if(b.used<=b.maximum-r.weight)continue;
                auto needed=b.used-(b.maximum-r.weight);
                // Completion order может отличаться от admission order.
                // Pending events не считаем истёкшими даже после deadline.
                std::vector<std::pair<Clock::time_point,std::uint64_t>> expirations;
                expirations.reserve(b.events.size());
                for(const auto& e:b.events){
                    if(e.ticket){pending=true;continue;}
                    expirations.emplace_back(e.at+std::get<5>(key),e.weight);
                }
                std::ranges::sort(expirations);
                auto available=Clock::time_point::max();
                for(const auto& [when,weight]:expirations){
                    if(weight>=needed){available=when;break;}
                    needed-=weight;
                }
                next=std::max(next,available);
            }
            if(next>now){
                if(pending&&wake){
                    std::erase_if(waiters_,[](const auto& w){return w.expired();});
                    if(std::ranges::none_of(waiters_,[&](const auto& w){return w.lock()==wake;})){
                        if(waiters_.size()>=max_events_)return std::unexpected(LimitIssue::exhausted_resources);
                        waiters_.push_back(wake);
                    }
                }
                return RateDecision{false,next,pending,0};
            }
            // Stage the lease before charging attempts. A denied slot must not
            // spend an IP attempt, and completing the handshake must not free it.
            decltype(connections_) staged;
            if(!capacity.empty()){
                ConnectionKey key{c.exchange,c.environment,c.egress,c.connection};
                if(connections_.contains(key))return invalid();
                if(connections_.size()>=max_buckets_)return exhausted();
                auto& claims=staged[key].claims;
                for(const auto& q:capacity){
                    if(q.scope!=catalog::Scope::ip||!id(q.group)||!q.count||q.count>q.maximum||
                        std::ranges::any_of(claims,[&](const auto& h){return h.group==q.group;}))return invalid();
                    auto remaining=q.maximum-q.count;
                    for(const auto& [owner,held]:connections_){
                        const auto& [exchange,environment,egress,connection]=owner;
                        if(exchange!=c.exchange||environment!=c.environment||egress!=c.egress)continue;
                        for(const auto& h:held.claims)if(h.group==q.group){
                            if(h.maximum!=q.maximum)return std::unexpected(LimitIssue::incompatible_rule);
                            if(h.count>remaining)return RateDecision{false,Clock::time_point::max(),true,0};
                            remaining-=h.count;
                        }
                    }
                    claims.push_back(q);
                }
            }
            if(reserve_ticket&&next_ticket_==UINT64_MAX)return exhausted();
            const auto ticket=reserve_ticket?next_ticket_:0;
            for(auto& [key,lease]:staged){(void)key;lease.ticket=ticket;}
            if(missing>max_buckets_-buckets_.size()||requested.size()>max_events_-events_)return exhausted();
            // Сначала все allocation-sensitive операции. Rollback append при
            // bad_alloc сохраняет атомарность, даже если одна deque выросла.
            std::vector<std::pair<Bucket*,std::uint64_t>> plan;
            plan.reserve(requested.size());
            for(const auto& [key,r]:requested){
                auto it=buckets_.find(key);
                if(it==buckets_.end())it=buckets_.emplace(key,Bucket{r.maximum,0,{}}).first;
                plan.emplace_back(&it->second,r.weight);
            }
            std::size_t appended=0;
            try {
                for(const auto& [b,w]:plan){b->events.push_back(Event{now,w,ticket});++appended;}
            } catch(...) {
                for(std::size_t i=0;i<appended;++i)plan[i].first->events.pop_back();
                throw;
            }
            connections_.merge(staged);
            for(const auto& [b,w]:plan)b->used+=w;
            events_+=plan.size();if(ticket)++next_ticket_;return RateDecision{true,now,false,ticket};
        } catch(const std::bad_alloc&){return exhausted();}
    }
    std::expected<void,LimitIssue> RateLimiter::complete(std::uint64_t ticket,Clock::time_point now) {return complete_at(ticket,now);}
    std::expected<void,LimitIssue> RateLimiter::complete_live(std::uint64_t ticket) {return complete_at(ticket,std::nullopt);}
    std::expected<void,LimitIssue> RateLimiter::complete_at(std::uint64_t ticket,std::optional<Clock::time_point> time) {
        if(!ticket)return invalid();
        std::lock_guard lock(mutex_);
        const auto now=time.value_or(Clock::now());
        if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
        last_=now;prune(now);
        bool found=false;
        for(auto& [key,bucket]:buckets_){
            (void)key;
            for(auto& event:bucket.events)if(event.ticket==ticket){event.ticket=0;event.at=now;found=true;}
        }
        for(auto& [key,lease]:connections_){
            (void)key;
            if(lease.ticket==ticket){lease.ticket=0;found=true;}
        }
        if(!found)return invalid();
        for(const auto& w:waiters_)if(auto wake=w.lock())wake->signal(true);
        waiters_.clear();
        return {};
    }
    std::expected<void,LimitIssue> RateLimiter::block_uid_live(std::uint64_t ticket,Clock::time_point until) {
        return block_ticket_live(ticket,until,catalog::Scope::uid);
    }
    std::expected<void,LimitIssue> RateLimiter::block_ticket_live(std::uint64_t ticket,Clock::time_point until,
                                                                 catalog::Scope scope) {
        if(!ticket)return invalid();
        std::lock_guard lock(mutex_);
        const auto now=Clock::now();
        if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
        last_=now;prune(now);
        bool found=false;
        for(auto& [key,bucket]:buckets_){
            if(std::get<2>(key)!=scope)continue;
            if(!std::ranges::any_of(bucket.events,[ticket](const Event& e){return e.ticket==ticket;}))continue;
            bucket.blocked_until=std::max(bucket.blocked_until,until);
            found=true;
        }
        if(!found)return invalid();
        return {};
    }
    std::expected<void,LimitIssue> RateLimiter::block(const QuotaContext& c,Clock::time_point until,Clock::time_point now) {return block_at(c,until,now,false);}
    std::expected<void,LimitIssue> RateLimiter::block_live(const QuotaContext& c,Clock::time_point until) {return block_at(c,until,std::nullopt,false);}
    std::expected<void,LimitIssue> RateLimiter::ban(const QuotaContext& c,Clock::time_point until,Clock::time_point now) {return block_at(c,until,now,true);}
    std::expected<void,LimitIssue> RateLimiter::ban_live(const QuotaContext& c,Clock::time_point until) {return block_at(c,until,std::nullopt,true);}
    std::expected<std::optional<Clock::time_point>,LimitIssue> RateLimiter::banned_until(const QuotaContext& c,Clock::time_point now) {return banned_at(c,now);}
    std::expected<std::optional<Clock::time_point>,LimitIssue> RateLimiter::banned_until_live(const QuotaContext& c) {return banned_at(c,std::nullopt);}
    std::expected<void,LimitIssue> RateLimiter::register_ban_wake(std::shared_ptr<QuotaWake> wake) {
        if(!wake)return invalid();
        try {
            std::lock_guard lock(mutex_);
            std::erase_if(ban_waiters_,[](const auto& w){return w.expired();});
            if(std::ranges::none_of(ban_waiters_,[&](const auto& w){return w.lock()==wake;})){
                if(ban_waiters_.size()>=max_buckets_)return exhausted();
                ban_waiters_.push_back(std::move(wake));
            }
            return {};
        }catch(const std::bad_alloc&){return exhausted();}
    }
    std::expected<void,LimitIssue> RateLimiter::block_at(const QuotaContext& c,Clock::time_point until,std::optional<Clock::time_point> time,bool hard) {
        if(!context_ok(c))return invalid();
        try {
            std::vector<std::shared_ptr<QuotaWake>> notify;
            {
                std::lock_guard lock(mutex_);
                const auto now=time.value_or(Clock::now());
                if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
                last_=now;prune(now);
                if(until<=now)return {};
                if(hard){
                    std::erase_if(ban_waiters_,[](const auto& w){return w.expired();});
                    notify.reserve(ban_waiters_.size());
                }
                Domain d{c.exchange,c.environment,c.egress};
                bool changed=false;
                if(auto i=blocks_.find(d);i!=blocks_.end()){
                    if(hard){
                        changed=until>i->second.hard_until;
                        i->second.hard_until=std::max(i->second.hard_until,until);
                    }else{
                        i->second.soft_until=std::max(i->second.soft_until,until);
                    }
                }else{
                    if(blocks_.size()>=max_buckets_)return exhausted();
                    Block b;
                    if(hard){b.hard_until=until;changed=true;}
                    else b.soft_until=until;
                    blocks_.emplace(std::move(d),b);
                }
                if(changed){
                    for(const auto& w:ban_waiters_)if(auto p=w.lock())notify.push_back(std::move(p));
                }
            }
            for(const auto& w:notify)w->signal(false);
            return {};
        }catch(const std::bad_alloc&){return exhausted();}
    }
    std::expected<std::optional<Clock::time_point>,LimitIssue> RateLimiter::banned_at(const QuotaContext& c,std::optional<Clock::time_point> time) {
        if(!context_ok(c))return invalid();
        std::lock_guard lock(mutex_);
        const auto now=time.value_or(Clock::now());
        if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
        last_=now;prune(now);
        const auto i=blocks_.find(Domain{c.exchange,c.environment,c.egress});
        if(i==blocks_.end()||i->second.hard_until<=now)return std::optional<Clock::time_point>{};
        return std::optional<Clock::time_point>{i->second.hard_until};
    }
    std::expected<void,LimitIssue> RateLimiter::retire_connection(const QuotaContext& c) {
        if(!context_ok(c)||!id(c.connection))return invalid();
        std::lock_guard lock(mutex_);
        const auto match=[&](const Key& k){return std::get<0>(k)==c.exchange&&std::get<1>(k)==c.environment&&
            std::get<2>(k)==catalog::Scope::connection&&std::get<3>(k)==c.connection;};
        for(const auto& [key,bucket]:buckets_)if(match(key))
            for(const auto& event:bucket.events)if(event.ticket)return invalid();
        for(const auto& [owner,lease]:connections_){
            const auto& [exchange,environment,egress,connection]=owner;
            if(exchange==c.exchange&&environment==c.environment&&egress==c.egress&&
               connection==c.connection&&lease.ticket)return invalid();
        }
        std::erase_if(buckets_,[&](const auto& entry){if(!match(entry.first))return false;events_-=entry.second.events.size();return true;});
        std::erase_if(connections_,[&](const auto& entry){
            const auto& [exchange,environment,egress,connection]=entry.first;
            return exchange==c.exchange&&environment==c.environment&&egress==c.egress&&connection==c.connection;
        });
        return {};
    }
}
