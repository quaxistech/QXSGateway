#pragma once
#include "execution/http_engine.hpp"

namespace quaxis::gateway::execution {
    struct Inspected {
        HttpResult result;
        bool retry=false;
        bool banned=false;
        std::optional<std::chrono::milliseconds> cooldown;
        bool uid_only=false;
    };
    // Обработка завершения не выполняется на сетевом worker QXSLib.
    [[nodiscard]] Inspected inspect_response(const catalog::ResolvedOperation&,
        WireOutcome,std::size_t max_bytes,Clock::time_point started,Clock::time_point received,
        std::chrono::system_clock::time_point wall_started,
        std::chrono::system_clock::time_point wall_received);
}
