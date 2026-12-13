#pragma once
#include <quaxis/gateway/client.hpp>
#include <functional>
namespace quaxis::gateway::client::detail {
    // Внутренний seam для тестов SDK. В production factory открывает только
    // проверенный IPC endpoint Stream::open; URL из subscribe отсутствует.
    class StreamWire {
    public:
        virtual ~StreamWire()=default;
        virtual std::expected<void,Failure> send(std::string_view,std::chrono::milliseconds,std::stop_token)=0;
        virtual std::expected<StreamFrame,Failure> next(std::chrono::milliseconds,std::stop_token)=0;
    };
    using WireFactory=std::function<std::expected<std::unique_ptr<StreamWire>,Failure>(std::chrono::milliseconds,std::stop_token)>;
    [[nodiscard]] bool stream_options_ok(const AsyncStreamOptions&) noexcept;
    [[nodiscard]] std::expected<StreamFrame,Failure> split_frame(std::string,bool,std::size_t);
    class StreamWorker final {
    public:
        StreamWorker(AsyncStreamOptions,WireFactory);
        ~StreamWorker();StreamWorker(const StreamWorker&)=delete;StreamWorker& operator=(const StreamWorker&)=delete;
        StreamFuture subscribe_private(std::string,std::string,std::string,std::chrono::milliseconds,std::stop_token);
        StreamFuture subscribe(std::string,std::string,std::chrono::milliseconds,std::stop_token);
        StreamFuture unsubscribe(std::uint64_t,std::chrono::milliseconds,std::stop_token);
        StreamFuture next(std::chrono::milliseconds,std::stop_token);
        void stop()noexcept;
    private:
        struct Impl;std::unique_ptr<Impl> impl_;
    };
}
