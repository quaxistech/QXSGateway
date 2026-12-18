#pragma once
#include "core/contracts.hpp"
#include <boost/json.hpp>
#include <span>

namespace quaxis::gateway::exchanges {
    // Специфика бирж находится в adapter policy, не в scheduler/transport.
    // Эти hooks не подписывают запросы и не расширяют access policy.
    [[nodiscard]] bool is_server_time(std::string_view id) noexcept;
    [[nodiscard]] std::string_view server_time_parameters(std::string_view id) noexcept;
    [[nodiscard]] std::optional<std::int64_t> server_time_ms(const OperationIdentity&,const boost::json::value&,
        std::span<const std::pair<std::string,std::string>> headers);
    enum class Throttle { none, limited, blocked };
    [[nodiscard]] Throttle throttle(const OperationIdentity&,unsigned http_status,std::string_view code) noexcept;
}
