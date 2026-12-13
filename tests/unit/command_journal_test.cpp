#include "access/command_journal.hpp"
#include <filesystem>
#include <iostream>
#include <cstdlib>
#include <qxs/db/sqlite.hpp>
#include <source_location>
#include <array>
#include <barrier>
#include <atomic>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>
namespace ac=quaxis::gateway::access;using namespace quaxis::gateway;
namespace db=qxs::db;
namespace {
    void check(bool passed,std::string_view message,std::source_location where=std::source_location::current()){
        if(!passed){std::cerr<<where.file_name()<<':'<<where.line()<<": "<<message<<'\n';std::exit(1);}
    }
    void legacy_refusal_test(const std::filesystem::path& path,bool gateway_schema){
        // Только fixture создаёт настоящую старую схему v1. Production
        // код не имеет SQL для внутренних таблиц QXSLib. Включаем запись
        // uncertain, чтобы тест доказал отсутствие destructive migration.
        const std::string id(64,'1'),hash(64,'a');
        const std::array migrations{db::Migration{1,{
            "CREATE TABLE main.qxs_operation_journal (id TEXT PRIMARY KEY NOT NULL, fingerprint TEXT NOT NULL CHECK(length(fingerprint)=64), state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3), created_ms INTEGER NOT NULL, updated_ms INTEGER NOT NULL CHECK(updated_ms>=created_ms)) STRICT",
            "CREATE INDEX main.qxs_operation_journal_state ON qxs_operation_journal(state,id)"}}};
        const std::array gateway_migrations{db::Migration{1,{
            "CREATE TABLE main.qxg_journal_migration_copy (id TEXT PRIMARY KEY NOT NULL, fingerprint TEXT NOT NULL CHECK(length(fingerprint)=64), state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3), created_ms INTEGER NOT NULL, updated_ms INTEGER NOT NULL CHECK(updated_ms>=created_ms)) STRICT",
            "INSERT INTO main.qxg_journal_migration_copy SELECT id,fingerprint,state,created_ms,updated_ms FROM main.qxs_operation_journal",
            "DROP TABLE main.qxs_operation_journal",
            "CREATE TABLE main.qxs_operation_journal (id TEXT PRIMARY KEY NOT NULL, fingerprint TEXT NOT NULL CHECK(length(fingerprint)=64), state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3), created_ms INTEGER NOT NULL, updated_ms INTEGER NOT NULL CHECK(updated_ms>=created_ms), gateway_not_sent INTEGER NOT NULL DEFAULT 0 CHECK(gateway_not_sent IN (0,1) AND (gateway_not_sent=0 OR state=3)), gateway_scope TEXT NOT NULL DEFAULT '', gateway_operation TEXT NOT NULL DEFAULT '', gateway_reconcile_ref TEXT NOT NULL DEFAULT '', gateway_revision TEXT NOT NULL DEFAULT '', gateway_uid TEXT NOT NULL DEFAULT '', gateway_master TEXT NOT NULL DEFAULT '') STRICT",
            "INSERT INTO main.qxs_operation_journal(id,fingerprint,state,created_ms,updated_ms) SELECT id,fingerprint,state,created_ms,updated_ms FROM main.qxg_journal_migration_copy",
            "DROP TABLE main.qxg_journal_migration_copy",
            "CREATE INDEX main.qxs_operation_journal_state ON qxs_operation_journal(state,id)",
            "CREATE INDEX main.qxs_gateway_journal_retention ON qxs_operation_journal(state,updated_ms,id)"}}};
        const std::string select="SELECT * FROM main.qxs_operation_journal ORDER BY id";
        std::vector<db::Row> original;
        {
            db::SqliteOptions options;options.path=path.string();auto s=db::open_sqlite(options);
            check(bool(s),"open original database");
            check(bool(db::migrate(*s,"qxslib.operation_journal",migrations)),"initialize real v1 schema");
            check(bool(s->execute("INSERT INTO main.qxs_operation_journal VALUES(?1,?2,1,1,2)",{id,hash})),"legacy uncertain");
            if(gateway_schema){
                check(bool(db::migrate(*s,"quaxis.gateway.journal",gateway_migrations)),"initialize historical Gateway extension");
                check(bool(s->execute("UPDATE main.qxs_operation_journal SET gateway_operation='fixture.write',gateway_reconcile_ref='order-1',gateway_scope='scope',gateway_revision='r1',gateway_uid='uid',gateway_master='master' WHERE id=?1",{id})),"legacy metadata");
            }
            auto rows=s->execute(select);check(rows&&rows->values.size()==1,"read v1 before upgrade");
            // Переносим владение снимком строк: после выхода из блока
            // Rows больше не используется. Обмен буферов vector не вызывает
            // копирующее присваивание элементов db::Value (std::variant),
            // на котором GCC 15 при -O3 выдал -Wfree-nonheap-object.
            // Сами строки и последующее полное сравнение не изменяются.
            original.swap(rows->values);
        }
        auto j=ac::CommandJournal::open(path);
        check(!j&&j.error()==Status::unavailable,"incompatible schema must fail closed");
        check(!ac::CommandJournal::open(path),"no destructive automatic retry");
        db::SqliteOptions options;options.path=path.string();auto s=db::open_sqlite(options);
        check(bool(s),"open preserved old database");
        auto rows=s->execute(select);check(rows&&rows->values==original,"all old row bytes unchanged");
    }
    void native_reserved_test(const std::filesystem::path& path){
        const std::string hash(64,'a');const std::array ids{std::string(64,'1'),std::string(64,'2'),std::string(64,'3'),std::string(64,'4')};
        {
            db::SqliteOptions options;options.path=path.string();auto s=db::open_sqlite(options);
            check(bool(s)&&bool(db::Journal::initialize(*s)),"native journal");
            for(const auto& id:ids){auto r=db::Journal::reserve(*s,db::Intent{id,hash,{}});check(r&&r->inserted,"reserve native");}
            for(std::size_t i=1;i<ids.size();++i){auto r=db::Journal::transition(*s,ids[i],hash,db::OperationState::reserved,db::OperationState::uncertain);check(r&&*r,"seed uncertain");}
            auto c=db::Journal::transition(*s,ids[2],hash,db::OperationState::uncertain,db::OperationState::confirmed);check(c&&*c,"seed confirmed");
            auto r=db::Journal::transition(*s,ids[3],hash,db::OperationState::uncertain,db::OperationState::rejected);check(r&&*r,"seed rejected");
        }
        auto j=ac::CommandJournal::open(path);check(bool(j),"native reopen");
        auto page=(*j)->recovery_page("",1);check(page&&page->size()==1&&page->front().operation.id==ids[0],"reserved keyset visible");
        auto next=(*j)->recovery_page(ids[0],1);check(next&&next->size()==1&&next->front().operation.id==ids[1],"uncertain keyset visible");
        check(!(*j)->reconcile({ids[0],hash},CommandState::not_sent),"no operator not_sent");
        auto list=(*j)->unresolved("",100);check(list&&list->size()==2,"all unresolved incl reserved");
    }
    void race_test(const std::filesystem::path& path){
        auto j=ac::CommandJournal::open(path);check(bool(j),"open concurrent journal");
        ac::CommandScope scope{"radar","bitget","uta-v3","sub","demo","race"};
        constexpr std::size_t threads=8;std::barrier start(static_cast<std::ptrdiff_t>(threads));
        std::atomic<unsigned> winners=0,duplicates=0,errors=0;
        std::array<std::jthread,threads> workers;
        for(auto& worker:workers)worker=std::jthread([&]{start.arrive_and_wait();auto r=(*j)->begin(scope,"canonical",{},"fixture.write","external-id","r1","uid","master");
            if(!r)++errors;else if(r->dispatch)++winners;else if(r->state==CommandState::pending)++duplicates;else ++errors;});
        for(auto& worker:workers)worker.join();
        check(winners==1&&duplicates==threads-1&&errors==0,"one durable execution owner");
        auto row=(*j)->lookup(scope,"canonical");check(row&&*row,"lookup race");
        auto done=(*j)->finish((**row).ticket,CommandState::unknown_outcome);check(done&&*done==CommandState::unknown_outcome,"release uncertain owner");
        auto duplicate=(*j)->begin(scope,"canonical",{},"fixture.write","changed-id","r2","uid","master");
        check(duplicate&&!duplicate->dispatch&&duplicate->state==CommandState::unknown_outcome,"metadata change never replays");
        auto item=(*j)->recovery_item(duplicate->ticket.id);check(item&&*item&&(**item).revision=="r1"&&(**item).reconciliation_ref=="external-id","original metadata retained");
    }
}
int main(){
    char name[]="/tmp/qxg-journal-XXXXXX";const auto* dir=::mkdtemp(name);check(dir!=nullptr,"create private temp directory");
    struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code e;std::filesystem::remove_all(path,e);}} cleanup{dir};
    legacy_refusal_test(cleanup.path/"legacy.sqlite",false);
    legacy_refusal_test(cleanup.path/"legacy-gateway.sqlite",true);
    native_reserved_test(cleanup.path/"native.sqlite");
    race_test(cleanup.path/"race.sqlite");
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
    // Cancellation before durable COMMIT cannot issue a ticket. The same
    // command can be admitted later only if no intent ever existed.
    scope.command_id="cancel-before-intent";std::stop_source cancel;cancel.request_stop();
    auto denied=(*j)->begin(scope,"canonical",{db::Control::Clock::now()+std::chrono::seconds(2),cancel.get_token()});
    check(!denied,"canceled journal admission");
    auto missing=(*j)->lookup(scope,"canonical");check(missing&&!(*missing),"no canceled intent");
    auto admitted_after=(*j)->begin(scope,"canonical");check(admitted_after&&admitted_after->dispatch,"fresh intent after cancellation");
    auto finished_after=(*j)->finish(admitted_after->ticket,CommandState::not_sent);check(finished_after&&*finished_after==CommandState::not_sent,"finish fresh intent");
    scope.command_id="metadata-limit";
    auto oversize=(*j)->begin(scope,"canonical",{},"fixture.write",std::string(129,'x'));check(!oversize,"invalid metadata rejected");
    // Старый предел сохраняется; расширение включается только явно.
    check(!oversize&&oversize.error()==Status::invalid_request,"single reference rejects 129 bytes");
    const std::string single_ref(ac::single_reference_limit,'x');
    auto single=(*j)->begin(scope,"canonical",{},"fixture.write",single_ref,"r13","uid","master");
    check(single&&single->dispatch,"single reference accepts 128 bytes");
    check(bool((*j)->finish(single->ticket,CommandState::unknown_outcome)),"persist single");
    scope.command_id="batch-metadata-limit";
    const auto kind=ac::RecoveryReferenceKind::batch;
    const std::string batch_ref(ac::reconciliation_reference_limit,'b');
    auto too_long=(*j)->begin(scope,"canonical",{},"fixture.batch",batch_ref+"x","r13","uid","master",kind);
    check(!too_long&&too_long.error()==Status::invalid_request,"batch rejects 4097 bytes");
    auto invalid=(*j)->begin(scope,"canonical",{},"fixture.batch","invalid/reference","r13","uid","master",kind);
    check(!invalid&&invalid.error()==Status::invalid_request,"batch rejects invalid bytes");
    auto incomplete=(*j)->begin(scope,"canonical",{},"fixture.batch",batch_ref,"r13","uid","",kind);
    check(!incomplete&&incomplete.error()==Status::invalid_request,"batch requires complete binding metadata");
    auto empty=(*j)->begin(scope,"canonical",{},"fixture.batch","","r13","uid","master",kind);
    check(!empty&&empty.error()==Status::invalid_request,"batch requires reference");
    auto missing_batch=(*j)->lookup(scope,"canonical");check(missing_batch&&!(*missing_batch),"invalid metadata leaves no intent");
    auto batch=(*j)->begin(scope,"canonical",{},"fixture.batch",batch_ref,"r13","uid","master",kind);
    check(batch&&batch->dispatch,"batch accepts 4096 bytes");
    check(bool((*j)->finish(batch->ticket,CommandState::unknown_outcome)),"persist batch");
    j->reset();j=ac::CommandJournal::open(path);check(bool(j),"reopen mixed metadata journal");
    auto single_row=(*j)->recovery_item(single->ticket.id);
    check(single_row&&*single_row&&(**single_row).reconciliation_ref==single_ref&&(**single_row).operation.metadata.starts_with("QXG1:"),"QXG1 original bound survives restart");
    auto batch_row=(*j)->recovery_item(batch->ticket.id);
    check(batch_row&&*batch_row&&(**batch_row).reconciliation_ref==batch_ref&&(**batch_row).operation.metadata.starts_with("QXG2:"),"QXG2 extended bound survives restart");
    auto batch_again=(*j)->begin(scope,"canonical",{},"fixture.batch",batch_ref,"r13","uid","master",kind);
    check(batch_again&&!batch_again->dispatch&&batch_again->state==CommandState::unknown_outcome,"batch duplicate not dispatched after restart");
    auto too_early=(*j)->prune_terminal(INT64_MAX,1);check(!too_early,"retention cutoff too early denied");
    auto impossible=ac::CommandJournal::open(cleanup.path/"absent"/"commands.sqlite");check(!impossible,"absent journal parent rejected");
    std::cout<<"Native durable command journal / deduplication / crash / conflict / reconciliation OK\n";return 0;
}
