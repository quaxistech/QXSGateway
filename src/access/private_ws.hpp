#pragma once

#include "access/private_execution.hpp"
#include "core/resources.hpp"
#include <qxs/concurrency.hpp>
#include "execution/ws_engine.hpp"

namespace quaxis::gateway::access {
    // Auth contract is registered by trusted C++ code, not config or SDK.
    // Each concrete exchange supplies exact reviewed login and ACK semantics.
    // Factory не выполняет I/O. Создаёт отдельный polling state для
    // immutable credential generation. Конкретный OAuth/listen-key adapter
    // выполняет свою документированную выдачу/refresh через SessionHttp.
    // Нет generic endpoint, grant type, client ID или scope по догадке.
    struct SessionHttpReply {
        execution::WireOutcome outcome;
        ResourceBudget::Lease lease;
    };
    using SessionHttp=std::function<std::expected<std::future<SessionHttpReply>,Status>(
        std::string_view,std::string_view,qxs::ops::Control)>;
    struct SessionHttpRule {
        std::function<std::expected<SignedFields,Status>(const catalog::PreparedHttp&,qxs::crypto::ByteView)> sign;
    };
    using SessionHttpRules=std::map<std::string,SessionHttpRule,std::less<>>;
    struct SessionCommandReply {
        PrivateResult result;
        ResourceBudget::Lease lease;
    };
    // Side-effect credential operations use the existing PrivateExecutor,
    // CommandJournal and shared worker pool. No raw send escape hatch.
    using SessionCommand=std::function<std::expected<std::future<SessionCommandReply>,Status>(
        std::string_view,std::string_view,std::string_view,qxs::ops::Control)>;
    struct SessionProviderServices {SessionHttp http;SessionCommand command;};
    struct SessionCommandRuntime {
        std::shared_ptr<CommandJournal> journal{};
        std::shared_ptr<const PrivateContracts> contracts{};
        qxs::concurrency::Pool* workers=nullptr;
        TimeRefresh refresh{};
        std::shared_ptr<std::atomic<bool>> control_worker_busy{};
    };
    using SessionProvisionFactory=std::function<std::expected<execution::WsUpgradePoll,Status>(
        std::shared_ptr<const qxs::crypto::Secret>,SessionProviderServices)>;
    struct PrivateWsSessionContract {
        std::string exchange,profile,revision,time_operation,time_profile;
        Environment environment=Environment::unspecified;
        // Endpoint разрешён только статической конфигурацией адаптера,
        // если catalog profile содержит provisioned_path вместо origin.
        std::string provisioned_endpoint{};
        SessionProvisionFactory provision{};
        SessionHttpRules provision_http{};
        // Только session_only PrivateContract: clock-signed read либо credential
        // с evidence и independent read reconciliation. Не trade/transfer.
        std::set<std::string,std::less<>> provision_commands{};
        // AccountInfo proof is a reviewed read performed by the shared private worker.
        // Per-operation permission is static, not a string supplied by the SDK.
        std::string proof_read{};
        std::map<std::string,std::string,std::less<>> proof_permissions{};
        std::map<std::string,std::string,std::less<>> recovery_reads{};
        catalog::SessionAuth auth=catalog::SessionAuth::unreviewed;
        std::chrono::milliseconds max_sample_age{0},max_uncertainty{0};
        std::function<std::expected<execution::WsLoginRequest,Status>(
            qxs::crypto::ByteView,SigningTime,std::uint64_t)> login;
        std::function<execution::WsFrameClass(const execution::WsLoginRequest&,std::string_view,bool)> classify_login;
        // Optional per-message signature for session protocols requiring it.
        // May change only the wire message, not endpoint, quota or identity.
        std::function<std::expected<std::string,Status>(const OperationIdentity&,
            const execution::WsWireCommand&,qxs::crypto::ByteView,SigningTime)> sign_command;
    };
    using PrivateWsSessions=std::map<std::string,std::shared_ptr<const PrivateWsSessionContract>,std::less<>>;
    using WsReconciliations=std::map<std::string,ReconciliationRule,std::less<>>;
    [[nodiscard]] inline std::string ws_session_key(std::string_view exchange,std::string_view profile){
        return std::to_string(exchange.size())+":"+std::string(exchange)+std::to_string(profile.size())+":"+std::string(profile);
    }
    // Does not open network/DB. Captures immutable policy and credential
    // generation, with time refresh performed asynchronously via HttpEngine.
    [[nodiscard]] std::expected<std::shared_ptr<execution::WsBinding>,Status> bind_private_ws(
        std::shared_ptr<PolicySlot>,std::shared_ptr<const Policy>,std::shared_ptr<SigningClock>,
        execution::HttpEngine&,catalog::MultiRevision::Ptr,
        std::shared_ptr<const PrivateWsSessionContract>,const OperationIdentity&,
        std::string principal,std::string account_ref,
        std::shared_ptr<execution::Transport> transport={},std::shared_ptr<execution::RateLimiter> limiter={},
        ResourceBudget* resources=nullptr,std::size_t response_limit=16U*1024U*1024U,SessionCommandRuntime runtime={});
    // Only bounded worker thread. All writes go through the SAME durable
    // journal as REST; no second journal and no replay after admission.
    [[nodiscard]] PrivateResult execute_private_ws(execution::WsEngine&,CommandJournal*,
        const execution::WsOperationContract&,std::shared_ptr<execution::WsBinding>,
        std::string_view params,std::string_view command_id,qxs::ops::Control);
}
