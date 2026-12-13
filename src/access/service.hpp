#pragma once
#include "access/private_ws.hpp"
#include "execution/ws_transport.hpp"
#include <filesystem>
#include <functional>
namespace quaxis::gateway::access {
    // Внутренний composition seam, не SDK и не настройка входящего API.
    // Production entrypoint всегда передаёт штатные QXS transports.
    struct ServiceTransports {
        std::function<std::expected<std::unique_ptr<execution::Transport>,Status>()> http;
        std::function<std::expected<std::unique_ptr<execution::WsTransport>,Status>()> websocket;
        // Static reviewed adapter registrations; never loaded from access.json.
        std::shared_ptr<const PrivateContracts> private_contracts{};
        std::function<std::expected<catalog::Registry,catalog::LoadError>()> registry{};
        Settings settings{};
        std::shared_ptr<const execution::WsOperationContracts> ws_contracts{};
        std::shared_ptr<const PrivateWsSessions> ws_sessions{};
        std::shared_ptr<const WsReconciliations> ws_reconciliations{};
    };
    int serve_with_transports(const std::filesystem::path& catalog_root,const std::filesystem::path& policy_path,
              const std::filesystem::path& socket_path,ServiceTransports);
    // Явный runtime entrypoint; offline probes и foundation диагностика
    // сохраняют прежнюю семантику. Ни один listener не запускается скрытно.
    int serve(const std::filesystem::path& catalog_root,const std::filesystem::path& policy_path,
              const std::filesystem::path& socket_path,Settings settings={});
    int validate_policy(const std::filesystem::path& policy_path);
}
