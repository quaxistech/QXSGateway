#pragma once

#include "catalog/quota_contract.hpp"
#include <deque>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

namespace quaxis::gateway::execution {
    using Clock = std::chrono::steady_clock;
    // Independent gate: completion may run inline or on another dispatcher.
    // No queue locks or caller callbacks under the limiter mutex.
    class QuotaWake final {
        std::mutex mutex_;
        std::condition_variable cv_;
        bool pending_=false,changed_=false;
    public:
        void signal(bool quota=false) noexcept {
            std::lock_guard lock(mutex_);
            pending_=true;changed_|=quota;cv_.notify_one();
        }
        bool wait(Clock::time_point end){
            std::unique_lock lock(mutex_);
            cv_.wait_until(lock,end,[this]{return pending_;});
            pending_=false;
            const bool changed=changed_;changed_=false;return changed;
        }
    };
    // Только доверенный resolver аккаунтов/сессий создаёт этот контекст.
    // Публичный dispatcher заполняет только egress. Ключ — стабильный ID,
    // не секрет и не generation. account и uid не равны credential_id.
    struct QuotaContext {
        std::string exchange, environment, egress;
        std::string uid, account, credential, connection, master_account{};
    };
    enum class LimitIssue { invalid_context, incompatible_rule, exhausted_resources, clock_regression };
    struct RateDecision {
        bool admitted;
        Clock::time_point next;
        bool pending=false; // active reservation может освободиться раньше
        std::uint64_t ticket=0;
    };
    struct QuotaSnapshot {
        std::size_t connection_leases=0,active_buckets=0,exhausted=0,blocked_domains=0;
        // Most restrictive observed bucket per group; never expose its subject.
        std::map<std::string,std::uint64_t,std::less<>> remaining;
        bool truncated=false;
    };
    // Консервативное sliding window; не token bucket: burst после границы
    // окна не должен позволить двойной расход. Все группы атомарны.
    // Резерв не возвращается при cancel/failure: отправка могла состояться.
    class RateLimiter final {
    public:
        explicit RateLimiter(std::size_t max_buckets=4096, std::size_t max_events=262144);
        [[nodiscard]] QuotaSnapshot statistics();
        [[nodiscard]] std::expected<RateDecision,LimitIssue> acquire(
            const QuotaContext&, std::span<const catalog::QuotaCharge>, Clock::time_point now);
        // HTTP/WS transport: событие не истекает до completion. После него
        // полное window отсчитывается от завершения, не начала DNS.
        [[nodiscard]] std::expected<RateDecision,LimitIssue> reserve(
            const QuotaContext&, std::span<const catalog::QuotaCharge>, Clock::time_point now);
        [[nodiscard]] std::expected<void,LimitIssue> complete(std::uint64_t ticket,Clock::time_point now);
        // В production несколько scheduler потоков делят один limiter.
        // Снимаем clock внутри mutex, не до ожидания блокировки.
        [[nodiscard]] std::expected<RateDecision,LimitIssue> reserve_live(
            const QuotaContext&,std::span<const catalog::QuotaCharge>,std::shared_ptr<QuotaWake> wake={});
        [[nodiscard]] std::expected<RateDecision,LimitIssue> reserve_connection_live(
            const QuotaContext&,const catalog::QuotaPlan&);
        [[nodiscard]] std::expected<void,LimitIssue> complete_live(std::uint64_t ticket);
        [[nodiscard]] std::expected<void,LimitIssue> block_live(const QuotaContext&,Clock::time_point until);
        // Only UID buckets already charged for this request, across keys and egresses.
        [[nodiscard]] std::expected<void,LimitIssue> block_uid_live(
            std::uint64_t ticket,Clock::time_point until);
        [[nodiscard]] std::expected<void,LimitIssue> block_ticket_live(
            std::uint64_t ticket,Clock::time_point until,catalog::Scope scope);
        // Только после физического завершения соединения и всех tickets.
        // Не трогаем IP/UID/account/key квоты при reconnect.
        [[nodiscard]] std::expected<void,LimitIssue> retire_connection(const QuotaContext&);
        // Внешний 429/ban: защитный cooldown на весь exchange/environment/egress.
        // ban/ban_live дополнительно помечает жёсткий IP-ban (HTTP 403/418),
        // при котором WsEngine закрывает активные сессии того же домена.
        [[nodiscard]] std::expected<void,LimitIssue> block(const QuotaContext&, Clock::time_point until,
            Clock::time_point now);
        [[nodiscard]] std::expected<void,LimitIssue> ban(const QuotaContext&, Clock::time_point until,
            Clock::time_point now);
        [[nodiscard]] std::expected<void,LimitIssue> ban_live(const QuotaContext&, Clock::time_point until);
        [[nodiscard]] std::expected<std::optional<Clock::time_point>,LimitIssue> banned_until(
            const QuotaContext&, Clock::time_point now);
        [[nodiscard]] std::expected<std::optional<Clock::time_point>,LimitIssue> banned_until_live(
            const QuotaContext&);
        // Wakes an HTTP dispatcher when a hard IP-ban is recorded so pooled
        // connections for the banned exchange are closed promptly.
        [[nodiscard]] std::expected<void,LimitIssue> register_ban_wake(std::shared_ptr<QuotaWake> wake);
    private:
        using Domain = std::tuple<std::string,std::string,std::string>;
        struct Block {
            Clock::time_point soft_until=Clock::time_point::min();
            Clock::time_point hard_until=Clock::time_point::min();
            Clock::time_point max_until()const noexcept{return std::max(soft_until,hard_until);}
        };
        using Key = std::tuple<std::string,std::string,catalog::Scope,std::string,std::string,std::chrono::milliseconds>;
        struct Event { Clock::time_point at; std::uint64_t weight,ticket; };
        struct Bucket {
            std::uint64_t maximum, used=0;
            std::deque<Event> events;
            Clock::time_point blocked_until=Clock::time_point::min();
        };
        void prune(Clock::time_point);
        std::expected<RateDecision,LimitIssue> take(const QuotaContext&,
            std::span<const catalog::QuotaCharge>,std::optional<Clock::time_point>,bool reserve,
            std::span<const catalog::CapacityClaim> capacity={},std::shared_ptr<QuotaWake> wake={});
        std::vector<std::weak_ptr<QuotaWake>> waiters_;
        std::vector<std::weak_ptr<QuotaWake>> ban_waiters_;
        std::expected<void,LimitIssue> complete_at(std::uint64_t,std::optional<Clock::time_point>);
        std::expected<void,LimitIssue> block_at(const QuotaContext&,Clock::time_point,std::optional<Clock::time_point>,bool hard);
        std::expected<std::optional<Clock::time_point>,LimitIssue> banned_at(const QuotaContext&,std::optional<Clock::time_point>);
        std::mutex mutex_;
        const std::size_t max_buckets_,max_events_;
        std::size_t events_=0;
        std::uint64_t next_ticket_=1;
        std::optional<Clock::time_point> last_;
        std::map<Key,Bucket> buckets_;
        std::map<Domain,Block> blocks_;
        using ConnectionKey=std::tuple<std::string,std::string,std::string,std::string>;
        struct ConnectionLease {
            std::vector<catalog::CapacityClaim> claims;
            std::uint64_t ticket=0;
        };
        std::map<ConnectionKey,ConnectionLease> connections_;
    };
}
