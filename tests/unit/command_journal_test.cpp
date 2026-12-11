#include "access/command_journal.hpp"
#include <filesystem>
#include <iostream>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>
namespace ac=quaxis::gateway::access;using namespace quaxis::gateway;
int main(){
    char name[]="/tmp/qxg-journal-XXXXXX";const auto* dir=::mkdtemp(name);if(!dir)return 1;
    struct Cleanup{std::filesystem::path path;~Cleanup(){std::error_code e;std::filesystem::remove_all(path,e);}} cleanup{dir};
    const auto path=cleanup.path/"commands.sqlite";ac::CommandScope scope{"radar","bitget","uta-v3","sub","demo","cmd1"};
    const auto child=::fork();if(child<0)return 1;
    if(child==0){auto j=ac::CommandJournal::open(path);if(!j)::_exit(2);auto a=(*j)->begin(scope,"exact-wire-bytes");if(!a||!a->dispatch)::_exit(3);::_exit(0);}
    int rc=0;if(::waitpid(child,&rc,0)!=child||!WIFEXITED(rc)||WEXITSTATUS(rc)!=0)return 1;
    auto j=ac::CommandJournal::open(path);if(!j)return 1;
    auto duplicate=(*j)->begin(scope,"exact-wire-bytes");if(!duplicate||duplicate->dispatch||duplicate->state!=CommandState::unknown_outcome)return 1;
    auto conflict=(*j)->begin(scope,"other-wire-bytes");if(conflict||conflict.error()!=Status::command_conflict)return 1;
    auto unknown=(*j)->unresolved("",10);if(!unknown||unknown->size()!=1)return 1;
    auto confirmed=(*j)->finish(duplicate->ticket,CommandState::confirmed);if(!confirmed||*confirmed!=CommandState::confirmed)return 1;
    auto again=(*j)->begin(scope,"exact-wire-bytes");if(!again||again->dispatch||again->state!=CommandState::confirmed)return 1;
    scope.account="sub2";auto second=(*j)->begin(scope,"exact-wire-bytes");if(!second||!second->dispatch)return 1;
    auto rejected=(*j)->finish(second->ticket,CommandState::rejected);if(!rejected||*rejected!=CommandState::rejected)return 1;
    scope.environment="live";auto live=(*j)->begin(scope,"exact-wire-bytes");if(!live||!live->dispatch)return 1;
    auto impossible=ac::CommandJournal::open(cleanup.path/"absent"/"commands.sqlite");if(impossible)return 1;
    std::cout<<"Durable command deduplication / crash / conflict / reconciliation OK\n";return 0;
}
