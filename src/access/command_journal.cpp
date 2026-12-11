#include "access/command_journal.hpp"
#include "access/policy.hpp"
#include <qxs/db/journal.hpp>
#include <qxs/db/sqlite.hpp>
#include <array>
namespace quaxis::gateway::access {
    namespace {
        namespace db=qxs::db;
        Status status(const db::Failure& f){return f.code==db::make_error_code(db::Errc::journal_conflict)?Status::command_conflict:Status::unavailable;}
        CommandState state(db::OperationState s){switch(s){case db::OperationState::reserved:case db::OperationState::uncertain:return CommandState::unknown_outcome;case db::OperationState::confirmed:return CommandState::confirmed;case db::OperationState::rejected:return CommandState::rejected;}return CommandState::unknown_outcome;}
    }
    std::expected<std::unique_ptr<CommandJournal>,Status> CommandJournal::open(const std::filesystem::path& path){
        if(!path.is_absolute())return std::unexpected(Status::config_error);
        qxs::db::SqliteOptions options;options.path=path.string();auto s=qxs::db::open_sqlite(options);if(!s)return std::unexpected(Status::unavailable);
        if(!qxs::db::Journal::initialize(*s))return std::unexpected(Status::unavailable);
        return std::unique_ptr<CommandJournal>(new CommandJournal(std::move(*s)));
    }
    std::expected<CommandAdmission,Status> CommandJournal::begin(const CommandScope& scope,std::string_view canonical,qxs::db::Control control){
        try{
            std::string ns;for(const auto* part:{&scope.principal,&scope.exchange,&scope.profile,&scope.account,&scope.environment,&scope.command_id}){
                if(!valid_identifier(*part))return std::unexpected(Status::invalid_request);
                ns+=std::to_string(part->size());ns.push_back(':');ns+=*part;
            }
            if((scope.environment!="live"&&scope.environment!="demo")||canonical.empty()||canonical.size()>2U*1024U*1024U)return std::unexpected(Status::invalid_request);
            auto id=digest(ns),fingerprint=digest(canonical);if(!id||!fingerprint)return std::unexpected(Status::internal_error);
            CommandTicket t{std::move(*id),std::move(*fingerprint)};
            std::lock_guard lock(mutex_);auto reserved=db::Journal::reserve(session_,t.id,t.fingerprint,control);
            if(!reserved)return std::unexpected(status(reserved.error()));
            // Даже старый reserved после crash не выдаёт разрешения. В
            // принятой QXSLib v0.1.0 нет отдельного durable NOT_SENT; при
            // сомнении отображаем UNKNOWN_OUTCOME, никогда не replay.
            if(!reserved->inserted)return CommandAdmission{false,state(reserved->operation.state),std::move(t)};
            auto moved=db::Journal::transition(session_,t.id,t.fingerprint,db::OperationState::reserved,db::OperationState::uncertain,control);
            if(!moved||!*moved)return std::unexpected(Status::unavailable);
            return CommandAdmission{true,CommandState::pending,std::move(t)};
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    std::expected<CommandState,Status> CommandJournal::finish(const CommandTicket& t,CommandState target,qxs::db::Control control){
        if(target==CommandState::pending||target==CommandState::not_sent)return std::unexpected(Status::invalid_request);
        std::lock_guard lock(mutex_);auto found=db::Journal::read(session_,t.id,control);if(!found)return std::unexpected(status(found.error()));
        if(!*found||(**found).fingerprint!=t.fingerprint)return std::unexpected(Status::command_conflict);
        if((**found).state!=db::OperationState::uncertain)return state((**found).state);
        if(target==CommandState::unknown_outcome)return target;
        const auto terminal=target==CommandState::confirmed?db::OperationState::confirmed:db::OperationState::rejected;
        auto moved=db::Journal::transition(session_,t.id,t.fingerprint,db::OperationState::uncertain,terminal,control);
        if(!moved||!*moved)return std::unexpected(Status::unavailable);
        return target;
    }
    std::expected<std::vector<qxs::db::Operation>,Status> CommandJournal::unresolved(std::string_view after,std::size_t count,qxs::db::Control control){
        std::lock_guard lock(mutex_);auto rows=db::Journal::uncertain(session_,after,count,control);if(!rows)return std::unexpected(status(rows.error()));return std::move(*rows);
    }
}
