#pragma once

#include <qxs/operation.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <utility>
#include <vector>

namespace quaxis::gateway
{
    // Контракт Gateway, а не коды Bitget. Исходный error_code хранится
    // отдельно и не сериализуется автоматически клиенту.
    enum class Status {
        ok, invalid_request, unsupported_operation, access_denied,
        auth_required, auth_failed, rate_limited, overloaded, dns_error,
        tls_error, network_error, timeout, upstream_error, exchange_rejected,
        schema_mismatch, protocol_error, resync_required, unavailable,
        unknown_outcome, command_conflict, config_error, internal_error
    };
    enum class DeliveryState { not_sent, possibly_sent, response_received };
    enum class CommandState { pending, confirmed, rejected, unknown_outcome, not_sent };
    enum class StreamState { connecting, subscribing, syncing, live, reconnecting,
        stale, resync_required, rate_limited, unavailable, reconfiguring };
    enum class Effect { unspecified, read, write, transfer, withdraw, credential, admin };
    enum class OperationKind { unspecified, rest, websocket_subscription, websocket_rpc, mcp };
    enum class Access { unspecified, public_data, private_account };
    enum class Environment { unspecified, live, demo };

    [[nodiscard]] std::string_view wire_name(Status) noexcept;
    [[nodiscard]] std::string_view wire_name(DeliveryState) noexcept;
    [[nodiscard]] std::string_view wire_name(CommandState) noexcept;
    [[nodiscard]] std::string_view wire_name(StreamState) noexcept;

    struct Failure {
        Status status;
        std::error_code cause{}; // Только локальная диагностика.
        bool retryable = false;
        DeliveryState delivery = DeliveryState::not_sent;
    };

    // Principal устанавливает доверенный входящий транспорт после проверки
    // SO_PEERCRED или сертификата. Не конструировать из поля client_id.
    struct LocalPrincipal { std::uint32_t uid = 0; };
    struct RemotePrincipal { std::string id; };
    using Principal = std::variant<std::monostate, LocalPrincipal, RemotePrincipal>;

    // Общие поля вызова. params находятся в отдельном владеющем документе
    // RequestDocument; типы ядра не зависят от JSON (важно для TSan).
    struct CallFields {
        std::string request_id;
        std::string operation;
        std::optional<std::string> account_ref;
        std::optional<std::string> command_id;
        std::optional<std::chrono::milliseconds> timeout;
        std::optional<std::chrono::milliseconds> max_age;
    };

    // Минимальная проекция проверенной операции из будущего каталога.
    // Не является descriptor, не содержит URL, подписи или параметров API.
    struct OperationIdentity {
        std::string id;
        std::string exchange;
        std::string profile;
        std::string catalog_revision;
        Environment environment = Environment::unspecified;
        OperationKind kind = OperationKind::unspecified;
        Access access = Access::unspecified;
        Effect effect = Effect::unspecified;
        bool cacheable = false;
    };

    struct OperationContext {
        Principal principal;
        OperationIdentity operation;
        CallFields call;
        qxs::ops::Control control;
    };

    struct Limits {
        std::chrono::milliseconds connect_timeout{5000};
        std::chrono::milliseconds total_timeout{15000};
        std::chrono::milliseconds max_timeout{60000};
        std::size_t safe_read_retries = 2;
        std::size_t http_per_origin = 32;
        std::size_t pending_requests = 1024;
        std::size_t response_bytes = 16U * 1024U * 1024U;
        std::size_t clients = 64;
        std::size_t client_queue_messages = 1024;
        std::size_t client_queue_bytes = 8U * 1024U * 1024U;
        std::size_t buffer_bytes = 128U * 1024U * 1024U;
        std::size_t request_bytes = 2U * 1024U * 1024U;
        std::chrono::milliseconds unsubscribe_grace{5000};
        std::chrono::milliseconds idle_timeout{60000};
        std::chrono::milliseconds reconnect_min{1000};
        std::chrono::milliseconds reconnect_max{60000};
    };
    struct Settings {
        Limits limits;
        std::size_t worker_threads = 4;
        std::size_t worker_queue = 256;
        std::size_t io_threads = 2;
        std::size_t log_queue = 8192;
        bool debug_logging = false;
        std::chrono::milliseconds startup_timeout{15000};
        std::chrono::milliseconds shutdown_timeout{30000};
    };
    [[nodiscard]] qxs::Result<void> validate(const Settings&) noexcept;
    [[nodiscard]] bool valid_identifier(std::string_view, std::size_t max_bytes = 128) noexcept;
    [[nodiscard]] std::expected<void, Failure> validate_call_fields(const CallFields&, const Limits&) noexcept;
    // Проверка согласованности, НЕ ACL и НЕ право отправки. Дедлайн отсчитывается
    // от момента admission входящего сообщения, а не от очередного retry.
    [[nodiscard]] std::expected<OperationContext, Failure> prepare_context(
        CallFields, Principal, OperationIdentity, const Limits&,
        qxs::ops::Control::Clock::time_point received, qxs::ops::Control parent = {});

    enum class RawFormat { json_utf8, bytes };
    struct RawPayload {
        RawFormat format = RawFormat::bytes;
        std::string data; // Включая NUL, исходные лексемы и пробельные символы.
        std::string content_type;
    };
    struct UpstreamMetadata {
        std::optional<unsigned> http_status;
        std::optional<std::string> exchange_code;
        // Внешний текст недоверенный; фильтрация перед выдачей клиенту.
        std::optional<std::string> exchange_message;
        std::optional<std::chrono::milliseconds> retry_after;
        std::optional<std::int64_t> received_at_ms;
        // Будущий адаптер обязан отфильтровать заголовки по allowlist.
        std::vector<std::pair<std::string, std::string>> allowed_headers;
    };
    struct CallResult {
        Status status = Status::internal_error;
        DeliveryState delivery = DeliveryState::possibly_sent;
        bool retryable = false;
        bool cached = false;
        std::string request_id;
        std::string operation;
        std::string profile;
        std::string catalog_revision;
        UpstreamMetadata upstream;
        std::optional<CommandState> command_state;
        std::optional<RawPayload> raw;
    };
}
