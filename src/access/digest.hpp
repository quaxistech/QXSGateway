#pragma once
#include "core/contracts.hpp"
#include <qxs/crypto.hpp>
#include <qxs/encoding.hpp>

namespace quaxis::gateway::access {
    // Общий SHA-256 для principal authentication и durable fingerprint.
    // Не зависит от JSON/Policy, поэтому журнал инструментируется TSan
    // независимо от ограничений Boost.JSON. Алгоритм остаётся в QXSLib.
    [[nodiscard]] inline std::expected<std::string,Status> digest(std::string_view bytes){
        auto h=qxs::crypto::hash(qxs::crypto::Digest::sha256,qxs::encoding::bytes(bytes));
        if(!h)return std::unexpected(Status::internal_error);
        auto s=qxs::encoding::hex_encode(*h);
        if(!s)return std::unexpected(Status::internal_error);
        return std::move(*s);
    }
}
