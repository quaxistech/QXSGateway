#pragma once
#include "execution/ws_transport.hpp"
#include <qxs/net/endpoint.hpp>
#include <qxs/net/tls.hpp>
namespace quaxis::gateway::execution {
    // Только доверенный embedding / loopback integration. Входящий API
    // не принимает эту policy; production factory всегда public WSS.
    [[nodiscard]] std::expected<std::unique_ptr<WsTransport>,Status> make_scoped_ws_transport(
        WsTransportOptions,qxs::net::EndpointPolicy,qxs::net::TlsClientOptions);
}
