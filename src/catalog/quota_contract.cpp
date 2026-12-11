#include "catalog/quota_contract.hpp"
#include <algorithm>
#include <new>
#include <set>
#include <string_view>

namespace quaxis::gateway::catalog
{
    namespace {
        using namespace std::chrono_literals;
        bool group_ok(std::string_view s) {
            return !s.empty() && s.size()<=128 && std::ranges::all_of(s,[](char c){
                return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c=='_';
            });
        }
        bool scope_ok(Scope scope) {
            switch(scope) {
            case Scope::ip: case Scope::uid: case Scope::account:
            case Scope::api_key: case Scope::connection: case Scope::master_account: return true;
            }
            return false;
        }
        bool action_ok(QuotaAction action) {
            switch(action) {
            case QuotaAction::connect: case QuotaAction::subscribe: case QuotaAction::unsubscribe:
            case QuotaAction::ping: case QuotaAction::pong: case QuotaAction::login:
            case QuotaAction::rpc: return true;
            }
            return false;
        }
        bool value_ok(std::string_view group,Scope scope,std::uint64_t maximum,std::uint64_t weight) {
            return group_ok(group)&&scope_ok(scope)&&maximum>0&&maximum<=1000000000ULL&&weight>0&&weight<=maximum;
        }
        auto invalid() {return std::unexpected(QuotaIssue::invalid_rule);}
        auto conflict() {return std::unexpected(QuotaIssue::conflicting_group);}
    }
    std::expected<void,QuotaIssue> QuotaDefinitions::add(const QuotaCharge& q) {
        if (!value_ok(q.group,q.scope,q.maximum,q.weight)||q.window<=0ms||q.window>24h) return invalid();
        try {
            const Key key{q.group,q.scope};
            const auto [kind,new_kind]=kinds_.emplace(key,true);
            if (!new_kind && !kind->second) return conflict();
            const auto [it,inserted]=rates_.emplace(std::tuple{q.group,q.scope,q.window},q.maximum);
            if (!inserted&&it->second!=q.maximum) return conflict();
            return {};
        } catch (const std::bad_alloc&) {return std::unexpected(QuotaIssue::memory_limit);}
    }
    std::expected<void,QuotaIssue> QuotaDefinitions::add(const CapacityClaim& q) {
        if (!value_ok(q.group,q.scope,q.maximum,q.count)) return invalid();
        try {
            const Key key{q.group,q.scope};
            const auto [kind,new_kind]=kinds_.emplace(key,false);
            if (!new_kind && kind->second) return conflict();
            const auto [it,inserted]=capacities_.emplace(key,q.maximum);
            if (!inserted&&it->second!=q.maximum) return conflict();
            return {};
        } catch (const std::bad_alloc&) {return std::unexpected(QuotaIssue::memory_limit);}
    }
    std::expected<void,QuotaIssue> QuotaDefinitions::add(std::span<const ProtocolQuotaRule> rules) {
        // Объект строится только при load, не используется как runtime limiter.
        // В случае отказа весь кандидат уничтожается, не публикуется частично.
        try {
            if (rules.size()>7) return invalid();
            std::set<QuotaAction> actions;
            for (const auto& rule:rules) {
                if (!action_ok(rule.action)||!actions.insert(rule.action).second||
                    rule.source.size()>2048||!rule.source.starts_with("https://")||
                    rule.plan.rates.empty()||rule.plan.rates.size()>32||rule.plan.acquire.size()>16||
                    (!rule.plan.acquire.empty()&&rule.action!=QuotaAction::connect&&rule.action!=QuotaAction::subscribe)) return invalid();
                std::set<std::tuple<std::string,Scope,std::chrono::milliseconds>> rates;
                std::set<Key> capacities;
                for (const auto& q:rule.plan.rates) {
                    if (!rates.emplace(q.group,q.scope,q.window).second) return invalid();
                    if (auto v=add(q);!v) return v;
                }
                for (const auto& q:rule.plan.acquire) {
                    if (!capacities.emplace(q.group,q.scope).second) return invalid();
                    if (auto v=add(q);!v) return v;
                }
            }
            return {};
        } catch (const std::bad_alloc&) {return std::unexpected(QuotaIssue::memory_limit);}
    }
    std::expected<QuotaPlan,QuotaIssue> quota_plan(std::span<const ProtocolQuotaRule> rules,QuotaAction action) {
        try {
            // Сюда попадают исключительно проверенные immutable profiles.
            const auto it=std::ranges::find(rules,action,&ProtocolQuotaRule::action);
            if (it==rules.end()) return std::unexpected(QuotaIssue::unsupported_action);
            return it->plan;
        } catch (const std::bad_alloc&) {return std::unexpected(QuotaIssue::memory_limit);}
    }
}
