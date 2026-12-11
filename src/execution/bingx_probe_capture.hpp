#pragma once

#include "execution/ws_transport.hpp"
#include <optional>
#include <utility>

namespace quaxis::gateway::execution {
    // Только явный локальный diagnostic probe публичного BingX Swap.
    // Никакого захвата в обычном daemon, приватных профилях или общем probe.
    // Один scheduler записывает, CLI читает только после shutdown/join.
    struct BingxProbeFrame {
        std::uint64_t session=0,token=0; // RX: generation; TX: send token
        bool received=true,text=true;
        std::size_t wire_bytes=0;
        std::optional<std::string> bytes;
    };
    struct BingxProbeLog {
        static constexpr std::size_t max_frames=12,max_bytes=16U*1024U;
        std::vector<BingxProbeFrame> frames;
        bool allocation_failed=false;
        void remember(std::uint64_t session,std::uint64_t token,bool received,
                      bool text,const std::string& bytes) noexcept {
            if(frames.size()>=max_frames)return;
            try {
                BingxProbeFrame record{session,token,received,text,bytes.size(),std::nullopt};
                // Не обрезаем кадр с последующей попыткой разобрать его как полный.
                if(bytes.size()<=max_bytes)record.bytes=bytes;
                frames.push_back(std::move(record));
            } catch(...) {allocation_failed=true;}
        }
    };
    // Decorator: оборачивает существующий транспорт, не открывает собственных
    // соединений и не изменяет события, admission, квоты или порядок доставки.
    class BingxProbeCapture final:public WsTransport {
        std::unique_ptr<WsTransport> inner_;
        BingxProbeLog& log_;
    public:
        BingxProbeCapture(std::unique_ptr<WsTransport> inner,BingxProbeLog& log)
            :inner_(std::move(inner)),log_(log){}
        bool connect(std::uint64_t id,const catalog::ProtocolProfile& profile) override {
            using namespace catalog;
            if(profile.id!="swap-ws-public"||profile.endpoint!="wss://open-api-swap.bingx.com/swap-market"||
               !profile.provisioned_path.empty()||profile.environment!=Environment::live||
               profile.protocol!=Protocol::websocket_stream||profile.encoding!=FrameEncoding::gzip_json||
               profile.auth!=SessionAuth::none||profile.access!=Access::public_data)return false;
            return inner_->connect(id,profile);
        }
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,Clock::time_point deadline) override {
            // TX — намерение перед admission, не доказательство отправки.
            log_.remember(id,token,false,true,bytes);
            return inner_->send(id,token,std::move(bytes),deadline);
        }
        void abort(std::uint64_t id) noexcept override {inner_->abort(id);}
        WsTransportBatch drain() override {
            auto batch=inner_->drain();
            for(const auto& event:batch.events)
                if(event.kind==WsEventKind::message)
                    log_.remember(event.session,event.token,true,event.text,event.bytes);
            return batch;
        }
        void notify() noexcept override {inner_->notify();}
        void wait_for(std::chrono::milliseconds timeout) override {inner_->wait_for(timeout);}
        void shutdown() noexcept override {inner_->shutdown();}
    };
}
