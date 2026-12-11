#pragma once
#include "execution/http_engine.hpp"
#include "execution/ws_transport.hpp"
#include <filesystem>
#include <functional>
namespace quaxis::gateway::access {
    // Внутренний composition seam, не SDK и не настройка входящего API.
    // Production entrypoint всегда передаёт штатные QXS transports.
    struct ServiceTransports {
        std::function<std::expected<std::unique_ptr<execution::Transport>,Status>()> http;
        std::function<std::expected<std::unique_ptr<execution::WsTransport>,Status>()> websocket;
    };
    int serve_with_transports(const std::filesystem::path& catalog_root,const std::filesystem::path& policy_path,
              const std::filesystem::path& socket_path,ServiceTransports);
    // Явный runtime entrypoint; offline probes и foundation диагностика
    // сохраняют прежнюю семантику. Ни один listener не запускается скрытно.
    int serve(const std::filesystem::path& catalog_root,const std::filesystem::path& policy_path,
              const std::filesystem::path& socket_path);
    int validate_policy(const std::filesystem::path& policy_path);
}
