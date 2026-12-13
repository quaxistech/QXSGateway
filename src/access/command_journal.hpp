#pragma once
#include "core/contracts.hpp"
#include <qxs/db/journal.hpp>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>

namespace quaxis::gateway::access {
    // Bounded metadata: до 20 дочерних ссылок, без payload/ключей.
    inline constexpr std::size_t single_reference_limit=128U;
    inline constexpr std::size_t reconciliation_reference_limit=4096U;
    // Расширенный формат разрешает только доверенный адаптер с правилом
    // разложения пакета. Обычный identifier сохраняет предел 128 bytes.
    enum class RecoveryReferenceKind { single, batch };
    // Не включает credential_id/generation: смена ключа не создаёт новое
    // пространство idempotency. account — стабильный внутренний account ID.
    struct CommandScope {
        std::string principal,exchange,profile,account,environment,command_id;
    };
    struct CommandTicket {std::string id,fingerprint;};
    struct CommandAdmission {bool dispatch=false;CommandState state=CommandState::unknown_outcome;CommandTicket ticket;};
    // Только идентификаторы; никакого raw payload, ключа или подписи.
    struct RecoveryCommand {
        qxs::db::Operation operation;
        std::string scope,operation_id,reconciliation_ref,revision,uid,master;
        bool active=false;
    };
    [[nodiscard]] std::optional<CommandScope> decode_scope(std::string_view);
    class CommandJournal final {
    public:
        [[nodiscard]] static std::expected<std::unique_ptr<CommandJournal>,Status> open(const std::filesystem::path&);
        ~CommandJournal();
        // Чтение существующего intent без reservation и без расхода квоты.
        [[nodiscard]] std::expected<std::optional<CommandAdmission>,Status> lookup(const CommandScope&,std::string_view canonical,qxs::db::Control={});
        // Только worker thread. true — единственное право на send. Дополнительная
        // metadata хранится в той же записи QXS::journal, до разрешения send.
        [[nodiscard]] std::expected<CommandAdmission,Status> begin(const CommandScope&,std::string_view canonical,qxs::db::Control={},
            std::string_view operation_id={},std::string_view reconciliation_ref={},std::string_view revision={},
            std::string_view uid={},std::string_view master={},
            RecoveryReferenceKind kind=RecoveryReferenceKind::single);
        // NOT_SENT только для активного ticket и доказанного отсутствия send.
        // UNKNOWN_OUTCOME оставляет durable intent для последующей сверки.
        [[nodiscard]] std::expected<CommandState,Status> finish(const CommandTicket&,CommandState,qxs::db::Control={});
        [[nodiscard]] std::expected<std::vector<qxs::db::Operation>,Status> unresolved(std::string_view after,std::size_t count,qxs::db::Control={});
        [[nodiscard]] std::expected<std::optional<RecoveryCommand>,Status> recovery_item(std::string_view id,qxs::db::Control={});
        [[nodiscard]] std::expected<std::vector<RecoveryCommand>,Status> recovery_page(std::string_view after,std::size_t count,qxs::db::Control={});
        // Только подтверждённое адаптером terminal evidence. Не допускает
        // reconciliation активного ticket, NOT_SENT или изменения terminal.
        [[nodiscard]] std::expected<CommandState,Status> reconcile(const CommandTicket&,CommandState,qxs::db::Control={});
        // Явная административная операция; не удаляет незавершённые intents.
        [[nodiscard]] std::expected<std::size_t,Status> prune_terminal(std::int64_t cutoff_ms,std::size_t count,qxs::db::Control={});
    private:
        struct Lock {int fd=-1;~Lock();};
        CommandJournal(std::unique_ptr<Lock> l,qxs::db::Session s):owner_(std::move(l)),session_(std::move(s)){}
        [[nodiscard]] std::expected<CommandState,Status> read_state(const qxs::db::Operation&,qxs::db::Control);
        [[nodiscard]] std::expected<CommandState,Status> finish_locked(const CommandTicket&,CommandState,qxs::db::Control,bool reconciliation);
        std::mutex mutex_;std::unique_ptr<Lock> owner_;qxs::db::Session session_;
        std::set<std::string,std::less<>> active_;
    };
}
