#include <quaxis/gateway/client.hpp>
#include "stream_worker.hpp"
#include <qxs/http/client.hpp>
#include <qxs/websocket/client.hpp>
#include <qxs/net/error.hpp>
#include <qxs/secrets.hpp>
#include <qxs/json.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/address.hpp>
#include <openssl/crypto.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace quaxis::gateway::client {
    namespace {
        namespace net = qxs::net;
        namespace http = qxs::http;
        namespace ws = qxs::websocket;
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        constexpr std::size_t MiB = 1024U * 1024U;
        constexpr std::size_t max_request = 2U * MiB;
        Failure fail(FailureKind kind, bool sent = false, std::error_code code = {}) {
            return {kind, code, sent};
        }
        Failure network_failure(std::error_code code, bool sent = false) {
            auto kind = FailureKind::transport;
            if (code == std::errc::timed_out) kind = FailureKind::timeout;
            else if (code == std::errc::operation_canceled || code == http::Errc::client_closed) kind = FailureKind::canceled;
            else if (code == std::errc::no_buffer_space || code == std::errc::not_enough_memory ||
                code == http::Errc::request_limit || code == http::Errc::response_body_limit ||
                code == http::Errc::response_header_limit) kind = FailureKind::overloaded;
            else if (code == net::Errc::unsupported_scheme || code == http::Errc::unsupported_runtime) kind = FailureKind::unsupported;
            else if (code == http::Errc::malformed_response || code == http::Errc::replay_denied) kind = FailureKind::protocol;
            else if (code == http::Errc::peer_denied || code == net::Errc::origin_denied ||
                code == net::Errc::address_denied) kind = FailureKind::rejected;
            return fail(kind, sent, code);
        }
        bool absolute(const std::string& path) {
            return !path.empty() && path.size() <= 4096 && path.find('\0') == path.npos &&
                std::filesystem::path(path).is_absolute();
        }
        bool hex(std::string_view s) {
            return s.size() == 64 && std::ranges::all_of(s, [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            });
        }
        bool valid(const Options& o) {
            if (!o.queue_limit || o.queue_limit > 64 || !o.response_limit || o.response_limit > 32U * MiB ||
                o.allowed_nonpublic_ips.size() > net::max_resolved_endpoints) return false;
            if (!o.unix_socket.empty()) {
                return net::valid_unix_path(o.unix_socket) && o.https_origin.empty() && o.ca_file.empty() &&
                    o.certificate_file.empty() && o.key_file.empty() && o.allowed_nonpublic_ips.empty() &&
                    (o.token_file.empty() || absolute(o.token_file)) &&
                    (!o.unix_server_gid || o.unix_server_uid.has_value());
            }
            if (o.unix_server_uid || o.unix_server_gid || !o.token_file.empty() ||
                !o.https_origin.starts_with("https://") || !absolute(o.ca_file) ||
                !absolute(o.certificate_file) || !absolute(o.key_file)) return false;
            auto authority = std::string_view(o.https_origin).substr(8);
            if (authority.empty() || authority.size() > 255 || authority.find_first_of("/?#@\\%\r\n\t ") != authority.npos ||
                authority.find('\0') != authority.npos) return false;
            auto url = net::parse_url(o.https_origin + "/");
            return url && url->scheme() == net::Scheme::https && url->target() == "/";
        }
        struct Profile {
            std::string origin;
            net::EndpointPolicy policy = net::EndpointPolicy::public_only();
            std::optional<net::UnixEndpoint> local;
            net::TlsClientOptions tls;
        };
        std::expected<Profile, Failure> profile(const Options& o, bool websocket) {
            if (!valid(o)) return std::unexpected(fail(FailureKind::invalid_options));
            Profile result;
            if (!o.unix_socket.empty()) {
                // Явная server identity из доверенной конфигурации, не stat()
                // существующего pathname. QXSLib проверит SO_PEERCRED до I/O.
                result.origin = websocket ? "ws://localhost" : "http://localhost";
                result.local = net::UnixEndpoint{o.unix_socket,
                    o.unix_server_uid.value_or(static_cast<std::uint32_t>(::geteuid())), o.unix_server_gid};
                return result;
            }
            result.origin = websocket ? "wss://" + o.https_origin.substr(8) : o.https_origin;
            auto parsed = net::parse_url(result.origin + "/");
            if (!parsed) return std::unexpected(fail(FailureKind::invalid_options, false, parsed.error()));
            std::vector<boost::asio::ip::address> addresses;
            // IP literal сам задан оператором, поэтому является точным
            // nonpublic allowlist entry. DNS names требуют явного списка IP.
            if (parsed->literal()) addresses.push_back(*parsed->literal());
            for (const auto& text : o.allowed_nonpublic_ips) {
                boost::system::error_code error;
                auto address = boost::asio::ip::make_address(text, error);
                if (error || (address.is_v6() && address.to_v6().scope_id() != 0))
                    return std::unexpected(fail(FailureKind::invalid_options));
                if (std::ranges::find(addresses, address) == addresses.end()) addresses.push_back(address);
            }
            auto policy = net::EndpointPolicy::trusted_origin(*parsed, addresses);
            if (!policy) return std::unexpected(fail(FailureKind::invalid_options, false, policy.error()));
            result.policy = std::move(*policy);
            result.tls.system_roots = false;
            result.tls.ca_file = o.ca_file;
            result.tls.identity = net::TlsIdentity{result.origin + "/", o.certificate_file, o.key_file};
            return result;
        }
        template<class Header>
        std::expected<void, Failure> add_auth(const Options& o, std::vector<Header>& headers) {
            if (o.token_file.empty()) return {};
            auto bytes = qxs::read_secret_file(o.token_file, 64);
            if (!bytes) return std::unexpected(fail(FailureKind::invalid_options));
            struct Cleanse { std::string& value; ~Cleanse() { OPENSSL_cleanse(value.data(), value.size()); } } wipe{*bytes};
            if (!hex(*bytes)) return std::unexpected(fail(FailureKind::invalid_options));
            // Нативный transport владеет заголовком после move. Не сохраняем
            // его в SDK, diagnostics или конфигурации; token читается заново.
            headers.push_back(Header{"Authorization", "Bearer " + *bytes});
            return {};
        }
        std::string_view route_path(Route r) {
            switch (r) {
            case Route::health: return "/v1/health";
            case Route::status: return "/v1/status";
            case Route::snapshot: return "/v1/status?snapshot=1";
            case Route::capabilities: return "/v1/capabilities";
            case Route::call: return "/v1/call";
            case Route::reload_checked:
            case Route::reload: return "/v1/admin/reload";
            case Route::recovery: return "/v1/admin/recovery";
            case Route::reconcile_checked:
            case Route::reconcile: return "/v1/admin/reconcile";
            }
            return {};
        }
        bool checked(Route r) {return r==Route::reload_checked||r==Route::reconcile_checked;}
        bool post(Route r) { return checked(r)||r == Route::call || r == Route::reload || r == Route::recovery || r == Route::reconcile; }
        bool object_json(std::string_view data, std::size_t limit) {
            qxs::JsonLimits limits;
            limits.max_bytes = limit;
            limits.max_string_bytes = limit;
            auto parsed = qxs::parse_json(data, limits);
            return parsed && parsed->is_object();
        }
        Outcome response(http::Outcome result, std::size_t limit) {
            if (!result) return std::unexpected(network_failure(result.error().code,
                result.error().delivery != http::Delivery::not_sent));
            if (result->status < 200 || result->status > 599 || !object_json(result->body, limit))
                return std::unexpected(fail(FailureKind::protocol, true));
            return Response{static_cast<unsigned>(result->status), std::move(result->body)};
        }
    }

    struct Client::Impl {
        const Options options;
        const Profile endpoint;
        std::unique_ptr<http::Client> transport;
        Impl(Options o, Profile p, std::unique_ptr<http::Client> t)
            : options(std::move(o)), endpoint(std::move(p)), transport(std::move(t)) {}
        ~Impl() { transport->request_stop(); (void)transport->shutdown(); }
    };
    Client::Client(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
    Client::~Client() = default;
    std::expected<std::unique_ptr<Client>, Failure> Client::create(Options o) {
        try {
            auto endpoint = profile(o, false);
            if (!endpoint) return std::unexpected(endpoint.error());
            http::Options native;
            native.local = endpoint->local;
            native.tls = endpoint->tls;
            native.http2 = false;
            native.max_requests = o.queue_limit;
            // Один IPC HTTP worker/transport, без второго SDK queue/thread.
            // Никакой pool на API key. Учитываем реальный bounded admission
            // библиотеки; лимит памяти может отказать раньше лимита запросов.
            native.max_active = std::min(o.queue_limit, std::size_t{4});
            native.max_dns = native.max_active;
            native.max_total_connections = static_cast<long>(native.max_active);
            native.max_host_connections = native.max_total_connections;
            native.max_cached_connections = native.max_total_connections;
            native.max_request_body = max_request;
            native.max_response_body = o.response_limit;
            native.max_admitted_bytes = 128U * MiB;
            auto transport = http::Client::create(std::move(native));
            if (!transport) return std::unexpected(network_failure(transport.error()));
            return std::unique_ptr<Client>(new Client(std::make_unique<Impl>(std::move(o),
                std::move(*endpoint), std::move(*transport))));
        } catch (...) { return std::unexpected(fail(FailureKind::overloaded)); }
    }
    std::expected<std::future<Outcome>, Failure> Client::request(Route route, std::string json,
        std::chrono::milliseconds timeout, std::stop_token stop) {
        try {
            if (route_path(route).empty() || timeout <= 0ms || timeout > 120s || json.size() > max_request ||
                (post(route) ? json.empty() : !json.empty())) return std::unexpected(fail(FailureKind::invalid_request));
            if (stop.stop_requested()) return std::unexpected(fail(FailureKind::canceled));
            if(checked(route)){
                qxs::JsonLimits limits;limits.max_bytes=4096;
                auto input=qxs::parse_json(json,limits);
                const auto* match=input&&input->is_object()?input->as_object().if_contains("if_match"):nullptr;
                if(!match||!match->is_string()||match->as_string().empty())
                    return std::unexpected(fail(FailureKind::invalid_request));
            }
            auto deadline = net::Deadline::after(timeout);
            if (!deadline) return std::unexpected(network_failure(deadline.error()));
            http::Request request(impl_->endpoint.origin + std::string(route_path(route)), *deadline, impl_->endpoint.policy);
            if (post(route)) { request.method = http::Method::post; request.body = std::move(json); }
            request.headers.push_back({"Content-Type", "application/json"});
            if (auto auth = add_auth(impl_->options, request.headers); !auth) return std::unexpected(auth.error());
            std::promise<Outcome> promise;
            auto future = promise.get_future();
            const auto limit = impl_->options.response_limit;
            // QXS::http гарантирует callback ровно один раз после admission.
            // Handler владеет promise и не ссылается на Client/Impl. Не ждёт
            // других callbacks и не делает повторов даже при lost response.
            auto admitted = impl_->transport->async_request(std::move(request),
                [p = std::move(promise), limit](http::Outcome result) mutable {
                    Outcome out = std::unexpected(fail(FailureKind::overloaded, true));
                    try { out = response(std::move(result), limit); } catch (...) {}
                    p.set_value(std::move(out));
                }, stop);
            if (!admitted) return std::unexpected(network_failure(admitted.error()));
            return future;
        } catch (...) { return std::unexpected(fail(FailureKind::overloaded)); }
    }
    void Client::request_stop() noexcept { impl_->transport->request_stop(); }

    struct Stream::Impl {
        struct Mailbox {
            std::mutex mutex;
            std::condition_variable_any cv;
            std::deque<ws::Message> messages;
            const std::size_t max_messages, max_bytes;
            std::size_t bytes = 0;
            std::uint64_t generation = 0;
            bool opened = false, failed = false;
            Failure failure = fail(FailureKind::transport);
            std::stop_source lifetime;
            Mailbox(std::size_t n, std::size_t b) : max_messages(n), max_bytes(b) {}
            void terminate(Failure why) noexcept {
                { std::lock_guard lock(mutex);
                    if (!failed) { failed = true; failure = why; }
                    opened = false; messages.clear(); bytes = 0; cv.notify_all(); }
                // Отмена connection token закрывает транспорт. Не держим
                // mailbox mutex при синхронном вызове stop callbacks.
                lifetime.request_stop();
            }
            void terminate_disconnect(Failure why) noexcept {
                { std::lock_guard lock(mutex);
                    if (opened && why.kind == FailureKind::timeout) why.kind = FailureKind::transport;
                    if (!failed) { failed = true; failure = why; }
                    opened = false; messages.clear(); bytes = 0; cv.notify_all(); }
                lifetime.request_stop();
            }
            void event(ws::Event event) {
                if (event.status == ws::Status::open) {
                    std::lock_guard lock(mutex);
                    if (!failed) { opened = true; generation = event.generation; }
                    cv.notify_all();
                } else if (event.status == ws::Status::disconnected || event.status == ws::Status::stopped) {
                    terminate_disconnect(network_failure(event.error));
                }
            }
            void message(std::uint64_t gen, ws::Message value) noexcept {
                bool overflow = false;
                {
                    std::lock_guard lock(mutex);
                    if (!opened || failed || generation != gen) return;
                    if (messages.size() >= max_messages || value.data.size() > max_bytes - bytes) overflow = true;
                    else try {
                        const auto size = value.data.size();
                        messages.push_back(std::move(value)); bytes += size; cv.notify_one();
                    } catch (...) { overflow = true; }
                }
                if (overflow) terminate(fail(FailureKind::resync_required));
            }
        };
        const Options options;
        const std::size_t frame_limit;
        boost::asio::io_context io;
        boost::asio::executor_work_guard<boost::asio::io_context::executor_type> guard{io.get_executor()};
        std::shared_ptr<Mailbox> box;
        std::unique_ptr<ws::Client> transport;
        std::unique_ptr<ws::Connection> connection;
        std::thread worker;
        explicit Impl(Options o) : options(std::move(o)), frame_limit(std::min(options.response_limit, 16U * MiB)),
            box(std::make_shared<Mailbox>(options.queue_limit, std::max(frame_limit, 8U * MiB))) {}
        ~Impl() {
            if (transport) transport->shutdown();
            box->lifetime.request_stop();
            connection.reset(); transport.reset(); guard.reset();
            if (worker.joinable()) worker.join();
            // Executor жив до полного drain; stop() здесь потерял бы
            // отменённые операции и их владельцев. При исключении run()
            // дочищаем обработчики в текущем потоке.
            try { if (io.stopped()) io.restart(); io.run(); } catch (...) { std::terminate(); }
        }
        void start_worker() {
            worker = std::thread([this] {
                try { io.run(); }
                catch (...) { box->terminate(fail(FailureKind::transport)); }
            });
        }
        Failure waiting_failure(std::stop_token stop) const {
            if (stop.stop_requested()) return fail(FailureKind::canceled);
            return box->failed ? box->failure : fail(FailureKind::timeout);
        }
    };
    Stream::Stream(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
    Stream::~Stream() = default;
    std::expected<std::unique_ptr<Stream>, Failure> Stream::open(Options o,
        std::chrono::milliseconds timeout, std::stop_token stop) {
        try {
            if (timeout <= 0ms || timeout > 60s || !valid(o)) return std::unexpected(fail(FailureKind::invalid_options));
            if (stop.stop_requested()) return std::unexpected(fail(FailureKind::canceled));
            const auto end = Clock::now() + timeout;
            auto endpoint = profile(o, true);
            if (!endpoint) return std::unexpected(endpoint.error());
            auto p = std::make_unique<Impl>(std::move(o));
            ws::Options native;
            native.max_connections = 1; native.max_dns = 1;
            native.max_message_bytes = std::max(p->frame_limit, max_request);
            native.max_queue_messages = 1; native.max_queue_bytes = max_request;
            native.connect_timeout = timeout; native.idle_timeout = 90s;
            native.max_reconnects = 0; // StreamWorker — единственный owner восстановления.
            native.tls = std::move(endpoint->tls); native.local = std::move(endpoint->local);
            auto transport = ws::Client::create(p->io.get_executor(), std::move(native));
            if (!transport) return std::unexpected(network_failure(transport.error()));
            p->transport = std::move(*transport);
            ws::Request request;
            request.url = endpoint->origin + "/v1/stream"; request.policy = std::move(endpoint->policy);
            if (auto auth = add_auth(p->options, request.headers); !auth) return std::unexpected(auth.error());
            ws::Handlers handlers;
            handlers.event = [box = p->box](ws::Event event) { box->event(event); };
            handlers.message = [box = p->box](std::uint64_t gen, ws::Message value) { box->message(gen, std::move(value)); };
            auto connection = p->transport->connect(std::move(request), std::move(handlers), p->box->lifetime.get_token());
            if (!connection) return std::unexpected(network_failure(connection.error()));
            p->connection = std::move(*connection);
            p->start_worker();
            // stop относится только к open(), а не к будущему lifetime Stream.
            std::unique_lock lock(p->box->mutex);
            p->box->cv.wait_until(lock, stop, end, [&] { return p->box->opened || p->box->failed; });
            if (stop.stop_requested() || Clock::now() >= end || !p->box->opened)
                return std::unexpected(p->waiting_failure(stop));
            lock.unlock();
            return std::unique_ptr<Stream>(new Stream(std::move(p)));
        } catch (...) { return std::unexpected(fail(FailureKind::overloaded)); }
    }
    std::expected<void, Failure> Stream::send(std::string_view json,
        std::chrono::milliseconds timeout, std::stop_token stop) {
        if (json.empty() || json.size() > max_request || timeout <= 0ms || timeout > 60s)
            return std::unexpected(fail(FailureKind::invalid_request));
        if (stop.stop_requested()) return std::unexpected(fail(FailureKind::canceled));
        try {
            auto deadline = net::Deadline::after(timeout);
            if (!deadline) return std::unexpected(network_failure(deadline.error()));
            std::uint64_t generation = 0;
            { std::lock_guard lock(impl_->box->mutex);
                if (!impl_->box->opened || impl_->box->failed) return std::unexpected(impl_->box->failure);
                generation = impl_->box->generation; }
            struct Completion { std::mutex mutex; std::condition_variable_any cv; std::optional<ws::SendResult> value; };
            auto completion = std::make_shared<Completion>();
            auto admitted = impl_->connection->send(generation, {std::string(json), true}, *deadline,
                [completion](ws::SendResult result) {
                    std::lock_guard lock(completion->mutex); completion->value = result; completion->cv.notify_all();
                }, stop);
            if (!admitted) return std::unexpected(network_failure(admitted.error()));
            std::unique_lock lock(completion->mutex);
            completion->cv.wait_until(lock, stop, deadline->time_point(), [&] { return completion->value.has_value(); });
            if (!completion->value) {
                auto why = fail(stop.stop_requested() ? FailureKind::canceled : FailureKind::timeout, true);
                lock.unlock(); impl_->box->terminate(why); return std::unexpected(why);
            }
            const auto result = *completion->value;
            lock.unlock();
            if (result.error || result.delivery != ws::Delivery::written) {
                auto why = network_failure(result.error, result.delivery != ws::Delivery::not_sent);
                // Не переиспользуем неопределённую команду или generation.
                impl_->box->terminate(why); return std::unexpected(why);
            }
            return {};
        } catch (...) { impl_->box->terminate(fail(FailureKind::overloaded, true));
            return std::unexpected(fail(FailureKind::overloaded, true)); }
    }
    std::expected<StreamFrame, Failure> Stream::next_frame(std::chrono::milliseconds timeout, std::stop_token stop) {
        if (timeout <= 0ms || timeout > 60s) return std::unexpected(fail(FailureKind::invalid_request));
        try {
            std::unique_lock lock(impl_->box->mutex);
            const auto end = Clock::now() + timeout;
            impl_->box->cv.wait_until(lock, stop, end, [&] { return impl_->box->failed || !impl_->box->messages.empty(); });
            if (stop.stop_requested() || impl_->box->failed || impl_->box->messages.empty())
                return std::unexpected(impl_->waiting_failure(stop));
            auto message = std::move(impl_->box->messages.front());
            impl_->box->messages.pop_front(); impl_->box->bytes -= message.data.size();
            lock.unlock();
            auto frame = detail::split_frame(std::move(message.data), !message.text, impl_->frame_limit);
            if (!frame || !object_json(frame->json, impl_->frame_limit)) {
                auto why = frame ? fail(FailureKind::protocol) : frame.error();
                impl_->box->terminate(why); return std::unexpected(why);
            }
            return frame;
        } catch (...) { impl_->box->terminate(fail(FailureKind::overloaded)); return std::unexpected(fail(FailureKind::overloaded)); }
    }
    std::expected<std::string, Failure> Stream::next(std::chrono::milliseconds timeout, std::stop_token stop) {
        auto frame = next_frame(timeout, stop);
        if (!frame) return std::unexpected(frame.error());
        if (frame->binary) { impl_->box->terminate(fail(FailureKind::protocol)); return std::unexpected(fail(FailureKind::protocol)); }
        return std::move(frame->json);
    }
    namespace {
        class IpcWire final : public detail::StreamWire {
            std::unique_ptr<Stream> stream_;
        public:
            explicit IpcWire(std::unique_ptr<Stream> stream) : stream_(std::move(stream)) {}
            std::expected<void, Failure> send(std::string_view s, std::chrono::milliseconds t, std::stop_token stop) override {
                return stream_->send(s, t, stop);
            }
            std::expected<StreamFrame, Failure> next(std::chrono::milliseconds t, std::stop_token stop) override {
                return stream_->next_frame(t, stop);
            }
        };
    }
    std::expected<std::unique_ptr<AsyncStream>, Failure> AsyncStream::create(AsyncStreamOptions options) {
        try {
            if (!valid(options.endpoint) || !detail::stream_options_ok(options))
                return std::unexpected(fail(FailureKind::invalid_options));
            detail::WireFactory factory = [endpoint = options.endpoint](std::chrono::milliseconds t, std::stop_token stop)
                -> std::expected<std::unique_ptr<detail::StreamWire>, Failure> {
                auto stream = Stream::open(endpoint, t, stop);
                if (!stream) return std::unexpected(stream.error());
                return std::make_unique<IpcWire>(std::move(*stream));
            };
            return std::unique_ptr<AsyncStream>(new AsyncStream(std::make_unique<detail::StreamWorker>(std::move(options), std::move(factory))));
        } catch (...) { return std::unexpected(fail(FailureKind::overloaded)); }
    }
}
