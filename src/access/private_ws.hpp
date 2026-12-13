#pragma once

#include "access/private_execution.hpp"
#include "execution/ws_engine.hpp"

namespace quaxis::gateway::access {
    // Auth contract is registered by trusted C++ code, not config or SDK.
    // Each concrete exchange supplies exact reviewed login and ACK semantics.
    struct PrivateWsSessionContract {
        std::string exchange,profile,revision,time_operation,time_profile;
        Environment environment=Environment::unspecified;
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
    [[nodiscard]] std::string ws_session_key(std::string_view exchange,std::string_view profile);
    // Does not open network/DB. Captures immutable policy and credential
    // generation, with time refresh performed asynchronously via HttpEngine.
    [[nodiscard]] std::expected<std::shared_ptr<execution::WsBinding>,Status> bind_private_ws(
        std::shared_ptr<PolicySlot>,std::shared_ptr<const Policy>,std::shared_ptr<SigningClock>,
        execution::HttpEngine&,catalog::MultiRevision::Ptr,
        std::shared_ptr<const PrivateWsSessionContract>,const OperationIdentity&,
        std::string principal,std::string account_ref);
    // Only bounded worker thread. All writes go through the SAME durable
    // journal as REST; no second journal and no replay after admission.
    [[nodiscard]] PrivateResult execute_private_ws(execution::WsEngine&,CommandJournal*,
        const execution::WsOperationContract&,std::shared_ptr<execution::WsBinding>,
        std::string_view params,std::string_view command_id,qxs::ops::Control);
}
