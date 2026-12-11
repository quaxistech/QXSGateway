#include "access/command_journal.hpp"
#include <filesystem>
#include <iostream>
#include <cstdlib>
#include <qxs/db/sqlite.hpp>
#include <source_location>
#include <array>
#include <sys/wait.h>
#include <unistd.h>
namespace ac=quaxis::gateway::access;using namespace quaxis::gateway;
namespace db=qxs::db;
namespace {
    // Не assert: диагностируется и в Release/NDEBUG.
    void check(bool passed,std::string_view message,std::source_location where=std::source_location::current()){
        if(!passed){std::cerr<<where.file_name()<<':'<<where.line()<<": "<<message<<'\n';std::exit(1);}
    }
    void migration_test(const std::filesystem::path& path){
        const std::string hash(64,'a');const std::array ids{std::string(64,'1'),std::string(64,'2'),std::string(64,'3'),std::string(64,'4')};
        std::array<db::Operation,4> old{};
        {
            db::SqliteOptions options;options.path=path.string();auto s=db::open_sqlite(options);
            check(bool(s),"open original database");check(bool(db::Journal::initialize(*s)),"initialize QXS schema v1");
            for(const auto& id:ids){auto r=db::Journal::reserve(*s,id,hash);check(r&&r->inserted,"seed legacy journal");}
            for(std::size_t i=1;i<ids.size();++i){auto r=db::Journal::transition(*s,ids[i],hash,db::OperationState::reserved,db::OperationState::uncertain);check(r&&*r,"seed uncertain");}
            auto c=db::Journal::transition(*s,ids[2],hash,db::OperationState::uncertain,db::OperationState::confirmed);check(c&&*c,"seed confirmed");
            auto r=db::Journal::transition(*s,ids[3],hash,db::OperationState::uncertain,db::OperationState::rejected);check(r&&*r,"seed rejected");
            for(std::size_t i=0;i<ids.size();++i){auto row=db::Journal::read(*s,ids[i]);check(row&&bool(*row),"legacy read");old[i]=**row;}
        }
        auto j=ac::CommandJournal::open(path);check(bool(j),"migrate real QXS database under SQLite authorizer");
        auto page=(*j)->recovery_page("",1);check(page&&page->size()==1&&page->front().operation.id==ids[0],"legacy reserved visible");
        auto next=(*j)->recovery_page(ids[0],1);check(next&&next->size()==1&&next->front().operation.id==ids[1],"legacy uncertain visible by keyset");
        j->reset();j=ac::CommandJournal::open(path);check(bool(j),"migration idempotent on reopen");
        db::SqliteOptions options;options.path=path.string();auto s=db::open_sqlite(options);check(bool(s),"open migrated database");
        check(bool(db::Journal::initialize(*s)),"QXS migration checksum remains valid");
        for(std::size_t i=0;i<ids.size();++i){auto row=db::Journal::read(*s,ids[i]);check(row&&bool(*row),"legacy row retained");const auto& a=**row;const auto& b=old[i];
            check(a.id==b.id&&a.fingerprint==b.fingerprint&&a.state==b.state&&a.created_ms==b.created_ms&&a.updated_ms==b.updated_ms,"legacy fields unchanged");}
    }
}
int main(){
    char name[]="/tmp/qxg-journal-XXXXXX";const auto* dir=::mkdtemp(name);check(dir!=nullptr,"create private temp directory");
    struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code e;std::filesystem::remove_all(path,e);}} cleanup{dir};
    migration_test(cleanup.path/"migration.sqlite");
    const auto path=cleanup.path/"commands.sqlite";ac::CommandScope scope{"radar","bitget","uta-v3","sub","demo","cmd1"};
    const auto child=::fork();check(child>=0,"fork crash fixture");
    if(child==0){auto j=ac::CommandJournal::open(path);if(!j)::_exit(2);auto a=(*j)->begin(scope,"exact-wire-bytes");if(!a||!a->dispatch)::_exit(3);::_exit(0);}
    int rc=0;check(::waitpid(child,&rc,0)==child&&WIFEXITED(rc)&&WEXITSTATUS(rc)==0,"child durable intent failed");
    auto j=ac::CommandJournal::open(path);check(bool(j),"reopen crashed journal");
    auto duplicate=(*j)->begin(scope,"exact-wire-bytes");check(duplicate&&!duplicate->dispatch&&duplicate->state==CommandState::unknown_outcome,"uncertain survives crash");
    auto conflict=(*j)->begin(scope,"other-wire-bytes");check(!conflict&&conflict.error()==Status::command_conflict,"fingerprint conflict");
    auto unknown=(*j)->unresolved("",10);check(unknown&&unknown->size()==1,"one unresolved");
    auto confirmed=(*j)->reconcile(duplicate->ticket,CommandState::confirmed);check(confirmed&&*confirmed==CommandState::confirmed,"confirmed by test evidence");
    auto again=(*j)->begin(scope,"exact-wire-bytes");check(again&&!again->dispatch&&again->state==CommandState::confirmed,"confirmed duplicate");
    scope.account="sub2";auto second=(*j)->begin(scope,"exact-wire-bytes");check(second&&second->dispatch,"other subaccount independent");
    auto rejected=(*j)->finish(second->ticket,CommandState::rejected);check(rejected&&*rejected==CommandState::rejected,"rejected state");
    scope.environment="live";auto live=(*j)->begin(scope,"exact-wire-bytes");check(live&&live->dispatch,"live/demo isolation");
    auto locked=ac::CommandJournal::open(path);check(!locked,"second owner denied");
    scope.command_id="not-sent";auto ns=(*j)->begin(scope,"canonical",{},"fixture.write","external-id");check(ns&&ns->dispatch,"new not-sent ticket");
    auto pending=(*j)->lookup(scope,"canonical");check(pending&&bool(*pending)&&(**pending).state==CommandState::pending,"active pending state");
    check(!(*j)->reconcile(ns->ticket,CommandState::confirmed),"active ticket cannot reconcile");
    auto saved=(*j)->finish(ns->ticket,CommandState::not_sent);check(saved&&*saved==CommandState::not_sent,"persist NOT_SENT");
    j->reset();j=ac::CommandJournal::open(path);check(bool(j),"reopen after terminal states");
    auto previous=(*j)->begin(scope,"canonical");check(previous&&!previous->dispatch&&previous->state==CommandState::not_sent,"NOT_SENT survives restart");
    auto page=(*j)->recovery_page("",100);check(page&&page->size()==1&&!page->front().active,"recovery page after restart");
    auto by_id=(*j)->recovery_item(page->front().operation.id);check(by_id&&bool(*by_id)&&(**by_id).operation.id==page->front().operation.id,"exact recovery lookup");
    const auto decoded=ac::decode_scope(page->front().scope);check(decoded&&decoded->account=="sub2"&&decoded->environment=="live","scope metadata exact");
    check(!ac::decode_scope("999:x")&&!ac::decode_scope(page->front().scope+"trailing"),"invalid scope rejected");
    auto too_early=(*j)->prune_terminal(INT64_MAX,1);check(!too_early,"retention cutoff too early denied");
    auto impossible=ac::CommandJournal::open(cleanup.path/"absent"/"commands.sqlite");check(!impossible,"absent journal parent rejected");
    std::cout<<"Durable command deduplication / crash / conflict / reconciliation OK\n";return 0;
}
