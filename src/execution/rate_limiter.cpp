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
    void RateLimiter::prune(Clock::time_point now) {
        for (auto& [key,bucket]:buckets_) {
            const auto window=std::get<5>(key);
            std::erase_if(bucket.events,[&](const Event& event){
                if(event.ticket!=0||now-event.at<window)return false;
                bucket.used-=event.weight;--events_;return true;
            });
        }
        std::erase_if(blocks_,[now](const auto& entry){return entry.second<=now;});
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
        std::span<const catalog::QuotaCharge> charges) {return take(c,charges,std::nullopt,true);}
    std::expected<RateDecision,LimitIssue> RateLimiter::take(const QuotaContext& c,
        std::span<const catalog::QuotaCharge> charges,std::optional<Clock::time_point> time,bool reserve_ticket) {
        if (!context_ok(c)||charges.empty()||charges.size()>64) return invalid();
        try {
            std::lock_guard lock(mutex_);
            const auto now=time.value_or(Clock::now());
            if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
            last_=now;prune(now);
            auto next=now;
            if(auto i=blocks_.find(Domain{c.exchange,c.environment,c.egress});i!=blocks_.end())next=i->second;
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
            if(next>now)return RateDecision{false,next,pending,0};
            if(reserve_ticket&&next_ticket_==UINT64_MAX)return exhausted();
            const auto ticket=reserve_ticket?next_ticket_:0;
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
        if(!found)return invalid();
        return {};
    }
    std::expected<void,LimitIssue> RateLimiter::block(const QuotaContext& c,Clock::time_point until,Clock::time_point now) {return block_at(c,until,now);}
    std::expected<void,LimitIssue> RateLimiter::block_live(const QuotaContext& c,Clock::time_point until) {return block_at(c,until,std::nullopt);}
    std::expected<void,LimitIssue> RateLimiter::block_at(const QuotaContext& c,Clock::time_point until,std::optional<Clock::time_point> time) {
        if(!context_ok(c))return invalid();
        try {
            std::lock_guard lock(mutex_);
            const auto now=time.value_or(Clock::now());
            if(last_&&now<*last_)return std::unexpected(LimitIssue::clock_regression);
            last_=now;prune(now);
            if(until<=now)return {};
            Domain d{c.exchange,c.environment,c.egress};
            if(auto i=blocks_.find(d);i!=blocks_.end()){i->second=std::max(i->second,until);return {};}
            if(blocks_.size()>=max_buckets_)return exhausted();
            blocks_.emplace(std::move(d),until);return {};
        }catch(const std::bad_alloc&){return exhausted();}
    }
    std::expected<void,LimitIssue> RateLimiter::retire_connection(const QuotaContext& c) {
        if(!context_ok(c)||!id(c.connection))return invalid();
        std::lock_guard lock(mutex_);
        const auto match=[&](const Key& k){return std::get<0>(k)==c.exchange&&std::get<1>(k)==c.environment&&
            std::get<2>(k)==catalog::Scope::connection&&std::get<3>(k)==c.connection;};
        for(const auto& [key,bucket]:buckets_)if(match(key))
            for(const auto& event:bucket.events)if(event.ticket)return invalid();
        std::erase_if(buckets_,[&](const auto& entry){if(!match(entry.first))return false;events_-=entry.second.events.size();return true;});
        return {};
    }
}
