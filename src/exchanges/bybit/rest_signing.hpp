#pragma once

#include "access/private_execution.hpp"

namespace quaxis::gateway::bybit {
    // Signs already prepared wire bytes. The adapter's PrivateContract is
    // responsible for the authorized operation, origin and environment.
    [[nodiscard]] std::expected<access::SignedFields,Status> sign_rest(
        const catalog::PreparedHttp&,qxs::crypto::ByteView,access::SigningTime);
}
