#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>

namespace quaxis::gateway::client {
    // SDK знает только маршруты gatewayd. Ни URL биржи, ни её секреты,
    // ни каталог/адаптеры не входят в этот публичный интерфейс.
    struct Options {
        std::string unix_socket;
        // Взаимоисключающий remote transport. origin — только HTTPS origin,
        // без target/query/userinfo. CA, cert и key принадлежат клиенту IPC.
        std::string https_origin,ca_file,certificate_file,key_file;
        // Не сам bearer token, а защищённый файл; никогда не передавать
        // его содержимое в argv. Для обычного local UID оставляется пустым.
        std::string token_file;
        std::size_t queue_limit=16;
        std::size_t response_limit=32U*1024U*1024U;
    };
    enum class Route { health,status,capabilities,call,reload,recovery,reconcile };
    enum class FailureKind { invalid_options, invalid_request, overloaded, canceled, timeout, transport, protocol, unsupported, rejected, resync_required };
    struct Failure {FailureKind kind;std::error_code code{};bool possibly_sent=false;};
    struct Response {unsigned http_status=0;std::string json;};
    using Outcome=std::expected<Response,Failure>;
    class Client final {
    public:
        [[nodiscard]] static std::expected<std::unique_ptr<Client>,Failure> create(Options);
        ~Client();Client(const Client&)=delete;Client& operator=(const Client&)=delete;
        // Один worker и один переиспользуемый libcurl easy connection cache.
        // Future не означает, что запрос исполнен. Ошибка admission — future
        // не создаётся. Никаких автоматических повторов side effects.
        [[nodiscard]] std::expected<std::future<Outcome>,Failure> request(Route,std::string json={},
            std::chrono::milliseconds timeout=std::chrono::milliseconds(20000),std::stop_token={});
        void request_stop() noexcept;
    private:
        struct Impl;explicit Client(std::unique_ptr<Impl>);std::unique_ptr<Impl> impl_;
    };
    // Отдельное IPC WS-соединение, а не внешний exchange socket. Методы
    // синхронные с абсолютным deadline, вызываются одним владельцем вне event
    // loop. Отдельная сессия не повторяет команды и не скрывает разрывы.
    struct StreamFrame {
        // Точный JSON envelope (для binary — metadata) и неизменённый payload.
        std::string json;
        std::string payload;
        bool binary=false;
    };
    class Stream final {
    public:
        [[nodiscard]] static std::expected<std::unique_ptr<Stream>,Failure> open(Options,
            std::chrono::milliseconds timeout=std::chrono::milliseconds(10000),std::stop_token={});
        ~Stream();Stream(const Stream&)=delete;Stream& operator=(const Stream&)=delete;
        [[nodiscard]] std::expected<void,Failure> send(std::string_view,std::chrono::milliseconds,std::stop_token={});
        [[nodiscard]] std::expected<StreamFrame,Failure> next_frame(std::chrono::milliseconds,std::stop_token={});
        [[nodiscard]] std::expected<std::string,Failure> next(std::chrono::milliseconds,std::stop_token={});
    private:
        struct Impl;explicit Stream(std::unique_ptr<Impl>);std::unique_ptr<Impl> impl_;
    };
    // Асинхронный SDK: один IPC socket и один worker на все подписки.
    // Logical subscription ID остаётся стабильным при смене socket/epoch.
    // Wire subscription_id из JSON — только диагностика, не handle SDK.
    enum class StreamEventKind { subscribed, unsubscribed, status, data, error, disconnected };
    struct StreamEvent {
        StreamEventKind kind=StreamEventKind::error;
        std::uint64_t subscription=0,connection_epoch=0;
        StreamFrame frame;
    };
    using StreamOutcome=std::expected<StreamEvent,Failure>;
    using StreamFuture=std::expected<std::future<StreamOutcome>,Failure>;
    struct AsyncStreamOptions {
        Options endpoint;
        std::size_t subscriptions=32,events=128,event_bytes=8U*1024U*1024U;
        std::chrono::milliseconds reconnect_min{250},reconnect_max{10000};
        std::chrono::milliseconds restore_timeout{15000};
    };
    namespace detail { class StreamWorker; }
    class AsyncStream final {
    public:
        [[nodiscard]] static std::expected<std::unique_ptr<AsyncStream>,Failure> create(AsyncStreamOptions);
        ~AsyncStream();AsyncStream(const AsyncStream&)=delete;AsyncStream& operator=(const AsyncStream&)=delete;
        [[nodiscard]] StreamFuture subscribe(std::string operation,std::string params,
            std::chrono::milliseconds timeout=std::chrono::milliseconds(20000),std::stop_token={});
        [[nodiscard]] StreamFuture unsubscribe(std::uint64_t subscription,
            std::chrono::milliseconds timeout=std::chrono::milliseconds(20000),std::stop_token={});
        [[nodiscard]] StreamFuture next(std::chrono::milliseconds timeout=std::chrono::milliseconds(20000),std::stop_token={});
        void request_stop() noexcept;
    private:
        explicit AsyncStream(std::unique_ptr<detail::StreamWorker>);
        std::unique_ptr<detail::StreamWorker> worker_;
    };

}
