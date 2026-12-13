#pragma once
#include "catalog/protocol_contract.hpp"
#include "execution/rate_limiter.hpp"
#include "execution/ws_upgrade.hpp"
#include <memory>
#include <system_error>
#include <vector>

namespace quaxis::gateway::execution {
    enum class WsEventKind { opened, message, sent, disconnected, stopped, connecting };
    enum class WsTransportStage { none, dns, tcp, tls, upgrade, read, write, close, callback };
    struct WsTransportEvent {
        WsEventKind kind;
        std::uint64_t session=0, token=0;
        std::string bytes{};
        bool text=true, success=true;
        unsigned http_status=0;
        WsTransportStage stage=WsTransportStage::none;
        std::error_code error{};
        std::uint16_t peer_close_code=0;
    };
    struct WsTransportBatch {std::vector<WsTransportEvent> events;bool fatal=false;};
    // Доверенный внутренний транспорт; никакого URL из API клиента.
    // Все методы вызываются последовательно engine. connect/send true ->
    // соответственно stopped/sent наблюдаются через drain; false -> нет
    // admission. abort не освобождает lease до подтверждённого stopped.
    class WsTransport {
    public:
        virtual ~WsTransport()=default;
        virtual bool connect(std::uint64_t,const catalog::ProtocolProfile&)=0;
        // Separate trusted admission. Existing transports stay fail-closed
        // until they explicitly implement private connection support.
        virtual bool connect_authenticated(std::uint64_t,const catalog::ProtocolProfile&,const WsUpgradeGrant* =nullptr){return false;}
        virtual bool send(std::uint64_t,std::uint64_t,std::string,Clock::time_point)=0;
        virtual void abort(std::uint64_t) noexcept=0;
        virtual WsTransportBatch drain()=0;
        // Mailbox wakeup: входящее сообщение или локальный admission
        // будят один scheduler; timed wait только для deadlines/quotas.
        virtual void notify() noexcept=0;
        virtual void wait_for(std::chrono::milliseconds maximum)=0;
        // Синхронно закрыть admission и дождаться всех transport callbacks.
        virtual void shutdown() noexcept=0;
    };
    struct WsTransportOptions {
        std::size_t max_connections=16,max_message_bytes=1024U*1024U;
        std::size_t mailbox_messages=512,mailbox_bytes=8U*1024U*1024U;
        std::string ca_file{}; // доверенная конфигурация, не поле подписки
    };
    [[nodiscard]] std::expected<std::unique_ptr<WsTransport>,Status> make_ws_transport(WsTransportOptions={});
}
