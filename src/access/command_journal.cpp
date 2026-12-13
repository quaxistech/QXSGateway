#include "access/command_journal.hpp"
#include "access/digest.hpp"
#include <algorithm>
#include <qxs/db/sqlite.hpp>
#include <charconv>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace quaxis::gateway::access {
    namespace {
        namespace db = qxs::db;
        Status status(const db::Failure& f) {
            return f.code == db::make_error_code(db::Errc::journal_conflict)
                ? Status::command_conflict : Status::unavailable;
        }
        std::int64_t now_ms() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        }
        // Length-prefixed encoding: разделители внутри identifier не создают
        // неоднозначность. Формат scope оставляем прежним для stable idempotency.
        void append_field(std::string& out, std::string_view value) {
            out += std::to_string(value.size());
            out.push_back(':');
            out += value;
        }
        bool take_field(std::string_view& input, std::string& output, std::size_t limit) {
            const auto colon = input.find(':');
            if (colon == input.npos || colon == 0 || colon > 4 ||
                (colon > 1 && input.front() == '0')) return false;
            std::size_t length = 0;
            const auto result = std::from_chars(input.data(), input.data() + colon, length);
            if (result.ec != std::errc{} || result.ptr != input.data() + colon || length > limit) return false;
            input.remove_prefix(colon + 1);
            if (length > input.size()) return false;
            output.assign(input.substr(0, length));
            input.remove_prefix(length);
            return true;
        }
        std::expected<std::string, Status> scope_bytes(const CommandScope& scope) {
            std::string out;
            for (const auto* field : {&scope.principal, &scope.exchange, &scope.profile,
                &scope.account, &scope.environment, &scope.command_id}) {
                if (!valid_identifier(*field)) return std::unexpected(Status::invalid_request);
                append_field(out, *field);
            }
            if (scope.environment != "live" && scope.environment != "demo")
                return std::unexpected(Status::invalid_request);
            return out;
        }
        std::expected<CommandTicket, Status> ticket(std::string_view scope, std::string_view canonical) {
            if (canonical.empty() || canonical.size() > 2U * 1024U * 1024U)
                return std::unexpected(Status::invalid_request);
            auto id = digest(scope), fingerprint = digest(canonical);
            if (!id || !fingerprint) return std::unexpected(Status::internal_error);
            return CommandTicket{std::move(*id), std::move(*fingerprint)};
        }
        bool optional_identifier(std::string_view field) {
            return field.empty() || valid_identifier(field);
        }
        bool unresolved_state(db::OperationState state) {
            return state == db::OperationState::reserved || state == db::OperationState::uncertain;
        }
        // Metadata является прикладным контрактом Gateway, не схемой БД.
        // Никаких секретов, подписей или полного запроса. Версия формата
        // позволяет отвергать неизвестную структуру без потери intent.
        constexpr std::string_view metadata_version = "QXG1:";
        constexpr std::string_view batch_metadata_version = "QXG2:";
        std::expected<std::string, Status> encode_metadata(std::string_view scope,
            std::string_view operation, std::string_view reference, std::string_view revision,
            std::string_view uid, std::string_view master, RecoveryReferenceKind kind) {
            if (kind!=RecoveryReferenceKind::single && kind!=RecoveryReferenceKind::batch)
                return std::unexpected(Status::invalid_request);
            const bool batch=kind==RecoveryReferenceKind::batch;
            const auto limit=batch?reconciliation_reference_limit:single_reference_limit;
            if (!optional_identifier(operation) || (!reference.empty() && !valid_identifier(reference,limit)) ||
                !optional_identifier(revision) || !optional_identifier(uid) || !optional_identifier(master) ||
                (!reference.empty() && operation.empty()) ||
                (batch && (reference.empty() || operation.empty() || revision.empty() || uid.empty() || master.empty())))
                return std::unexpected(Status::invalid_request);
            // QXG1 сохраняет прежнюю семантику. QXG2 явно маркирует
            // extended reference; формат полей и SQLite schema не меняются.
            std::string out(batch?batch_metadata_version:metadata_version);
            for (const auto field : {scope, operation, reference, revision, uid, master}) append_field(out, field);
            if (out.size() > db::journal_metadata_limit) return std::unexpected(Status::invalid_request);
            return out;
        }
        std::expected<RecoveryCommand, Status> recovery_row(db::Operation op,
            const std::set<std::string, std::less<>>& active) {
            // reserve, сделанный низкоуровневым владельцем журнала без metadata,
            // виден для диагностики, но не даёт разрешения на reconciliation.
            if (!unresolved_state(op.state)) return std::unexpected(Status::unavailable);
            RecoveryCommand item{};
            item.active = active.contains(op.id);
            if (!op.metadata.empty()) {
                std::string_view bytes = op.metadata;
                const bool batch=bytes.starts_with(batch_metadata_version);
                if (!batch && !bytes.starts_with(metadata_version)) return std::unexpected(Status::unavailable);
                bytes.remove_prefix(batch?batch_metadata_version.size():metadata_version.size());
                if (!take_field(bytes, item.scope, 6U * 132U) || !decode_scope(item.scope))
                    return std::unexpected(Status::unavailable);
                for (auto* field : {&item.operation_id, &item.reconciliation_ref, &item.revision, &item.uid, &item.master}) {
                    const auto limit=field==&item.reconciliation_ref && batch?reconciliation_reference_limit:single_reference_limit;
                    if (!take_field(bytes, *field, limit) || (!field->empty()&&!valid_identifier(*field,limit)))
                        return std::unexpected(Status::unavailable);
                }
                const auto expected = digest(item.scope);
                if (!bytes.empty() || !expected || *expected != op.id ||
                    (!item.reconciliation_ref.empty() && item.operation_id.empty()) ||
                    (batch && (item.reconciliation_ref.empty() || item.operation_id.empty() ||
                        item.revision.empty() || item.uid.empty() || item.master.empty())))
                    return std::unexpected(Status::unavailable);
            }
            item.operation = std::move(op);
            return item;
        }
    }

    std::optional<CommandScope> decode_scope(std::string_view encoded) {
        CommandScope scope;
        for (auto* field : {&scope.principal, &scope.exchange, &scope.profile,
            &scope.account, &scope.environment, &scope.command_id}) {
            if (!take_field(encoded, *field, 128) || !valid_identifier(*field)) return {};
        }
        if (!encoded.empty() || (scope.environment != "live" && scope.environment != "demo")) return {};
        return scope;
    }
    CommandJournal::Lock::~Lock() { if (fd >= 0) ::close(fd); }
    CommandJournal::~CommandJournal() = default;

    std::expected<std::unique_ptr<CommandJournal>, Status> CommandJournal::open(const std::filesystem::path& path) {
        try {
            if (!path.is_absolute() || path.filename().empty()) return std::unexpected(Status::config_error);
            // flock защищает не SQLite, а право единственного Gateway owner
            // выдавать tickets. Lock inode остаётся на диске после crash.
            struct stat st{};
            if (::lstat(path.parent_path().c_str(), &st) != 0 || !S_ISDIR(st.st_mode) ||
                st.st_uid != ::geteuid() || (st.st_mode & 0777) != 0700)
                return std::unexpected(Status::config_error);
            auto owner = std::make_unique<Lock>();
            auto lock_path = path; lock_path += ".lock";
            owner->fd = ::open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (owner->fd < 0 || ::fstat(owner->fd, &st) != 0 || !S_ISREG(st.st_mode) ||
                st.st_uid != ::geteuid() || st.st_nlink != 1 || (st.st_mode & 0777) != 0600 ||
                ::flock(owner->fd, LOCK_EX | LOCK_NB) != 0) return std::unexpected(Status::unavailable);
            db::SqliteOptions options;
            options.path = path.string();
            auto session = db::open_sqlite(options);
            if (!session) return std::unexpected(Status::unavailable);
            // QXSLib v2 откажет при старой несовместимой таблице. Никаких
            // DROP/ALTER, автоматического rename, удаления или создания нового
            // журнала взамен существующего. Writes останутся заблокированными.
            if (!db::Journal::initialize(*session)) return std::unexpected(Status::unavailable);
            return std::unique_ptr<CommandJournal>(new CommandJournal(std::move(owner), std::move(*session)));
        } catch (...) { return std::unexpected(Status::unavailable); }
    }

    std::expected<CommandState, Status> CommandJournal::read_state(const db::Operation& op, db::Control) {
        switch (op.state) {
        case db::OperationState::reserved: return CommandState::unknown_outcome;
        case db::OperationState::uncertain: return active_.contains(op.id) ? CommandState::pending : CommandState::unknown_outcome;
        case db::OperationState::confirmed: return CommandState::confirmed;
        case db::OperationState::rejected: return CommandState::rejected;
        case db::OperationState::not_sent: return CommandState::not_sent;
        }
        return std::unexpected(Status::unavailable);
    }

    std::expected<std::optional<CommandAdmission>, Status> CommandJournal::lookup(
        const CommandScope& scope, std::string_view canonical, db::Control control) {
        try {
            auto ns = scope_bytes(scope); if (!ns) return std::unexpected(ns.error());
            auto t = ticket(*ns, canonical); if (!t) return std::unexpected(t.error());
            std::lock_guard lock(mutex_);
            auto found = db::Journal::read(session_, t->id, control);
            if (!found) return std::unexpected(status(found.error()));
            if (!*found) return std::optional<CommandAdmission>{};
            if ((**found).fingerprint != t->fingerprint) return std::unexpected(Status::command_conflict);
            auto state = read_state(**found, control); if (!state) return std::unexpected(state.error());
            return std::optional<CommandAdmission>{CommandAdmission{false, *state, std::move(*t)}};
        } catch (...) { return std::unexpected(Status::unavailable); }
    }

    std::expected<CommandAdmission, Status> CommandJournal::begin(const CommandScope& scope,
        std::string_view canonical, db::Control control, std::string_view operation_id,
        std::string_view reconciliation_ref, std::string_view revision, std::string_view uid, std::string_view master,
        RecoveryReferenceKind kind) {
        try {
            auto ns = scope_bytes(scope); if (!ns) return std::unexpected(ns.error());
            auto t = ticket(*ns, canonical); if (!t) return std::unexpected(t.error());
            auto metadata = encode_metadata(*ns, operation_id, reconciliation_ref, revision, uid, master, kind);
            if (!metadata) return std::unexpected(metadata.error());
            std::lock_guard lock(mutex_);
            // Native begin сравнивает также metadata. Для повторной команды
            // сохраняем исходные metadata и outcome, даже после rotation/reload.
            // Read и begin сериализованы тем же mutex и process owner lock.
            auto found = db::Journal::read(session_, t->id, control);
            if (!found) return std::unexpected(status(found.error()));
            if (*found) {
                if ((**found).fingerprint != t->fingerprint) return std::unexpected(Status::command_conflict);
                auto state = read_state(**found, control); if (!state) return std::unexpected(state.error());
                return CommandAdmission{false, *state, std::move(*t)};
            }
            auto reservation = db::Journal::begin(session_, db::Intent{t->id, t->fingerprint, std::move(*metadata)}, control);
            if (!reservation) return std::unexpected(status(reservation.error()));
            if (!reservation->inserted) {
                auto state = read_state(reservation->operation, control);
                if (!state) return std::unexpected(state.error());
                return CommandAdmission{false, *state, std::move(*t)};
            }
            // Только успешный COMMIT даёт право отправки. Если allocation
            // active_ после COMMIT не удался, остаётся uncertain, без replay.
            if (!active_.insert(t->id).second) return std::unexpected(Status::unavailable);
            return CommandAdmission{true, CommandState::pending, std::move(*t)};
        } catch (...) { return std::unexpected(Status::unavailable); }
    }

    std::expected<CommandState, Status> CommandJournal::finish_locked(const CommandTicket& t,
        CommandState target, db::Control control, bool reconciliation) {
        if (target != CommandState::confirmed && target != CommandState::rejected &&
            target != CommandState::not_sent && target != CommandState::unknown_outcome)
            return std::unexpected(Status::invalid_request);
        const bool active = active_.contains(t.id);
        if (reconciliation && (active || (target != CommandState::confirmed && target != CommandState::rejected)))
            return std::unexpected(Status::invalid_request);
        auto found = db::Journal::read(session_, t.id, control);
        if (!found) {
            if (!reconciliation) active_.erase(t.id);
            return std::unexpected(status(found.error()));
        }
        if (!*found || (**found).fingerprint != t.fingerprint) return std::unexpected(Status::command_conflict);
        if ((**found).state != db::OperationState::uncertain) return read_state(**found, control);
        if (!reconciliation && !active) return std::unexpected(Status::invalid_request);
        // Завершённая попытка больше не pending даже при отказе persistence.
        active_.erase(t.id);
        if (target == CommandState::unknown_outcome) return target;
        const auto next = target == CommandState::confirmed ? db::OperationState::confirmed :
            target == CommandState::rejected ? db::OperationState::rejected : db::OperationState::not_sent;
        auto changed = db::Journal::transition(session_, t.id, t.fingerprint,
            db::OperationState::uncertain, next, control);
        if (!changed) return std::unexpected(status(changed.error()));
        if (!*changed) return std::unexpected(Status::unavailable);
        return target;
    }
    std::expected<CommandState, Status> CommandJournal::finish(const CommandTicket& t, CommandState target, db::Control control) {
        try { std::lock_guard lock(mutex_); return finish_locked(t, target, control, false); }
        catch (...) { return std::unexpected(Status::unavailable); }
    }
    std::expected<CommandState, Status> CommandJournal::reconcile(const CommandTicket& t, CommandState target, db::Control control) {
        try { std::lock_guard lock(mutex_); return finish_locked(t, target, control, true); }
        catch (...) { return std::unexpected(Status::unavailable); }
    }
    std::expected<std::vector<db::Operation>, Status> CommandJournal::unresolved(std::string_view after,
        std::size_t count, db::Control control) {
        try {
            std::lock_guard lock(mutex_);
            auto rows = db::Journal::unresolved(session_, after, count, control);
            if (!rows) return std::unexpected(status(rows.error()));
            return std::move(*rows);
        } catch (...) { return std::unexpected(Status::unavailable); }
    }
    std::expected<std::optional<RecoveryCommand>, Status> CommandJournal::recovery_item(std::string_view id, db::Control control) {
        try {
            if (!valid_identifier(id)) return std::unexpected(Status::invalid_request);
            std::lock_guard lock(mutex_);
            auto found = db::Journal::read(session_, id, control);
            if (!found) return std::unexpected(status(found.error()));
            if (!*found || !unresolved_state((**found).state)) return std::optional<RecoveryCommand>{};
            auto item = recovery_row(std::move(**found), active_);
            if (!item) return std::unexpected(item.error());
            return std::optional<RecoveryCommand>{std::move(*item)};
        } catch (...) { return std::unexpected(Status::unavailable); }
    }
    std::expected<std::vector<RecoveryCommand>, Status> CommandJournal::recovery_page(
        std::string_view after, std::size_t count, db::Control control) {
        try {
            if ((!after.empty() && !valid_identifier(after)) || count == 0 || count > 1000)
                return std::unexpected(Status::invalid_request);
            std::lock_guard lock(mutex_);
            auto rows = db::Journal::unresolved(session_, after, count, control);
            if (!rows) return std::unexpected(status(rows.error()));
            std::vector<RecoveryCommand> out;
            out.reserve(rows->size());
            for (auto& row : *rows) {
                auto item = recovery_row(std::move(row), active_);
                if (!item) return std::unexpected(item.error());
                out.push_back(std::move(*item));
            }
            return out;
        } catch (...) { return std::unexpected(Status::unavailable); }
    }
    std::expected<std::size_t, Status> CommandJournal::prune_terminal(
        std::int64_t cutoff_ms, std::size_t count, db::Control control) {
        try {
            constexpr auto retention = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::days(31)).count();
            if (cutoff_ms < 0 || cutoff_ms > now_ms() - retention || count == 0 || count > 1000)
                return std::unexpected(Status::invalid_request);
            std::lock_guard lock(mutex_);
            auto pruned = db::Journal::prune_terminal(session_, cutoff_ms, count, control);
            if (!pruned) return std::unexpected(status(pruned.error()));
            return *pruned;
        } catch (...) { return std::unexpected(Status::unavailable); }
    }
}
