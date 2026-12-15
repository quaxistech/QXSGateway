#pragma once
#include "execution/mcp_client.hpp"
#include "exchanges/bitget/reviewed_rest.hpp"
namespace quaxis::gateway::bitget {
    // Только официальный hosted endpoint. Локальная защитная квота,
    // не заявленный лимит Bitget. Версия подтверждается в initialize.
    inline execution::McpProfile agent_hub_profile(){
        return {"bitget","uta-agent-hub","https://agent.bitget.com","/mcp",std::string(reviewed::revision),
            {"2025-11-25","2025-03-26"},{{"local.bitget.agent-hub.ip",catalog::Scope::ip,60,1,std::chrono::minutes(1)}}};
    }
}
