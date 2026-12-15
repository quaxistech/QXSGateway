#pragma once
#include "access/private_execution.hpp"
#include "execution/ws_contract.hpp"

namespace quaxis::gateway::bitget {
    // Формат credential file описан в docs/bitget-stage7-private-reads.md.
    // Секрет приходит из существующего CredentialStore, не из IPC params.
    [[nodiscard]] std::expected<access::SignedFields,Status> sign_rest(
        const catalog::PreparedHttp&,qxs::crypto::ByteView,access::SigningTime);
    [[nodiscard]] std::expected<execution::WsLoginRequest,Status> sign_ws_login(
        qxs::crypto::ByteView,access::SigningTime,std::uint64_t);
    [[nodiscard]] std::expected<execution::WsLoginRequest,Status> sign_demo_ws_login(
        qxs::crypto::ByteView,access::SigningTime,std::uint64_t);
    // Статический перечень reviewed GET/POST. Не активирует произвольные записи
    // runtime-каталога. Для всех операций действует отдельная ACL.
    [[nodiscard]] std::shared_ptr<const access::PrivateContracts> private_rest_contracts();
}
