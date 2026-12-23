#pragma once
#include "execution/http_engine.hpp"
#include <qxs/net/endpoint.hpp>
#include <qxs/net/tls.hpp>

namespace quaxis::gateway::execution {
    // Один QXS::http::Client на границу остановки пула (Bybit отдельно).
    // Не создаёт клиент на operation_id, account_id или credential_id.
    // total_connections >= 2 и cached_connections >= 2: соединения делятся
    // между общим и Bybit-клиентами, суммарно не превышая PoolOptions.
    struct PoolOptions {
        std::size_t active=4;
        std::size_t request_bytes=2U*1024U*1024U, response_bytes=16U*1024U*1024U;
        std::size_t transport_bytes=88U*1024U*1024U;
        long total_connections=16, host_connections=4, cached_connections=16;
        std::chrono::milliseconds connect_timeout{5000};
    };
    [[nodiscard]] std::expected<std::unique_ptr<Transport>,Status> make_public_transport(PoolOptions={});
    // Только для доверенной embedding-конфигурации и интеграционного теста.
    // Не экспортируется через входящий API. Явный origin + TLS trust policy;
    // тестовый CA не меняет системное хранилище production клиента.
    [[nodiscard]] std::expected<std::unique_ptr<Transport>,Status> make_scoped_transport(
        PoolOptions, qxs::net::EndpointPolicy, qxs::net::TlsClientOptions);
}
