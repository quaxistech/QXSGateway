#pragma once

#include "catalog/http_contract.hpp"
#include "catalog/registry.hpp"
#include "execution/rate_limiter.hpp"
#include <functional>
#include <future>
#include <stop_token>

namespace quaxis::gateway::execution {
    // Внутренний контракт транспорта. Только доверенная фабрика передаёт
    // реализацию в dispatcher; клиентский API не принимает URL/transport.
    struct WireResponse {
        unsigned status=0;
        std::vector<std::pair<std::string,std::string>> headers;
        std::string body;
        std::optional<long> new_connections;
    };
    struct WireFailure {
        Status status=Status::network_error;
        DeliveryState delivery=DeliveryState::not_sent;
        std::error_code cause{};
        bool transient=false;
        bool response_limit=false;
        unsigned http_status=0;
    };
    using WireOutcome=std::expected<WireResponse,WireFailure>;
    class Transport {
    public:
        using Completion=std::move_only_function<void(WireOutcome)>;
        virtual ~Transport()=default;
        // Принятие -> completion ровно один раз, включая shutdown/cancel.
        // Ошибка admission -> completion не вызывается. Может завершиться
        // inline; перед вызовом состояние Job уже полностью опубликовано.
        [[nodiscard]] virtual std::expected<void,WireFailure> send(const catalog::PreparedHttp&,
            Clock::time_point deadline,std::stop_token,Completion)=0;
        // Internal control lane; same physical transport, no extra pool.
        virtual std::expected<void,WireFailure> send_control(const catalog::PreparedHttp& p,
            Clock::time_point deadline,std::stop_token stop,Completion done){return send(p,deadline,stop,std::move(done));}
        virtual void quarantine_exchange(std::string_view /*exchange*/,Clock::time_point /*until*/) noexcept{}
        virtual void request_stop() noexcept=0;
    };
    struct HttpOptions {
        std::size_t max_pending=1024, max_per_principal=128, max_active=4, max_per_origin=4;
        std::size_t max_request_bytes=2U*1024U*1024U, max_response_bytes=16U*1024U*1024U;
        std::size_t max_queue_bytes=32U*1024U*1024U, max_cache_bytes=8U*1024U*1024U;
        std::size_t max_cache_entries=256;
        std::chrono::milliseconds max_timeout{60000};
        std::size_t retries=2;
        bool control_reserve=false;
        // Один консервативный network scope на процесс. Не вычисляется из
        // IP DNS назначения; не выбирается входящим клиентом.
        std::string egress="default-egress";
        // Explicitly reviewed public candidate IDs (trusted operator policy).
        // Пустой набор не активирует executor. Не заменяет ACL этапа 6.
        std::set<std::string,std::less<>> enabled_operations;
    };
    struct TimeSample {
        std::int64_t server_ms, offset_ms;
        std::chrono::milliseconds uncertainty;
        Clock::time_point observed;
    };
    struct Payload {
        struct BookVersion {
            std::string symbol;
            std::uint64_t update,sequence;
            Clock::time_point received;
            std::int64_t utc_ms;
        };
        std::optional<BookVersion> book;
        unsigned http_status=0;
        std::optional<std::string> exchange_code;
        std::optional<std::string> exchange_message;
        std::string raw;
        bool json_valid=false;
        std::string content_type;
        std::vector<std::pair<std::string,std::string>> allowed_headers;
        std::optional<std::chrono::milliseconds> retry_after;
        std::optional<long> new_connections;
        std::optional<TimeSample> server_time;
    };
    // RAW общий для всех потребителей single-flight. request_id остаётся
    // у вызывающего; не размножаем 16 MiB ответа на каждое приложение.
    struct HttpResult {
        Status status=Status::internal_error;
        DeliveryState delivery=DeliveryState::not_sent;
        unsigned http_status=0;
        std::shared_ptr<const Payload> payload;
        std::size_t attempts=0;
        bool cached=false;
        std::error_code cause{};
    };
    struct Caller {
        // Устанавливается доверенным локальным кодом. НЕ доказательство ACL.
        std::string principal;
        Clock::time_point deadline;
        std::stop_token stop{};
        std::optional<std::chrono::milliseconds> max_age{};
        bool control=false; // only internal signing-clock admission
    };
    struct HttpStats {
        std::uint64_t accepted=0, rejected=0, completed=0, coalesced=0, cache_hits=0,
            dispatches=0, retries=0;
        std::size_t pending=0,active=0,queue_bytes=0,cache_bytes=0;
    };
    class HttpEngine final {
    public:
        // Снимок закреплён на время жизни engine. Reload/переключение policy
        // координируется будущим владельцем runtime; limiter может быть общим.
        [[nodiscard]] static std::expected<std::unique_ptr<HttpEngine>,Status> create(
            catalog::MultiRevision::Ptr, HttpOptions, std::shared_ptr<RateLimiter>, std::unique_ptr<Transport>);
        ~HttpEngine();
        HttpEngine(const HttpEngine&)=delete;
        HttpEngine& operator=(const HttpEngine&)=delete;
        // Admission error -> future нет. Успех -> future всегда получает
        // результат. Только public read; никаких account_ref/keys/side effects.
        [[nodiscard]] std::expected<std::future<HttpResult>,Status> submit(
            std::string_view operation,std::string_view params,Caller);
        [[nodiscard]] HttpStats statistics() const;
        [[nodiscard]] std::chrono::milliseconds max_timeout() const noexcept;
        void request_stop() noexcept;
        void shutdown() noexcept; // только снаружи; producer lifetime внешний
    private:
        struct Impl;
        explicit HttpEngine(std::unique_ptr<Impl>);
        std::unique_ptr<Impl> impl_;
    };
    // Разбор только стандартизированного Retry-After (seconds / IMF-fixdate).
    // Не доверяем произвольному exchange message как инструкции повтора.
    [[nodiscard]] std::optional<std::chrono::milliseconds> retry_after(
        std::string_view, std::chrono::system_clock::time_point now) noexcept;
}
