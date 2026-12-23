#pragma once
#include "catalog/registry.hpp"
#include "execution/ws_contract.hpp"
#include "execution/http_engine.hpp"
#include <set>
#include <map>

namespace quaxis::gateway::execution {
    struct WsOptions {
        std::size_t max_sessions=16,max_channels_per_session=40,max_consumers=512,max_per_principal=128;
        std::size_t max_queue_messages=16,max_queue_bytes=1024U*1024U,max_total_queue_bytes=16U*1024U*1024U;
        std::size_t max_message_bytes=1024U*1024U;
        std::chrono::milliseconds ack_timeout{10000},snapshot_timeout{30000},unsubscribe_grace{5000},idle_timeout{60000};
        std::chrono::milliseconds reconnect_min{1000},reconnect_max{60000};
        std::size_t max_reconnects=8;
        std::string egress="default-egress";
        std::set<std::string,std::less<>> enabled_operations;
        std::shared_ptr<const WsOperationContracts> trusted_operations{};
        std::shared_ptr<HttpEngine> snapshot_engine{};
    };
    struct WsPacket {
        std::uint64_t epoch=0,sequence=0;
        std::shared_ptr<const std::string> raw;
        // RAW JSON после gzip, без пересериализации/округления.
        Clock::time_point received{};
        bool rpc=false;
        Status status=Status::ok;
        bool binary=false;
        std::int64_t received_at_ms=0;
        bool rest_snapshot=false;
    };
    struct WsConsumerState {
        StreamState state=StreamState::connecting;
        std::uint64_t epoch=0;
        Status status=Status::ok;
        bool terminal=false;
        std::size_t queued=0;
    };
    // Состояние и ответ RPC наблюдаются под одной блокировкой.
    // terminal=true с packet означает финальный ответ, а не обрыв.
    // queued — число оставшихся пакетов после извлечения.
    struct WsRpcPoll {
        WsConsumerState state;
        std::optional<WsPacket> packet;
    };
    // Диагностика хранит только доверенные идентификаторы и машинные
    // причины. Ни одного байта полученного или отправленного payload.
    struct WsDiagnostic {
        std::string exchange,profile,operation;
        std::uint64_t session=0,generation=0;
        std::string_view reason;
        WsTransportStage stage=WsTransportStage::none;
        std::error_code error{};
        unsigned http_status=0;
        std::uint16_t peer_close_code=0;
    };
    struct WsOperationStats {
        std::uint64_t subscribe_acks=0,unsubscribe_acks=0,nacks=0,snapshots=0,first_events=0,reconnects=0,quota_denials=0,capacity_denials=0;
    };
    struct WsStats {
        std::size_t sessions=0,channels=0,consumers=0,queued_bytes=0;
        std::uint64_t connects=0,subscribes=0,unsubscribes=0,unsubscribe_acks=0,reconnects=0,fanout=0,overflow=0,rpcs=0;
        std::uint64_t opened=0,connect_rejected=0,disconnected=0,subscribe_acks=0,nacks=0,
            heartbeat_received=0,heartbeat_sent=0,quota_denials=0,unmatched_frames=0,diagnostics_dropped=0;
    };
    struct WsProfileStats {
        std::size_t sessions=0,open=0,channels=0,live=0,consumers=0;
        std::optional<std::chrono::milliseconds> last_data_age;
    };
    using WsProfiles=std::map<std::string,WsProfileStats,std::less<>>;
    class WsEngine final {
    public:
        static std::expected<std::unique_ptr<WsEngine>,Status> create(catalog::MultiRevision::Ptr,
            WsOptions,std::shared_ptr<RateLimiter>,std::unique_ptr<WsTransport>);
        ~WsEngine();
        WsEngine(const WsEngine&)=delete;
        WsEngine& operator=(const WsEngine&)=delete;
        // principal устанавливается доверенным кодом, не является ACL.
        // Прикладной поток получает pull handle; engine никогда не вызывает
        // клиентский код и не блокируется на медленном потребителе.
        [[nodiscard]] std::expected<std::uint64_t,Status> subscribe(std::string_view principal,
            std::string_view operation,std::string_view params,std::shared_ptr<WsBinding> binding={});
        // Public read RPC без автоматического replay, deadline абсолютный.
        [[nodiscard]] std::expected<std::uint64_t,Status> rpc(std::string_view principal,
            std::string_view operation,std::string_view params,Clock::time_point deadline);
        // Допуск только статически зарегистрированного trusted contract.
        // Для private обязателен binding от PolicySlot; RPC никогда не replay.
        [[nodiscard]] std::expected<std::uint64_t,Status> trusted(std::string_view principal,
            std::string_view operation,std::string_view params,Clock::time_point deadline,
            std::shared_ptr<WsBinding> binding={});
        [[nodiscard]] std::optional<WsConsumerState> state(std::string_view principal,std::uint64_t consumer) const;
        [[nodiscard]] std::optional<WsPacket> next(std::string_view principal,std::uint64_t consumer);
        [[nodiscard]] std::optional<WsPacket> next_in_epoch(std::string_view principal,
            std::uint64_t consumer,std::optional<std::uint64_t> expected);
        // Только для RPC; сначала обработать packet, затем terminal.
        [[nodiscard]] std::optional<WsRpcPoll> poll_rpc(std::string_view principal,std::uint64_t consumer);
        [[nodiscard]] bool unsubscribe(std::string_view principal,std::uint64_t consumer);
        [[nodiscard]] WsStats statistics() const;
        [[nodiscard]] WsStats statistics(WsProfiles& public_profiles) const;
        [[nodiscard]] std::vector<WsDiagnostic> diagnostics() const;
        [[nodiscard]] std::map<std::string,WsOperationStats,std::less<>> operation_statistics() const;
        void shutdown() noexcept;
    private:
        struct Impl;
        explicit WsEngine(std::unique_ptr<Impl>);
        std::unique_ptr<Impl> impl_;
    };
}
