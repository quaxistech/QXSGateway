#pragma once
#include "access/private_ws.hpp"
namespace quaxis::gateway::bitget {
    // Шесть документированных trade topics на том же UTA private socket.
    void register_trading_ws(execution::WsOperationContracts&,access::PrivateWsSessionContract* session=nullptr,bool demo=false);
    [[nodiscard]] std::shared_ptr<const access::WsReconciliations> trading_ws_reconciliations();
}
