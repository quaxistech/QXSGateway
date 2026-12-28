#pragma once
#include "access/command_journal.hpp"
#include "access/policy.hpp"
#include "execution/http_response.hpp"
#include <shared_mutex>
#include <tuple>
#include <set>
#include <span>
#include <algorithm>

namespace quaxis::gateway::access {
    // Единая policy generation. Publisher — управляющий поток; worker
    // удерживает shared lock только вокруг финальной ACL/sign/send admission,
    // не вокруг DB, ожидания upstream или сетевого callback.
    class PolicySlot final {
    public:
        static constexpr std::size_t kMaxTokenBindings=4096;
        explicit PolicySlot(std::shared_ptr<const Policy> initial);
        [[nodiscard]] std::shared_ptr<const Policy> snapshot() const;
        // Предварительная проверка не резервирует привязки до publish.
        [[nodiscard]] bool can_publish(const std::shared_ptr<const Policy>& expected,const Policy& next) const;
        [[nodiscard]] bool publish(const std::shared_ptr<const Policy>& expected,std::shared_ptr<const Policy> next);
        [[nodiscard]] bool still_authorized(const Policy& admitted,std::string_view principal,
            const OperationIdentity&,std::string_view account_ref) const;
        // Линеаризация revoke и nonblocking transport admission.
        [[nodiscard]] bool authorize_dispatch(const Policy&,std::string_view,const OperationIdentity&,
            std::string_view,const std::function<bool()>&) const;
        // Одна shared lock для основного и lifecycle grant. Credential
        // должен быть тем же, а не ключом с повышенными правами.
        [[nodiscard]] bool authorize_session_dispatch(const Policy&,std::string_view,
            const OperationIdentity&,std::span<const OperationIdentity>,std::string_view,
            const std::function<bool()>&) const;
        // Кэш доказательства принадлежности ключа: только exact immutable policy.
        [[nodiscard]] std::optional<bool> cached_claim(const Policy&,std::string_view principal,
            const OperationIdentity&,std::string_view account_ref,std::string_view permission) const;
    private:
        friend class PrivateExecutor;
        mutable std::shared_mutex mutex_;std::shared_ptr<const Policy> current_;
        using TokenBindings=std::map<std::string,std::string,std::less<>>;
        TokenBindings token_owners_;
        [[nodiscard]] bool check_bindings(const Policy&,TokenBindings* additions) const;
        using ProofKey=std::tuple<std::string,std::string,std::uint64_t>;
        struct ProofEntry {std::set<std::string,std::less<>> claims;execution::Clock::time_point expires;};
        std::map<ProofKey,ProofEntry> proofs_;
    };
    struct SigningTime {std::int64_t timestamp_ms=0;std::chrono::milliseconds uncertainty{0};};
    // Не используем wall-clock fallback при отсутствии/устаревании sample.
    // Только подтверждённый public server time, domain задан адаптером.
    class SigningClock final {
    public:
        [[nodiscard]] bool publish(const OperationIdentity&,const execution::TimeSample&);
        [[nodiscard]] std::expected<SigningTime,Status> estimate(const OperationIdentity&,std::string_view time_profile,
            std::chrono::milliseconds max_age,std::chrono::milliseconds max_uncertainty,
            execution::Clock::time_point now=execution::Clock::now()) const;
    private:
        using Key=std::tuple<std::string,Environment,std::string>;
        mutable std::mutex mutex_;std::map<Key,execution::TimeSample> samples_;
    };
    // Signer возвращает ТОЛЬКО изменяемую auth часть wire. Origin, path,
    // method, content type, identity и quota нельзя заменить результатом
    // подписи. Signer и evidence принадлежат доверенному C++ адаптеру.
    struct SignedFields {
        std::string query,body;
        std::vector<std::pair<std::string,std::string>> headers;
    };
    // Общая проверка подписанных wire fields используется и lifecycle broker.
    [[nodiscard]] bool valid_session_signed_fields(const catalog::PreparedHttp&,const SignedFields&);
    struct ReconciliationRule {
        std::string read_operation;
        // Восстановление только по сохранённому, документированному ID.
        // Никакого сохранения/восстановления торгового payload.
        std::function<std::expected<std::string,Status>(std::string_view)> parameters;
        std::function<CommandState(const execution::HttpResult&,std::string_view)> evidence;
        // Только явно проверенные прежние ревизии правила восстановления.
        std::set<std::string,std::less<>> compatible_revisions{};
        // Пакет разбивается на независимые ссылки только доверенным адаптером.
        // Все дочерние результаты должны быть доказаны; частичный успех не terminal.
        std::function<std::expected<std::vector<std::string>,Status>(std::string_view)> expand_references{};
        // Дополнительная предметная ACL на durable reference. Выполняется до
        // proof/intent/send и при восстановлении с актуальной политикой.
        std::function<bool(const Authorization&,std::string_view)> authorize_reference{};
        // RPC может делить durable namespace с эквивалентной REST операцией.
        std::string journal_profile{};
    };
    struct AccountProofRule {
        std::string read_operation,read_path,permission;
        std::function<std::expected<std::set<std::string,std::less<>>,Status>(const Account&,const Account&,const execution::HttpResult&)> validate;
    };
    struct PrivateContract {
        std::string operation,exchange,profile,revision,auth,time_profile,path;
        // Точный проверенный public REST time endpoint. Не из клиентского JSON.
        std::string time_operation;
        catalog::Method method=catalog::Method::get;
        Effect effect=Effect::unspecified;
        Environment environment=Environment::unspecified;
        std::chrono::milliseconds max_sample_age{0},max_uncertainty{0};
        std::function<std::expected<SignedFields,Status>(const catalog::PreparedHttp&,qxs::crypto::ByteView,SigningTime)> sign;
        // Опциональный documented client ID: только заранее проверенный
        // identifier, полученный из canonical request. Не произвольный RAW.
        std::function<std::expected<std::string,Status>(const catalog::PreparedHttp&,std::string_view)> reconciliation_ref;
        // Только доказанный terminal outcome конкретного API. Отсутствие
        // callback допустимо для read; для write обязательна классификация.
        std::function<CommandState(const execution::Inspected&)> evidence;
        std::optional<ReconciliationRule> reconciliation;
        // Internal lifecycle commands may only enter via the reviewed
        // session broker, never directly from external /v1/call.
        bool session_only=false;
        std::optional<AccountProofRule> binding{};
        // Доверенный адаптер может привязать stable upstream ID к scope ДО
        // durable fingerprint и подписи. Никакого изменения origin/method.
        std::function<std::expected<std::string,Status>(catalog::PreparedHttp&,const CommandScope&,std::string_view)> bind_write{};
        // SPEC 11.3: API без достоверной корреляции команды и read-back.
        // Только явно reviewed write/admin/transfer; даже валидный ACK не terminal.
        // Transfer допускается исключительно для доверенного контракта адаптера;
        // привязка получателя/области проверяется адаптером до отправки.
        // При наличии ACK RAW возвращается исходному авторизованному клиенту,
        // но не хранится в журнале. Повтор и восстановление не отправляют POST.
        // Проверка параметров, связанных с локальной областью полномочий.
        // Вызывается до proof и journal; повторная проверка перед отправкой.
        std::function<bool(const Authorization&,const catalog::PreparedHttp&)> authorize_request{};
        // Проверка связанного с запросом ответа до раскрытия RAW.
        std::function<bool(const catalog::PreparedHttp&,const execution::Inspected&)> authorize_response{};
        bool redact_unverified_response=false;
        bool external_reconciliation=false;
        std::set<std::string,std::less<>> external_compatible_revisions{};
        [[nodiscard]] bool matches(const catalog::ResolvedOperation&) const;
    };
    using PrivateContracts=std::map<std::string,PrivateContract,std::less<>>;
    struct PrivateInvocation {
        catalog::ResolvedOperation resolved;
        std::shared_ptr<const Policy> admitted;
        std::string principal,account_ref,command_id,params;
        // Дополнительные ACL проверяются атомарно вместе с identity
        // lifecycle operation. Обычные IPC вызовы оставляют список пустым.
        std::vector<OperationIdentity> session_guards{};
    };
    struct PrivateResult {
        execution::HttpResult result;
        std::optional<CommandState> command_state;
    };
    // Выполняется только bounded worker, не server/network strand. Transport
    // тот же, что у public HTTP engine; ни ключ, ни principal не создают pool.
    using TimeRefresh=std::function<std::expected<void,Status>(const PrivateContract&,qxs::ops::Control)>;
    class PrivateExecutor final {
    public:
        PrivateExecutor(PolicySlot& policies,SigningClock& clock,execution::RateLimiter& limiter,
            execution::Transport& transport,CommandJournal* journal,TimeRefresh refresh={},
            std::size_t read_retries=2,std::size_t response_limit=16U*1024U*1024U,bool control_lane=false)
            :policies_(policies),clock_(clock),limiter_(limiter),transport_(transport),journal_(journal),refresh_(std::move(refresh)),read_retries_(std::min(read_retries,std::size_t{2})),response_limit_(std::min(response_limit,std::size_t{16U*1024U*1024U})),control_lane_(control_lane){}
        [[nodiscard]] PrivateResult execute(const PrivateInvocation&,const PrivateContract&,qxs::ops::Control);
        // Никакого вызова original write. Только статический read contract,
        // актуальная ACL и доказанный terminal result.
        [[nodiscard]] std::expected<CommandState,Status> reconcile(const RecoveryCommand&,
            const catalog::MultiRevision&,const PrivateContracts&,qxs::ops::Control);
        [[nodiscard]] std::expected<CommandState,Status> reconcile_known(const RecoveryCommand&,
            const catalog::MultiRevision&,const PrivateContracts&,const OperationIdentity&,const ReconciliationRule&,qxs::ops::Control);
    private:
        PolicySlot& policies_;SigningClock& clock_;execution::RateLimiter& limiter_;
        execution::Transport& transport_;CommandJournal* journal_;TimeRefresh refresh_;
        const std::size_t read_retries_,response_limit_;
        const bool control_lane_;
        struct Retry {bool allowed=false;std::chrono::milliseconds cooldown{0};};
        struct ProofOutcome {Status status=Status::ok;unsigned http_status=0;};
        [[nodiscard]] PrivateResult execute_unchecked(const PrivateInvocation&,const PrivateContract&,qxs::ops::Control);
        [[nodiscard]] PrivateResult execute_once(const PrivateInvocation&,const PrivateContract&,
            qxs::ops::Control,Retry&,const std::function<ProofOutcome()>& prove_write={});
    };
}
