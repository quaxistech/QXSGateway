#pragma once

#include "catalog/quota_contract.hpp"
#include <deque>
#include <mutex>
#include <optional>
#include <string_view>

namespace quaxis::gateway::execution {
    using Clock = std::chrono::steady_clock;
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
    // Консервативное sliding window; не token bucket: burst после границы
    // окна не должен позволить двойной расход. Все группы атомарны.
    // Резерв не возвращается при cancel/failure: отправка могла состояться.
    class RateLimiter final {
    public:
        explicit RateLimiter(std::size_t max_buckets=4096, std::size_t max_events=262144);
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
            const QuotaContext&,std::span<const catalog::QuotaCharge>);
        [[nodiscard]] std::expected<void,LimitIssue> complete_live(std::uint64_t ticket);
        [[nodiscard]] std::expected<void,LimitIssue> block_live(const QuotaContext&,Clock::time_point until);
        // Только после физического завершения соединения и всех tickets.
        // Не трогаем IP/UID/account/key квоты при reconnect.
        [[nodiscard]] std::expected<void,LimitIssue> retire_connection(const QuotaContext&);
        // Внешний 429/ban: защитный cooldown на весь exchange/environment/egress.
        [[nodiscard]] std::expected<void,LimitIssue> block(const QuotaContext&, Clock::time_point until,
            Clock::time_point now);
    private:
        using Domain = std::tuple<std::string,std::string,std::string>;
        using Key = std::tuple<std::string,std::string,catalog::Scope,std::string,std::string,std::chrono::milliseconds>;
        struct Event { Clock::time_point at; std::uint64_t weight,ticket; };
        struct Bucket { std::uint64_t maximum, used=0; std::deque<Event> events; };
        void prune(Clock::time_point);
        std::expected<RateDecision,LimitIssue> take(const QuotaContext&,
            std::span<const catalog::QuotaCharge>,std::optional<Clock::time_point>,bool reserve);
        std::expected<void,LimitIssue> complete_at(std::uint64_t,std::optional<Clock::time_point>);
        std::expected<void,LimitIssue> block_at(const QuotaContext&,Clock::time_point,std::optional<Clock::time_point>);
        std::mutex mutex_;
        const std::size_t max_buckets_,max_events_;
        std::size_t events_=0;
        std::uint64_t next_ticket_=1;
        std::optional<Clock::time_point> last_;
        std::map<Key,Bucket> buckets_;
        std::map<Domain,Clock::time_point> blocks_;
    };
}
