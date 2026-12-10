#include "core/contracts.hpp"
#include <algorithm>
#include <utility>

namespace quaxis::gateway
{
    namespace {
        using namespace std::chrono_literals;
        template<class T> bool between(T n, T lo, T hi) noexcept { return lo <= n && n <= hi; }
        auto invalid() noexcept { return std::unexpected(Failure{Status::invalid_request}); }
        bool optional_id(const std::optional<std::string>& s) noexcept
        { return !s || valid_identifier(*s); }
        // Все настройки конечны; это защитные потолки приложения, не биржи.
        constexpr std::size_t mib = 1024U * 1024U;
    }
    std::string_view wire_name(Status s) noexcept
    {
        switch (s) {
        case Status::ok: return "OK";
        case Status::invalid_request: return "INVALID_REQUEST";
        case Status::unsupported_operation: return "UNSUPPORTED_OPERATION";
        case Status::access_denied: return "ACCESS_DENIED";
        case Status::auth_required: return "AUTH_REQUIRED";
        case Status::auth_failed: return "AUTH_FAILED";
        case Status::rate_limited: return "RATE_LIMITED";
        case Status::overloaded: return "OVERLOADED";
        case Status::dns_error: return "DNS_ERROR";
        case Status::tls_error: return "TLS_ERROR";
        case Status::network_error: return "NETWORK_ERROR";
        case Status::timeout: return "TIMEOUT";
        case Status::upstream_error: return "UPSTREAM_ERROR";
        case Status::exchange_rejected: return "EXCHANGE_REJECTED";
        case Status::schema_mismatch: return "SCHEMA_MISMATCH";
        case Status::protocol_error: return "PROTOCOL_ERROR";
        case Status::resync_required: return "RESYNC_REQUIRED";
        case Status::unavailable: return "UNAVAILABLE";
        case Status::unknown_outcome: return "UNKNOWN_OUTCOME";
        case Status::command_conflict: return "COMMAND_CONFLICT";
        case Status::config_error: return "CONFIG_ERROR";
        case Status::internal_error: return "INTERNAL_ERROR";
        }
        return "INTERNAL_ERROR";
    }
    std::string_view wire_name(DeliveryState s) noexcept
    {
        switch (s) {
        case DeliveryState::not_sent: return "NOT_SENT";
        case DeliveryState::possibly_sent: return "POSSIBLY_SENT";
        case DeliveryState::response_received: return "RESPONSE_RECEIVED";
        }
        // Неизвестное состояние никогда не становится доказательством NOT_SENT.
        return "POSSIBLY_SENT";
    }
    std::string_view wire_name(CommandState s) noexcept
    {
        switch (s) {
        case CommandState::pending: return "PENDING";
        case CommandState::confirmed: return "CONFIRMED";
        case CommandState::rejected: return "REJECTED";
        case CommandState::unknown_outcome: return "UNKNOWN_OUTCOME";
        case CommandState::not_sent: return "NOT_SENT";
        }
        return "UNKNOWN_OUTCOME";
    }
    std::string_view wire_name(StreamState s) noexcept
    {
        switch (s) {
        case StreamState::connecting: return "CONNECTING";
        case StreamState::subscribing: return "SUBSCRIBING";
        case StreamState::syncing: return "SYNCING";
        case StreamState::live: return "LIVE";
        case StreamState::reconnecting: return "RECONNECTING";
        case StreamState::stale: return "STALE";
        case StreamState::resync_required: return "RESYNC_REQUIRED";
        case StreamState::rate_limited: return "RATE_LIMITED";
        case StreamState::unavailable: return "UNAVAILABLE";
        case StreamState::reconfiguring: return "RECONFIGURING";
        }
        return "UNAVAILABLE";
    }
    bool valid_identifier(std::string_view s, std::size_t max_bytes) noexcept
    {
        return !s.empty() && s.size() <= max_bytes && std::ranges::all_of(s, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        });
    }
    qxs::Result<void> validate(const Settings& s) noexcept
    {
        const auto& l = s.limits;
        using Ms = std::chrono::milliseconds;
        if (!between(l.connect_timeout, Ms(1), Ms(600000)) ||
            !between(l.total_timeout, l.connect_timeout, l.max_timeout) ||
            !between(l.max_timeout, Ms(1), Ms(600000)) || l.safe_read_retries > 10 ||
            !between(l.http_per_origin, std::size_t{1}, std::size_t{1024}) ||
            !between(l.pending_requests, std::size_t{1}, std::size_t{65536}) ||
            !between(l.clients, std::size_t{1}, std::size_t{4096}) ||
            !between(l.client_queue_messages, std::size_t{1}, std::size_t{65536}) ||
            !between(l.buffer_bytes, std::size_t{1}, 1024 * mib) ||
            !between(l.request_bytes, std::size_t{1}, std::min(l.buffer_bytes, 64 * mib)) ||
            !between(l.response_bytes, std::size_t{1}, std::min(l.buffer_bytes, 256 * mib)) ||
            !between(l.client_queue_bytes, std::size_t{1}, l.buffer_bytes) ||
            !between(l.unsubscribe_grace, Ms(0), Ms(600000)) ||
            !between(l.idle_timeout, Ms(1), Ms(3600000)) || l.unsubscribe_grace > l.idle_timeout ||
            !between(l.reconnect_min, Ms(1), l.reconnect_max) ||
            !between(l.reconnect_max, Ms(1), Ms(3600000)) ||
            !between(s.worker_threads, std::size_t{1}, std::size_t{64}) ||
            !between(s.worker_queue, std::size_t{1}, std::size_t{65536}) ||
            !between(s.io_threads, std::size_t{1}, std::size_t{64}) ||
            !between(s.log_queue, std::size_t{1}, std::size_t{16000}) ||
            !between(s.startup_timeout, Ms(1), Ms(600000)) ||
            !between(s.shutdown_timeout, Ms(1), Ms(600000)))
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        return {};
    }
    std::expected<void, Failure> validate_call_fields(const CallFields& c, const Limits& l) noexcept
    {
        if (!valid_identifier(c.request_id) || !valid_identifier(c.operation) ||
            !optional_id(c.account_ref) || !optional_id(c.command_id) ||
            (c.timeout && (*c.timeout <= 0ms || *c.timeout > l.max_timeout)) ||
            (c.max_age && (*c.max_age < 0ms || *c.max_age > 24h))) return invalid();
        return {};
    }
    std::expected<OperationContext, Failure> prepare_context(CallFields call,
        Principal principal, OperationIdentity op, const Limits& limits,
        qxs::ops::Control::Clock::time_point received, qxs::ops::Control parent)
    {
        using Clock = qxs::ops::Control::Clock;
        if (auto v = validate_call_fields(call, limits); !v) return std::unexpected(v.error());
        if (call.operation != op.id || op.kind == OperationKind::websocket_subscription)
            return std::unexpected(Failure{Status::unsupported_operation});
        if (!valid_identifier(op.exchange) || !valid_identifier(op.profile) ||
            !valid_identifier(op.catalog_revision))
            return std::unexpected(Failure{Status::config_error});
        if (principal.valueless_by_exception() || std::holds_alternative<std::monostate>(principal))
            return std::unexpected(Failure{Status::access_denied});
        if (const auto* remote = std::get_if<RemotePrincipal>(&principal);
            remote && !valid_identifier(remote->id))
            return std::unexpected(Failure{Status::access_denied});
        const bool read = op.effect == Effect::read;
        const bool private_access = op.access == Access::private_account;
        if ((op.access != Access::public_data && !private_access) ||
            (op.kind != OperationKind::rest && op.kind != OperationKind::websocket_rpc && op.kind != OperationKind::mcp) ||
            (op.environment != Environment::live && op.environment != Environment::demo) ||
            (op.effect != Effect::read && op.effect != Effect::write && op.effect != Effect::transfer &&
             op.effect != Effect::withdraw && op.effect != Effect::credential && op.effect != Effect::admin) ||
            (!read && !private_access) || (op.cacheable && (!read || private_access)))
            return std::unexpected(Failure{Status::config_error});
        if (private_access && !call.account_ref)
            return std::unexpected(Failure{Status::auth_required});
        if ((!private_access && call.account_ref) || (read && call.command_id) ||
            (!read && !call.command_id) || (call.max_age && !op.cacheable)) return invalid();
        const auto timeout = call.timeout.value_or(limits.total_timeout);
        if (timeout <= 0ms || timeout > 600000ms || received > Clock::now()) return invalid();
        // Ограничиваем сложение, не вычитаем произвольные time_points.
        const auto delta = std::chrono::duration_cast<Clock::duration>(timeout);
        const auto end = received > Clock::time_point::max() - delta
            ? Clock::time_point::max() : received + delta;
        parent.deadline = std::min(parent.deadline, end);
        if (auto v = qxs::ops::check(parent); !v)
            return std::unexpected(Failure{v.error() == std::errc::timed_out ? Status::timeout : Status::unavailable, v.error()});
        return OperationContext{std::move(principal), std::move(op), std::move(call), parent};
    }
}
