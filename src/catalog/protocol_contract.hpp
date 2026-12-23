#pragma once

#include "core/contracts.hpp"
#include "catalog/quota_contract.hpp"
#include "catalog/advanced_contract.hpp"
#include <boost/json.hpp>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace quaxis::gateway::catalog
{
    // Транспорт и кодировка различны: SBE может идти поверх WS или FIX.
    // Эти типы описывают проверенный адрес/протокол, а не доступность API.
    enum class Protocol { websocket_stream, websocket_rpc, mcp, fix };
    enum class FrameEncoding { json, gzip_json, json_sbe, sbe, fix_tag_value, fix_tag_value_sbe };
    enum class SessionAuth { none, api_key, signed_login, listen_key, oauth, fix_logon, unreviewed };
    enum class Heartbeat { websocket_control, client_text, server_text, client_json, fix_session, unreviewed };
    enum class StreamWire { bitget_args, binance_stream, bingx_data_type, bybit_args, gate_channel };
    enum class SymbolFormat { upper_alnum, upper_dash_pair, upper_underscore_pair, upper_alnum_dash };
    enum class StreamData { snapshot, event, delta }; // event нельзя coalesce как snapshot
    struct ProtocolProfile;
    enum class BinaryData { snapshot,delta,event };
    struct BinaryFrameInfo {
        // Views point into the immutable raw frame or static adapter strings.
        std::string_view topic,instrument_type,symbol;
        BinaryData kind=BinaryData::snapshot;
        std::optional<std::uint64_t> sequence,previous;
    };
    using BinaryDecoder=std::expected<BinaryFrameInfo,AdvancedIssue>(*)(const ProtocolProfile&,std::span<const std::byte>,std::size_t);
    struct ProtocolProfile {
        std::string id, endpoint, source;
        // Непубличный provisioned host не выдумывается; до регистрации
        // доверенным оператором такой профиль не имеет сетевого адреса.
        std::string provisioned_path{};
        Environment environment = Environment::live;
        Protocol protocol = Protocol::websocket_stream;
        FrameEncoding encoding = FrameEncoding::json;
        SessionAuth auth = SessionAuth::unreviewed;
        Heartbeat heartbeat = Heartbeat::unreviewed;
        Access access = Access::unspecified;
        std::vector<ProtocolQuotaRule> quotas{};
        // Только подтверждённые частные framing/session контракты. Отсутствие
        // поля не означает, что такой протокол допускается к исполнению.
        std::optional<SbeFrameRule> sbe_frame{};
        std::optional<FixSessionRule> fix_session{};
        std::optional<FixSofhRule> fix_sofh{};
        BinaryDecoder binary_decoder=nullptr;
        bool operator==(const ProtocolProfile&) const = default;
    };
    // Разрешённый wire-контракт привязан к profile, topic и конкретному
    // классу данных. JSON не может подменить его произвольным шаблоном.
    struct StreamRule {
        std::string profile, channel, source;
        StreamWire wire;
        SymbolFormat symbol_format;
        StreamData data;
        bool operator==(const StreamRule&) const = default;
    };
    // RPC — коррелируемый запрос, не подписка. Пока разрешён только
    // документированный публичный time; приватный сеанс не переиспользуется.
    enum class RpcWire { binance_time };
    struct RpcRule {
        std::string profile, method, source;
        RpcWire wire;
        std::uint64_t request_weight;
        bool operator==(const RpcRule&) const = default;
    };
    struct ProtocolTrust {
        std::map<std::string,ProtocolProfile,std::less<>> profiles;
        std::map<std::string,StreamRule,std::less<>> streams;
        std::map<std::string,RpcRule,std::less<>> rpcs;
    };
    struct StreamDescriptor {
        OperationIdentity identity;
        StreamRule rule;
    };
    struct RpcDescriptor { OperationIdentity identity; RpcRule rule; };
    enum class ProtocolIssue { invalid_catalog, unsupported, invalid_params, invalid_context, resource_limit };
    class ProtocolCatalog final {
    public:
        // Вход — строгий JSON, прочитанный тем же Reader, что REST.
        [[nodiscard]] static std::expected<ProtocolCatalog,ProtocolIssue> compile(
            std::string_view exchange,std::string_view revision,const ProtocolTrust&,
            const boost::json::value&);
        [[nodiscard]] const ProtocolProfile* profile(std::string_view id) const;
        [[nodiscard]] const StreamDescriptor* stream(std::string_view id) const;
        [[nodiscard]] const RpcDescriptor* rpc(std::string_view id) const;
        [[nodiscard]] std::size_t rpc_count() const noexcept { return rpcs_.size(); }
        [[nodiscard]] std::size_t profile_count() const noexcept { return profiles_.size(); }
        [[nodiscard]] std::size_t stream_count() const noexcept { return streams_.size(); }
        [[nodiscard]] bool compatible_with(const ProtocolCatalog&) const;
    private:
        std::map<std::string,ProtocolProfile,std::less<>> profiles_;
        std::map<std::string,StreamDescriptor,std::less<>> streams_;
        std::map<std::string,RpcDescriptor,std::less<>> rpcs_;
    };
    enum class StreamCommand { subscribe, unsubscribe };
    // ID и timestamp генерирует доверенный менеджер, не SDK. Gate требует
    // положительный числовой id и UTC seconds; остальные используют строку.
    struct StreamContext { std::uint64_t request_id = 0; std::int64_t utc_seconds = 0; };
    struct PreparedStream {
        OperationIdentity identity;
        ProtocolProfile profile;
        StreamRule rule;
        StreamCommand command;
        std::string symbol, topic, request_id, message;
        std::uint64_t numeric_id;
        QuotaPlan quota{};
        std::string instrument_type="spot";
        std::string interval{};
    };
    // Не открывает сеть и НЕ даёт разрешения на dispatch. Принимает только
    // документированные read streams. Права и лимиты — в engine.
    [[nodiscard]] std::expected<PreparedStream,ProtocolIssue> prepare_stream(
        const ProtocolCatalog&,std::string_view operation,const boost::json::value& params,
        StreamCommand,StreamContext);
    struct PreparedRpc {
        OperationIdentity identity;
        ProtocolProfile profile;
        RpcRule rule;
        std::string request_id, message;
        QuotaPlan quota{};
    };
    [[nodiscard]] std::expected<PreparedRpc,ProtocolIssue> prepare_rpc(
        const ProtocolCatalog&,std::string_view operation,const boost::json::value& params,std::uint64_t request_id);
    enum class RpcFrame { unrelated, success, error, malformed };
    [[nodiscard]] RpcFrame classify_rpc_frame(const PreparedRpc&,const boost::json::value&);
    enum class FrameKind { unrelated, ack, nack, access_denied, snapshot, event, delta, ignored, malformed };
    // Сопоставление только после декомпрессии и строгого JSON parse.
    // ACK сам по себе не означает LIVE; транспорт обязан сверить epoch и
    // pending command, а snapshot/delta integrity — отдельная задача engine.
    // Проверка символа по категории инструмента: coin-margined допускает
    // официальный суффикс _CM, сам wire-символ не изменяется.
    [[nodiscard]] bool bitget_ws_symbol(std::string_view symbol,std::string_view instrument_type);
    // Only for reviewed Bitget JSON depth frames; exact uint64, never double.
    [[nodiscard]] bool bybit_full_snapshot(const boost::json::value&);
    [[nodiscard]] std::optional<std::pair<std::uint64_t,std::uint64_t>> bitget_depth_sequence(const boost::json::value&);
    [[nodiscard]] FrameKind classify_stream_frame(const PreparedStream&,const boost::json::value&);
}
