#pragma once
#include "access/private_ws.hpp"
namespace quaxis::gateway::bitget {
    [[nodiscard]] std::shared_ptr<const execution::WsOperationContracts> private_ws_contracts();
    [[nodiscard]] std::shared_ptr<const access::PrivateWsSessions> private_ws_sessions();
}
