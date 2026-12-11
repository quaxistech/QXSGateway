#include "access/command_journal.hpp"
#include "access/policy.hpp"
#include <qxs/db/sqlite.hpp>
#include <array>
#include <algorithm>
#include <charconv>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace quaxis::gateway::access {
    namespace {
        namespace db=qxs::db;
        Status status(const db::Failure& f){return f.code==db::make_error_code(db::Errc::journal_conflict)?Status::command_conflict:Status::unavailable;}
        std::int64_t now_ms(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();}
        std::expected<std::string,Status> scope_bytes(const CommandScope& scope){
            std::string ns;
            for(const auto* part:{&scope.principal,&scope.exchange,&scope.profile,&scope.account,&scope.environment,&scope.command_id}){
                if(!valid_identifier(*part))return std::unexpected(Status::invalid_request);
                ns+=std::to_string(part->size());ns.push_back(':');ns+=*part;
            }
            if(scope.environment!="live"&&scope.environment!="demo")return std::unexpected(Status::invalid_request);
            return ns;
        }
        std::expected<CommandTicket,Status> ticket(std::string_view scope,std::string_view canonical){
            if(canonical.empty()||canonical.size()>2U*1024U*1024U)return std::unexpected(Status::invalid_request);
            auto id=digest(scope),fingerprint=digest(canonical);if(!id||!fingerprint)return std::unexpected(Status::internal_error);
            return CommandTicket{std::move(*id),std::move(*fingerprint)};
        }
        // QXS::sqlite запрещает SQLITE_PRAGMA, в том числе внутренний
        // quick_check при ALTER TABLE. Переупаковка в той же транзакции
        // migrate сохраняет все старые строки, id, fingerprint и времена.
        // Версию QXS migration не меняем; QXS::Journal читает свои 5 полей.
        // staging table существует только внутри атомарной миграции.
        const std::array migrations{db::Migration{1,{
            "CREATE TABLE main.qxg_journal_migration_copy (id TEXT PRIMARY KEY NOT NULL, fingerprint TEXT NOT NULL CHECK(length(fingerprint)=64), state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3), created_ms INTEGER NOT NULL, updated_ms INTEGER NOT NULL CHECK(updated_ms>=created_ms)) STRICT",
            "INSERT INTO main.qxg_journal_migration_copy SELECT id,fingerprint,state,created_ms,updated_ms FROM main.qxs_operation_journal",
            "DROP TABLE main.qxs_operation_journal",
            "CREATE TABLE main.qxs_operation_journal (id TEXT PRIMARY KEY NOT NULL, fingerprint TEXT NOT NULL CHECK(length(fingerprint)=64), state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3), created_ms INTEGER NOT NULL, updated_ms INTEGER NOT NULL CHECK(updated_ms>=created_ms), gateway_not_sent INTEGER NOT NULL DEFAULT 0 CHECK(gateway_not_sent IN (0,1) AND (gateway_not_sent=0 OR state=3)), gateway_scope TEXT NOT NULL DEFAULT '', gateway_operation TEXT NOT NULL DEFAULT '', gateway_reconcile_ref TEXT NOT NULL DEFAULT '', gateway_revision TEXT NOT NULL DEFAULT '', gateway_uid TEXT NOT NULL DEFAULT '', gateway_master TEXT NOT NULL DEFAULT '') STRICT",
            "INSERT INTO main.qxs_operation_journal(id,fingerprint,state,created_ms,updated_ms) SELECT id,fingerprint,state,created_ms,updated_ms FROM main.qxg_journal_migration_copy",
            "DROP TABLE main.qxg_journal_migration_copy",
            "CREATE INDEX main.qxs_operation_journal_state ON qxs_operation_journal(state,id)",
            "CREATE INDEX main.qxs_gateway_journal_retention ON qxs_operation_journal(state,updated_ms,id)"}}};
    }
    std::optional<CommandScope> decode_scope(std::string_view encoded){
        CommandScope scope;
        for(auto* field:{&scope.principal,&scope.exchange,&scope.profile,&scope.account,&scope.environment,&scope.command_id}){
            const auto colon=encoded.find(':');if(colon==encoded.npos||colon==0||colon>3)return {};
            std::size_t n=0;const auto r=std::from_chars(encoded.data(),encoded.data()+colon,n);
            if(r.ec!=std::errc{}||r.ptr!=encoded.data()+colon||n==0||n>128)return {};
            encoded.remove_prefix(colon+1);if(n>encoded.size())return {};
            *field=std::string(encoded.substr(0,n));if(!valid_identifier(*field))return {};encoded.remove_prefix(n);
        }
        if(!encoded.empty()||(scope.environment!="live"&&scope.environment!="demo"))return {};
        return scope;
    }
    CommandJournal::Lock::~Lock(){if(fd>=0)::close(fd);}
    CommandJournal::~CommandJournal()=default;
    std::expected<std::unique_ptr<CommandJournal>,Status> CommandJournal::open(const std::filesystem::path& path){
        try{
            if(!path.is_absolute()||path.filename().empty())return std::unexpected(Status::config_error);
            // Single owner, включая recovery/prune. Старый inode lock не
            // удаляем: после crash ядро освобождает flock автоматически.
            const auto parent=path.parent_path();struct stat st{};
            if(::lstat(parent.c_str(),&st)!=0||!S_ISDIR(st.st_mode)||st.st_uid!=::geteuid()||(st.st_mode&0777)!=0700)return std::unexpected(Status::config_error);
            auto owner=std::make_unique<Lock>();auto lock_path=path;lock_path+=".lock";
            owner->fd=::open(lock_path.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
            if(owner->fd<0||::fstat(owner->fd,&st)!=0||!S_ISREG(st.st_mode)||st.st_uid!=::geteuid()||st.st_nlink!=1||(st.st_mode&0777)!=0600||::flock(owner->fd,LOCK_EX|LOCK_NB)!=0)return std::unexpected(Status::unavailable);
            db::SqliteOptions options;options.path=path.string();auto s=db::open_sqlite(options);if(!s)return std::unexpected(Status::unavailable);
            if(!db::Journal::initialize(*s)||!db::migrate(*s,"quaxis.gateway.journal",migrations))return std::unexpected(Status::unavailable);
            return std::unique_ptr<CommandJournal>(new CommandJournal(std::move(owner),std::move(*s)));
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<CommandState,Status> CommandJournal::read_state(const db::Operation& op,db::Control control){
        switch(op.state){
        case db::OperationState::reserved:return CommandState::unknown_outcome;
        case db::OperationState::uncertain:return active_.contains(op.id)?CommandState::pending:CommandState::unknown_outcome;
        case db::OperationState::confirmed:return CommandState::confirmed;
        case db::OperationState::rejected:{
            auto r=session_.execute("SELECT gateway_not_sent FROM main.qxs_operation_journal WHERE id=?1",{op.id},control);
            if(!r||r->values.size()!=1||r->values[0].size()!=1)return std::unexpected(Status::unavailable);
            const auto* flag=std::get_if<std::int64_t>(&r->values[0][0]);
            if(!flag||(*flag!=0&&*flag!=1))return std::unexpected(Status::unavailable);
            return *flag?CommandState::not_sent:CommandState::rejected;
        }}return std::unexpected(Status::unavailable);
    }
    std::expected<std::optional<CommandAdmission>,Status> CommandJournal::lookup(const CommandScope& scope,std::string_view canonical,db::Control control){
        try{
            auto ns=scope_bytes(scope);if(!ns)return std::unexpected(ns.error());auto t=ticket(*ns,canonical);if(!t)return std::unexpected(t.error());
            std::lock_guard lock(mutex_);auto found=db::Journal::read(session_,t->id,control);if(!found)return std::unexpected(status(found.error()));
            if(!*found)return std::optional<CommandAdmission>{};
            if((**found).fingerprint!=t->fingerprint)return std::unexpected(Status::command_conflict);
            auto s=read_state(**found,control);if(!s)return std::unexpected(s.error());
            return std::optional<CommandAdmission>{CommandAdmission{false,*s,std::move(*t)}};
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<CommandAdmission,Status> CommandJournal::begin(const CommandScope& scope,std::string_view canonical,db::Control control,std::string_view operation_id,std::string_view reconciliation_ref,std::string_view revision,std::string_view uid,std::string_view master){
        try{
            if((!operation_id.empty()&&!valid_identifier(operation_id))||(!reconciliation_ref.empty()&&(!valid_identifier(reconciliation_ref)||operation_id.empty()))||(!revision.empty()&&!valid_identifier(revision))||(!uid.empty()&&!valid_identifier(uid))||(!master.empty()&&!valid_identifier(master)))return std::unexpected(Status::invalid_request);
            auto ns=scope_bytes(scope);if(!ns)return std::unexpected(ns.error());auto t=ticket(*ns,canonical);if(!t)return std::unexpected(t.error());
            std::lock_guard lock(mutex_);
            // Durable intent + право отправки + recovery metadata: единый
            // COMMIT. При конфликте ничего не изменяем. Не существует окна
            // между reserve и записью metadata для новых команд.
            auto tx=session_.begin(control,{.sqlite_immediate=true});if(!tx)return std::unexpected(Status::unavailable);
            const auto stamp=now_ms();
            auto changed=tx->execute("INSERT INTO main.qxs_operation_journal(id,fingerprint,state,created_ms,updated_ms,gateway_scope,gateway_operation,gateway_reconcile_ref,gateway_revision,gateway_uid,gateway_master) VALUES(?1,?2,1,?3,?3,?4,?5,?6,?7,?8,?9) ON CONFLICT(id) DO NOTHING RETURNING id",
                {t->id,t->fingerprint,stamp,*ns,std::string(operation_id),std::string(reconciliation_ref),std::string(revision),std::string(uid),std::string(master)},control);
            if(!changed||changed->values.size()>1)return std::unexpected(Status::unavailable);
            const bool inserted=!changed->values.empty();
            if(!tx->commit(control))return std::unexpected(Status::unavailable);
            if(!inserted){
                auto found=db::Journal::read(session_,t->id,control);if(!found)return std::unexpected(status(found.error()));
                if(!*found)return std::unexpected(Status::unavailable);
                if((**found).fingerprint!=t->fingerprint)return std::unexpected(Status::command_conflict);
                auto state=read_state(**found,control);if(!state)return std::unexpected(state.error());
                return CommandAdmission{false,*state,std::move(*t)};
            }
            // Allocation failure после COMMIT не разрешает отправку: запись
            // остаётся uncertain и будет доступна для recovery.
            if(!active_.insert(t->id).second)return std::unexpected(Status::unavailable);
            return CommandAdmission{true,CommandState::pending,std::move(*t)};
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<CommandState,Status> CommandJournal::finish_locked(const CommandTicket& t,CommandState target,db::Control control,bool reconciliation){
        if(target!=CommandState::confirmed&&target!=CommandState::rejected&&target!=CommandState::not_sent&&target!=CommandState::unknown_outcome)return std::unexpected(Status::invalid_request);
        const bool active=active_.contains(t.id);
        if(reconciliation&&(active||(target!=CommandState::confirmed&&target!=CommandState::rejected)))return std::unexpected(Status::invalid_request);
        auto found=db::Journal::read(session_,t.id,control);if(!found){if(!reconciliation)active_.erase(t.id);return std::unexpected(status(found.error()));}
        if(!*found||(**found).fingerprint!=t.fingerprint)return std::unexpected(Status::command_conflict);
        if((**found).state!=db::OperationState::uncertain)return read_state(**found,control);
        if(!reconciliation&&!active)return std::unexpected(Status::invalid_request);
        if(target==CommandState::unknown_outcome){active_.erase(t.id);return target;}
        // При ошибке persistence больше не обещаем PENDING: операция уже
        // завершила попытку, результат восстанавливается из durable state.
        active_.erase(t.id);
        auto tx=session_.begin(control,{.sqlite_immediate=true});if(!tx)return std::unexpected(Status::unavailable);
        auto changed=tx->execute("UPDATE main.qxs_operation_journal SET state=?1,gateway_not_sent=?2,updated_ms=max(updated_ms,?3) WHERE id=?4 AND fingerprint=?5 AND state=1 RETURNING id",
            {std::int64_t(target==CommandState::confirmed?2:3),std::int64_t(target==CommandState::not_sent?1:0),now_ms(),t.id,t.fingerprint},control);
        if(!changed||changed->values.size()!=1||!tx->commit(control))return std::unexpected(Status::unavailable);
        return target;
    }
    std::expected<CommandState,Status> CommandJournal::finish(const CommandTicket& t,CommandState target,db::Control control){
        try{std::lock_guard lock(mutex_);return finish_locked(t,target,control,false);}catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<CommandState,Status> CommandJournal::reconcile(const CommandTicket& t,CommandState target,db::Control control){
        try{std::lock_guard lock(mutex_);return finish_locked(t,target,control,true);}catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<std::vector<db::Operation>,Status> CommandJournal::unresolved(std::string_view after,std::size_t count,db::Control control){
        std::lock_guard lock(mutex_);auto rows=db::Journal::uncertain(session_,after,count,control);if(!rows)return std::unexpected(status(rows.error()));return std::move(*rows);
    }
    namespace {
        constexpr std::string_view recovery_columns="id,fingerprint,state,created_ms,updated_ms,gateway_scope,gateway_operation,gateway_reconcile_ref,gateway_revision,gateway_uid,gateway_master";
        std::expected<RecoveryCommand,Status> recovery_row(const db::Row& v,const std::set<std::string,std::less<>>& active){
            if(v.size()!=11)return std::unexpected(Status::unavailable);
            const auto* id=std::get_if<std::string>(&v[0]);const auto* fp=std::get_if<std::string>(&v[1]);
            const auto* state=std::get_if<std::int64_t>(&v[2]);const auto* created=std::get_if<std::int64_t>(&v[3]);const auto* updated=std::get_if<std::int64_t>(&v[4]);
            std::array<const std::string*,6> extra{};for(std::size_t i=0;i<extra.size();++i)extra[i]=std::get_if<std::string>(&v[i+5]);
            if(!id||!fp||!state||!created||!updated||std::ranges::any_of(extra,[](auto x){return x==nullptr;})||(*state!=0&&*state!=1)||*updated<*created||!valid_identifier(*id)||fp->size()!=64)return std::unexpected(Status::unavailable);
            return RecoveryCommand{db::Operation{*id,*fp,static_cast<db::OperationState>(*state),*created,*updated},*extra[0],*extra[1],*extra[2],*extra[3],*extra[4],*extra[5],active.contains(*id)};
        }
    }
    std::expected<std::optional<RecoveryCommand>,Status> CommandJournal::recovery_item(std::string_view id,db::Control control){
        try{
            if(!valid_identifier(id))return std::unexpected(Status::invalid_request);
            std::lock_guard lock(mutex_);auto rows=session_.execute("SELECT "+std::string(recovery_columns)+" FROM main.qxs_operation_journal WHERE state IN (0,1) AND id=?1",{std::string(id)},control);
            if(!rows)return std::unexpected(status(rows.error()));
            if(rows->values.empty())return std::optional<RecoveryCommand>{};
            if(rows->values.size()!=1)return std::unexpected(Status::unavailable);
            auto item=recovery_row(rows->values[0],active_);if(!item)return std::unexpected(item.error());return std::optional<RecoveryCommand>{std::move(*item)};
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<std::vector<RecoveryCommand>,Status> CommandJournal::recovery_page(std::string_view after,std::size_t count,db::Control control){
        try{
            if((!after.empty()&&!valid_identifier(after))||count==0||count>1000)return std::unexpected(Status::invalid_request);
            std::lock_guard lock(mutex_);
            auto rows=session_.execute("SELECT "+std::string(recovery_columns)+" FROM main.qxs_operation_journal WHERE state IN (0,1) AND id>?1 ORDER BY id LIMIT ?2",{std::string(after),static_cast<std::int64_t>(count)},control);
            if(!rows)return std::unexpected(status(rows.error()));
            std::vector<RecoveryCommand> out;out.reserve(rows->values.size());
            // Legacy reserved и active включены для правильного keyset cursor.
            for(const auto& row:rows->values){auto item=recovery_row(row,active_);if(!item)return std::unexpected(item.error());out.push_back(std::move(*item));}
            return out;
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<std::size_t,Status> CommandJournal::prune_terminal(std::int64_t cutoff_ms,std::size_t count,db::Control control){
        try{
            constexpr auto retention=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::days(31)).count();
            if(cutoff_ms<0||cutoff_ms>now_ms()-retention||count==0||count>1000)return std::unexpected(Status::invalid_request);
            std::lock_guard lock(mutex_);auto tx=session_.begin(control,{.sqlite_immediate=true});if(!tx)return std::unexpected(Status::unavailable);
            auto r=tx->execute("DELETE FROM main.qxs_operation_journal WHERE id IN (SELECT id FROM main.qxs_operation_journal WHERE state IN (2,3) AND updated_ms<=?1 ORDER BY updated_ms,id LIMIT ?2) AND state IN (2,3) RETURNING id",{cutoff_ms,static_cast<std::int64_t>(count)},control);
            if(!r||!tx->commit(control))return std::unexpected(Status::unavailable);
            return r->values.size();
        }catch(...){return std::unexpected(Status::unavailable);}
    }
}
