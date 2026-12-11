#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <map>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace quaxis::gateway::catalog
{
    // Одинаковый тип расхода для REST и всех остальных транспортов.
    // group задаёт разделяемый бюджет, а не имя TCP соединения. Реальный
    // ключ limiter дополнительно включает exchange/environment и значение
    // scope из доверенного контекста (IP/UID/account/key/connection).
    enum class Scope { ip, uid, account, api_key, connection, master_account };
    struct QuotaCharge {
        std::string group;
        Scope scope;
        std::uint64_t maximum, weight;
        std::chrono::milliseconds window;
        [[nodiscard]] bool local_policy() const noexcept { return group.starts_with("local."); }
        bool operator==(const QuotaCharge&) const = default;
    };
    // Одновременные соединения/подписки — lease, а не число событий за окно.
    // Резерв приобретается до отправки, возвращается после доказанного
    // освобождения (disconnect/ACK отписки), не при отправке unsubscribe.
    struct CapacityClaim {
        std::string group;
        Scope scope;
        std::uint64_t maximum, count;
        [[nodiscard]] bool local_policy() const noexcept { return group.starts_with("local."); }
        bool operator==(const CapacityClaim&) const = default;
    };
    enum class QuotaAction { connect, subscribe, unsubscribe, ping, pong, login, rpc };
    struct QuotaPlan {
        std::vector<QuotaCharge> rates;
        std::vector<CapacityClaim> acquire;
        bool operator==(const QuotaPlan&) const = default;
    };
    struct ProtocolQuotaRule {
        QuotaAction action;
        QuotaPlan plan;
        // Ссылка подтверждает scope/числа либо объясняет контекст local.*.
        // Локальные потолки никогда не объявляются официальной квотой.
        std::string source;
        bool operator==(const ProtocolQuotaRule&) const = default;
    };
    enum class QuotaIssue { invalid_rule, conflicting_group, unsupported_action, memory_limit };
    // Один registry на целую ревизию биржи. Одинаковый group/scope/window
    // REST и WS обязан иметь одинаковый предел. Разные окна не сливаются.
    // Конфликт rate/capacity в одном пространстве имён тоже запрещён.
    class QuotaDefinitions final {
    public:
        [[nodiscard]] std::expected<void,QuotaIssue> add(const QuotaCharge&);
        [[nodiscard]] std::expected<void,QuotaIssue> add(const CapacityClaim&);
        [[nodiscard]] std::expected<void,QuotaIssue> add(std::span<const ProtocolQuotaRule>);
    private:
        using Key = std::pair<std::string,Scope>;
        std::map<std::tuple<std::string,Scope,std::chrono::milliseconds>,std::uint64_t> rates_;
        std::map<Key,std::uint64_t> capacities_;
        std::map<Key,bool> kinds_; // true: rate, false: capacity
    };
    // Неиспользуемое/непроверенное действие не получает пустую квоту.
    // Результат является планом расходов, но не резервом и не ACL.
    [[nodiscard]] std::expected<QuotaPlan,QuotaIssue> quota_plan(
        std::span<const ProtocolQuotaRule>, QuotaAction);
}
