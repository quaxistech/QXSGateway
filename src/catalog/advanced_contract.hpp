#pragma once

#include <boost/json.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace quaxis::gateway::catalog
{
    struct ProtocolProfile;
    // Проверяемая привязка официального XML к framing. Не декодер цен,
    // не доказательство корректности market data и не разрешение dispatch.
    struct SbeTemplateRule {
        std::uint16_t template_id, root_bytes;
        std::vector<std::uint16_t> group_entry_bytes;
        bool operator==(const SbeTemplateRule&) const = default;
    };
    struct SbeFrameRule {
        std::string schema_file, source;
        std::uint16_t schema_id, version;
        // Профиль u16x4 LE header + u16x2 group dimensions + varString8.
        // Не применяется к Binance FIX SBE или MMWS Bybit автоматически.
        std::vector<SbeTemplateRule> templates;
        bool operator==(const SbeFrameRule&) const = default;
    };
    struct SbeInspection {
        std::uint16_t block_length, template_id, schema_id, version;
        std::size_t symbol_offset, symbol_bytes;
    };
    enum class FixRole { order_entry, drop_copy, market_data };
    enum class FixRecovery { review_required, reset_without_resume };
    struct FixSessionRule {
        FixRole role;
        std::string source;
        // FIX tag-value используется для соответствующих сторон hybrid.
        // Для чистого SBE BeginString не передаётся по сети.
        std::optional<std::string> begin_string;
        bool reset_flag_required;
        FixRecovery recovery;
        std::chrono::seconds heartbeat_min, heartbeat_max;
        bool operator==(const FixSessionRule&) const = default;
    };
    struct FixSofhRule {
        std::uint16_t encoding_type, header_bytes;
        std::string source;
        bool operator==(const FixSofhRule&) const = default;
    };
    enum class AdvancedIssue { unsupported, invalid_rule, malformed, incompatible_schema, resource_limit, memory_limit };
    // Возвращает layout offsets (без borrowed references). Поля root и
    // repeating groups остаются RAW для официального codec.
    [[nodiscard]] std::expected<SbeInspection,AdvancedIssue> inspect_sbe_frame(
        const ProtocolProfile&,std::span<const std::byte>,std::size_t max_bytes=16U*1024U*1024U);
    // SOFH сообщает полную длину бинарного FIX SBE сообщения, включая SOFH.
    // Данные могут содержать лишь начало TCP frame или несколько сообщений.
    // Не утверждаем готовность полного frame до получения указанной длины.
    [[nodiscard]] std::expected<std::uint32_t,AdvancedIssue> fix_sbe_frame_length(
        const ProtocolProfile&,std::span<const std::byte>,std::size_t max_bytes=16U*1024U*1024U);
    [[nodiscard]] bool valid_advanced_profile(const ProtocolProfile&) noexcept;

    // MCP server-specific revision НЕ выводится из наличия HTTPS endpoint.
    // Эти правила выбираются только после официально подтверждённой версии.
    enum class McpLifecycle { initialized_session, stateless_request };
    struct McpEdition {
        std::string_view version;
        McpLifecycle lifecycle;
        bool request_metadata_required;
    };
    [[nodiscard]] std::optional<McpEdition> mcp_edition(std::string_view confirmed_version) noexcept;
    enum class McpFrame { unrelated, result, error, malformed };
    // Общий JSON-RPC envelope для обеих редакций. Строковый id генерируется
    // Gateway. Не выполняет tools/call, не интерпретирует result как успех
    // торговой операции и не принимает tool descriptions как инструкции.
    [[nodiscard]] McpFrame classify_mcp_response(std::string_view request_id,const boost::json::value&) noexcept;
    struct McpToolPage {
        std::vector<std::string> names;
        std::optional<std::string> next_cursor;
    };
    // Список — только evidence для review. Не добавляет разрешённых tools.
    // Оригинальная JSON schema остаётся у вызывающего в RAW; не преобразуем
    // schema/tool descriptor в C++ код и не исполняем tool по одному имени.
    [[nodiscard]] std::expected<McpToolPage,AdvancedIssue> inspect_mcp_tool_page(
        std::string_view request_id,const boost::json::value&,std::size_t max_tools=1024);
}
