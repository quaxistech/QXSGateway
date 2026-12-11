#pragma once
#include "core/contracts.hpp"
#include <qxs/db/journal.hpp>
#include <filesystem>
#include <memory>
#include <mutex>
namespace quaxis::gateway::access {
    // Namespace не включает API key/generation. Ротация не даёт нового
    // command_id для той же команды. Имена — только проверенные identity.
    struct CommandScope {
        std::string principal,exchange,profile,account,environment,command_id;
    };
    struct CommandTicket {std::string id,fingerprint;};
    struct CommandAdmission {bool dispatch=false;CommandState state=CommandState::unknown_outcome;CommandTicket ticket;};
    class CommandJournal final {
    public:
        [[nodiscard]] static std::expected<std::unique_ptr<CommandJournal>,Status> open(const std::filesystem::path&);
        // Вход: exact canonical bytes до подписи (без secrets, timestamp и
        // signature). Возврат dispatch=true — единственное право на send.
        // Только worker thread; журнал не должен блокировать server strand.
        [[nodiscard]] std::expected<CommandAdmission,Status> begin(const CommandScope&,std::string_view canonical,qxs::db::Control={});
        // Разрешено только доказанное terminal outcome либо UNKNOWN_OUTCOME.
        // Ошибка COMMIT не является основанием для повторной отправки.
        [[nodiscard]] std::expected<CommandState,Status> finish(const CommandTicket&,CommandState,qxs::db::Control={});
        [[nodiscard]] std::expected<std::vector<qxs::db::Operation>,Status> unresolved(std::string_view after,std::size_t count,qxs::db::Control={});
    private:
        explicit CommandJournal(qxs::db::Session s):session_(std::move(s)){}
        std::mutex mutex_;qxs::db::Session session_;
    };
}
