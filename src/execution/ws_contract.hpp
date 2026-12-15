#pragma once

#include "execution/ws_transport.hpp"
#include <functional>
#include <atomic>
#include <map>
#include <stop_token>

namespace quaxis::gateway::catalog { class Revision; }
namespace quaxis::gateway::execution {
    // Только statically registered adapter. JSON/SDK не могут создавать
    // этот объект, выбирать endpoint, credential, quota или classifier.
    enum class WsFrameClass { unrelated, ack, nack, snapshot, event,
        rpc_success, rpc_rejected, rpc_unknown, malformed };
    struct WsWireCommand {
        std::uint64_t token=0;
        std::string message, correlation;
        bool unsubscribe=false;
    };
    struct WsLoginRequest {
        std::uint64_t token=0;
        std::string message, correlation;
        std::chrono::milliseconds lifetime{0};
    };
    struct WsBinding;
    struct BoundWsRequest {
        std::string params, reference;
        std::vector<catalog::QuotaCharge> rates;
        bool batch=false;
    };
    struct WsOperationContract {
        OperationIdentity identity;
        bool quiet_events=false;
        // Bounded validation & wire compilation, without network or DB I/O.
        // Для session auth вызывается только после подтверждения login.
        std::function<std::expected<WsWireCommand,Status>(std::string_view,
            std::uint64_t,bool)> prepare;
        std::function<WsFrameClass(const WsWireCommand&,std::string_view,bool)> classify;
        // Функция для определения durable outcome: success RPC не всегда
        // доказывает исполнение. Only reviewed adapter supplies evidence.
        std::function<CommandState(std::string_view,bool)> evidence;
        std::function<std::expected<std::string,Status>(std::string_view,std::string_view)> reconciliation_ref;
        // Подготовка durable intent и точных общих REST/WS расходов до admission.
        std::function<std::expected<BoundWsRequest,Status>(std::string_view,const WsBinding&,std::string_view)> bind_request{};
        std::string journal_profile{};
        bool external_reconciliation=false;
        bool retain_ack=false;
    };
    using WsOperationContracts=std::map<std::string,WsOperationContract,std::less<>>;
    // Immutable binding создаёт только слой доступа после ACL. Отдельная
    // generation для auth context, stable IDs для shared REST/WS quota.
    // Ни raw key, ни token не входят в session key или diagnostics.
    // Отдельный экземпляр polling state на binding; session ID и stop_token
    // относятся к конкретной физической попытке. Poll не блокирует scheduler.
    using WsUpgradePoll=std::function<std::expected<std::optional<WsUpgradeGrant>,Status>(
        std::uint64_t,Clock::time_point,std::stop_token)>;
    struct WsBinding {
        QuotaContext quota;
        std::string principal, account_ref;
        std::uint64_t generation=0;
        std::atomic<bool> write_admitted{false};
        std::atomic<bool> wire_admitted{false};
        OperationIdentity operation;
        std::shared_ptr<const catalog::Revision> revision{};
        std::vector<catalog::QuotaCharge> command_rates{};
        // Тот же statically registered session-auth contract при sharing.
        std::shared_ptr<const void> auth_identity;
        WsUpgradePoll upgrade{};
        // Credential lifecycle side effects may leave uncertain durable intent.
        // Do not automatically start a new provisioning attempt on failure.
        bool provision_has_side_effects=false;
        // Непустой только для явно provisioned profile, проверен в access.
        std::string provisioned_endpoint{};
        std::function<bool()> authorized;
        // Проверка UID и provider permission перед присоединением канала к
        // физическому сеансу. Никакого блокирующего I/O на scheduler.
        std::function<std::expected<bool,Status>(Clock::time_point,std::stop_token)> preflight{};
        // Atomic policy check around nonblocking transport admission.
        // Callback never performs DB I/O or waits for network completion.
        std::function<bool(const std::function<bool()>&)> gate;
        // Poll-based preparation: may initiate/poll a public time request,
        // never blocks the WS scheduler. Empty optional means not ready.
        std::function<std::expected<std::optional<WsLoginRequest>,Status>(
            std::uint64_t,Clock::time_point)> login;
        std::function<WsFrameClass(const WsLoginRequest&,std::string_view,bool)> login_result;
        // Nonblocking refresh перед каждой подписываемой командой. Poll
        // связан с физическим session ID и отменяется при её закрытии.
        std::function<std::expected<bool,Status>(std::uint64_t,Clock::time_point,std::stop_token)> signing_ready{};
        std::function<std::expected<std::string,Status>(const WsWireCommand&)> sign;
    };
    [[nodiscard]] inline bool same_binding(const WsBinding& a,const WsBinding& b) noexcept {
        return a.principal==b.principal&&a.account_ref==b.account_ref&&a.generation==b.generation&&
            a.auth_identity==b.auth_identity&&a.quota.exchange==b.quota.exchange&&
            a.quota.environment==b.quota.environment&&a.quota.egress==b.quota.egress&&
            a.quota.uid==b.quota.uid&&a.quota.account==b.quota.account&&
            a.quota.credential==b.quota.credential&&a.quota.master_account==b.quota.master_account;
    }
    [[nodiscard]] inline bool same_capacity_scope(catalog::Scope scope,
        const QuotaContext& a,const QuotaContext& b) noexcept {
        if(a.exchange!=b.exchange||a.environment!=b.environment)return false;
        switch(scope){
        case catalog::Scope::ip:return !a.egress.empty()&&a.egress==b.egress;
        case catalog::Scope::connection:return !a.connection.empty()&&a.connection==b.connection;
        case catalog::Scope::uid:return !a.uid.empty()&&a.uid==b.uid;
        case catalog::Scope::account:return !a.account.empty()&&a.account==b.account;
        case catalog::Scope::api_key:return !a.credential.empty()&&a.credential==b.credential;
        case catalog::Scope::master_account:return !a.master_account.empty()&&a.master_account==b.master_account;
        }
        return false;
    }
    [[nodiscard]] inline bool valid_binding(const WsBinding& b,const OperationIdentity& id) noexcept {
        const auto environment=id.environment==Environment::live?"live":id.environment==Environment::demo?"demo":"";
        return b.operation.id==id.id&&b.operation.profile==id.profile&&b.operation.catalog_revision==id.catalog_revision&&
            b.operation.kind==id.kind&&b.operation.effect==id.effect&&b.operation.access==id.access&&
            id.environment!=Environment::unspecified&&valid_identifier(b.principal)&&valid_identifier(b.account_ref)&&b.generation>0&&
            b.quota.exchange==id.exchange&&b.quota.environment==environment&&valid_identifier(b.quota.egress)&&
            valid_identifier(b.quota.uid)&&valid_identifier(b.quota.account)&&valid_identifier(b.quota.credential)&&
            valid_identifier(b.quota.master_account)&&b.quota.connection.empty()&&b.auth_identity&&b.authorized&&
            b.gate&&(bool(b.login)==bool(b.login_result))&&(b.upgrade||b.login)&&(bool(b.sign)==bool(b.signing_ready));
    }
}
