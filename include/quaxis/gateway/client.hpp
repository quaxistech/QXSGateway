#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace quaxis::gateway::client {
    // Только доверенная IPC-конфигурация. Ни URL биржи, ни её секреты,
    // ни каталог/адаптеры не входят в этот публичный интерфейс.
    struct Options {
        std::string unix_socket;
        std::string https_origin,ca_file,certificate_file,key_file;
        std::string token_file;
        std::size_t queue_limit=16;
        std::size_t response_limit=32U*1024U*1024U;
        // По умолчанию ожидаем UID приложения. Для group IPC UID сервера
        // указывает оператор; GID опционально фиксирует дополнительную границу.
        // Значения не вычисляются по pathname существующего сокета.
        std::optional<std::uint32_t> unix_server_uid{},unix_server_gid{};
        // Для remote DNS names с непубличными адресами — точный allowlist.
        // Literal IP в доверенном https_origin разрешён непосредственно.
        std::vector<std::string> allowed_nonpublic_ips{};
    };
    enum class Route { health,status,capabilities,call,reload,recovery,reconcile,
                       snapshot,reload_checked,reconcile_checked };
    enum class FailureKind { invalid_options, invalid_request, overloaded, canceled, timeout, transport, protocol, unsupported, rejected, resync_required };
    struct Failure {FailureKind kind;std::error_code code{};bool possibly_sent=false;};
    struct Response {unsigned http_status=0;std::string json;};
    using Outcome=std::expected<Response,Failure>;
    class Client final {
    public:
        [[nodiscard]] static std::expected<std::unique_ptr<Client>,Failure> create(Options);
        ~Client();Client(const Client&)=delete;Client& operator=(const Client&)=delete;
        // QXS::http::Client владеет единственным Multi worker и бюджетом.
        // Future не означает, что запрос исполнен. При отказе admission
        // future не выдаётся. Никаких автоматических повторов side effects.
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
    // Асинхронный SDK: один IPC socket и один прикладной worker на все
    // подписки; нативный QXS WS обслуживается своим executor. Logical ID
    // стабилен при смене socket/epoch. Wire subscription_id — диагностика.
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
        // Private account alias is resolved exclusively by daemon ACL.
        [[nodiscard]] StreamFuture subscribe_private(std::string operation,std::string account_ref,std::string params,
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
