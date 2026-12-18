#pragma once

#include "catalog/schema.hpp"
#include "catalog/protocol_contract.hpp"
#include "core/contracts.hpp"
#include <atomic>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace quaxis::gateway::catalog
{
    // Политика доверия передаётся владельцем приложения, не клиентом и не
    // самим каталогом. Совпадение origin НЕ заменяет DNS/IP/TLS policy.
    // Привязка профиля к origin, окружению и пространству REST paths.
    // Каталог не может расширять эту политику: для нового профиля нужен
    // явно проверенный контракт в адаптере (включая demo и VIP).
    struct TrustedRestProfile {
        std::string origin;
        std::string path_prefix;
        Environment environment;
        // Только явно доверенные прикладные заголовки (не auth/transport).
        std::set<std::string,std::less<>> parameter_headers{};
        std::vector<std::pair<std::string,std::string>> fixed_headers{};
    };
    enum class Coverage { documented, ready, live_verified, access_required, no_documented_api, deprecated };
    // Явная проверка адаптером. Статус из JSON не является разрешением.
    // Хэши фиксируют семантику дескриптора, профиля и используемых схем.
    struct ReviewedOperation {
        Coverage status;
        std::string descriptor_sha256, profile_sha256;
        std::map<std::string,std::string,std::less<>> schema_sha256;
    };
    struct Operation;
    using RequestCheck = bool (*)(const Operation&,const boost::json::object&) noexcept;
    struct Trust {
        std::string exchange;
        std::map<std::string, TrustedRestProfile, std::less<>> rest_profiles;
        std::set<std::string, std::less<>> signed_auth;
        std::set<std::string, std::less<>> documentation_prefixes;
        ProtocolTrust protocol_trust{};
        // Только доверенный код адаптера, может лишь отклонить запрос после schema validation.
        RequestCheck request_check=nullptr;
        std::map<std::string,ReviewedOperation,std::less<>> reviewed{};
        std::string reviewed_errors_sha256{};
        // Explicit provider-reviewed GET with possible side effects, e.g.
        // generation of deposit addresses. Never inferred from catalog JSON.
        std::set<std::string,std::less<>> reviewed_get_mutations{};
    };
    enum class Method { get, post, put, patch, delete_, head, options };
    enum class Location { query, body, path, header };
    enum class Serialization { scalar, repeated, comma_separated, json_array, scalar_or_json_array, json_value };
    enum class BodyFormat { none, json, form, json_array };
    // Условный вес только уменьшается относительно консервативного
    // максимума. Неиспользуемое правило не может дать нулевую стоимость.
    struct PresenceWeight {
        std::string parameter;
        std::uint64_t weight;
        bool operator==(const PresenceWeight&) const = default;
    };
    struct CountWeight {
        std::string parameter;
        std::uint64_t per_item;
        bool operator==(const CountWeight&) const = default;
    };
    enum class PaginationMode { none, cursor, page, time_range, last_item_cursor, min_item_cursor, uniform_item_cursor };
    enum class CursorValueType { string, uint64, string_or_uint64 };
    struct CursorPagination {
        std::string request_parameter;
        std::vector<std::string> response_path;
        // Пустой строковый cursor означает последнюю страницу.
        std::optional<std::pair<std::string,std::string>> disabled_when{};
        bool last_array_item=false;
        bool min_array_item=false;
        // Optional explicit boolean continuation flag in the validated response.
        std::vector<std::string> has_more_path{};
        // Новый режим требует одинаковый token во всех элементах.
        bool uniform_array_item=false;
        // Числовые токены допускаются только как точные uint64, без double.
        CursorValueType value_type=CursorValueType::string;
        // Только для явно проверенного варианта ответа с cursor: null.
        bool null_is_terminal=false;
    };
    struct RateLimit {
        std::string group;
        Scope scope;
        std::uint64_t maximum, weight;
        std::chrono::milliseconds window;
        std::optional<PresenceWeight> when_present{};
        std::optional<CountWeight> by_count{};
    };
    struct Parameter {
        std::string name;
        Location location;
        Serialization serialization = Serialization::scalar;
    };
    struct Profile {
        std::string id, origin, source, verified_at;
        Environment environment;
        std::vector<RateLimit> rate_limits;
        std::vector<std::pair<std::string,std::string>> fixed_headers{};
    };
    struct Operation {
        OperationIdentity identity;
        Method method;
        std::string path, auth, source, verified_at, request_schema;
        std::vector<std::string> permissions;
        std::vector<Parameter> parameters;
        std::map<std::string,std::string,std::less<>> response_variants;
        std::vector<RateLimit> rate_limits;
        bool safe_read_retry;
        std::optional<std::chrono::milliseconds> cache_ttl;
        std::optional<std::chrono::milliseconds> timeout;
        Coverage coverage;
        BodyFormat body_format = BodyFormat::none;
        std::optional<CursorPagination> cursor{};
        PaginationMode pagination_mode=PaginationMode::none;
    };
    struct CoverageRecord {
        Coverage status;
        std::string source, verified_at, reason;
    };
    struct ErrorRule {
        Status status;
        // Только кандидат для безопасных чтений. Никакой автоматической
        // классификации доставки и никакого разрешения повтора записи.
        bool retryable_read;
        std::string source, verified_at;
    };
    enum class Issue { invalid_document, file_error, unsupported_contract, incompatible_revision,
        concurrent_reload, memory_limit };
    struct LoadError {
        Issue issue;
        std::string file; // Только проверенный относительный путь.
        std::error_code cause{};
    };
    [[nodiscard]] std::string_view issue_name(Issue) noexcept;

    class Revision final {
    public:
        using Ptr = std::shared_ptr<const Revision>;
        using Outcome = std::expected<Ptr,LoadError>;
        [[nodiscard]] static Outcome load(const std::filesystem::path&, const Trust&);
        [[nodiscard]] const std::string& id() const noexcept { return id_; }
        [[nodiscard]] const std::string& exchange() const noexcept { return exchange_; }
        [[nodiscard]] std::size_t operation_count() const noexcept { return operations_.size(); }
        [[nodiscard]] std::size_t coverage_count(Coverage status) const noexcept;
        [[nodiscard]] const ProtocolCatalog& protocols() const noexcept { return protocols_; }
        // Возвращаем borrowed pointer; владелец обязан держать Ptr весь
        // срок использования. Никаких ссылок на сменяемый mutable каталог.
        [[nodiscard]] const Operation* find(std::string_view id) const;
        [[nodiscard]] const Profile* profile(std::string_view id) const;
        [[nodiscard]] const CoverageRecord* coverage_record(std::string_view id) const;
        [[nodiscard]] const ErrorRule* error(std::string_view profile, std::string_view code) const;
        [[nodiscard]] Verdict validate_request(std::string_view id, const boost::json::value&) const;
        [[nodiscard]] Verdict validate_response(std::string_view id, std::string_view variant,
            const boost::json::value&) const;
        [[nodiscard]] bool compatible_with(const Revision& previous) const;
    private:
        Revision(std::string id, std::string exchange, Schemas schemas)
            : id_(std::move(id)), exchange_(std::move(exchange)), schemas_(std::move(schemas)) {}
        std::string id_, exchange_;
        Schemas schemas_;
        RequestCheck request_check_=nullptr;
        ProtocolCatalog protocols_;
        std::map<std::string,Profile,std::less<>> profiles_;
        std::map<std::string,Operation,std::less<>> operations_;
        std::map<std::string,CoverageRecord,std::less<>> coverage_;
        std::map<std::string,std::map<std::string,ErrorRule,std::less<>>,std::less<>> errors_;
    };

    class Store final {
    public:
        // Пустой Store означает отсутствие принятой ревизии, а не готовность.
        [[nodiscard]] Revision::Ptr snapshot() const noexcept;
        // Сначала полный load; затем единственный CAS. При любой ошибке
        // старая ревизия остаётся доступной. Конкурентный reload не теряется.
        [[nodiscard]] Revision::Outcome reload(const std::filesystem::path&, const Trust&);
    private:
        std::atomic<Revision::Ptr> current_{};
    };
}
