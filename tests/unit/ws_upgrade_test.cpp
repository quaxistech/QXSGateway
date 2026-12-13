#include "execution/ws_upgrade.hpp"
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <thread>
#include <atomic>

namespace ex=quaxis::gateway::execution;
using namespace std::chrono_literals;
namespace {
    void check(bool passed,std::string_view message,std::source_location where=std::source_location::current()){
        if(!passed){std::cerr<<where.line()<<": "<<message<<'\n';std::exit(1);}
    }
}
int main(){
    const auto now=std::chrono::steady_clock::now();
    const ex::WsUpgradeGrant auth{"",{{"Authorization","Bearer fixture-token"}},now+60s};
    check(ex::valid_upgrade_grant(auth,now),"OAuth header");
    const ex::WsUpgradeGrant key{"/fixture-key_0123",{},now+60s};
    check(ex::valid_upgrade_grant(key,now),"listen key path");
    check(ex::valid_upgrade_grant({"?listenKey=fixture-key&mode=read",{},now+60s},now),"query token");
    for(auto invalid:{"https://evil.invalid/","//evil.invalid","/..","/%2e%2e","/a/b","/a?b=c","/a#x","?x=","?=x","?x=y&","?x=y&&z=a","?x=y%0a"})
        check(!ex::valid_upgrade_grant({invalid,{},now+60s},now),"unsafe suffix denied");
    for(auto invalid:{"Host","Connection","Sec-WebSocket-Key","Proxy-Authorization","Cookie","Upgrade","Content-Length","X:Invalid"})
        check(!ex::valid_upgrade_grant({"",{{invalid,"test"}},now+60s},now),"transport-owned header denied");
    check(!ex::valid_upgrade_grant({"",{{"Authorization","Bearer a\r\nX: b"}},now+60s},now),"header injection denied");
    check(!ex::valid_upgrade_grant({"",{{"Authorization","a"},{"authorization","b"}},now+60s},now),"duplicate name denied");
    check(!ex::valid_upgrade_grant({"",{{"X",std::string(4097,'x')}},now+60s},now),"header bound");
    check(!ex::valid_upgrade_grant({"",{},now+60s},now),"no authentication material");
    check(!ex::valid_upgrade_grant(auth,now+60s),"expired token");
    check(!ex::valid_upgrade_grant({"/key",{},now+500ms},now),"short TTL denied");
    check(!ex::valid_upgrade_grant({"/key",{},now+25h},now),"excessive TTL denied");
    check(ex::renewal_at(now,now+60s)==now+55s,"renew before expiry");
    check(ex::renewal_at(now,now+2s)==now+1800ms,"short TTL margin");
    check(ex::renewal_at(now,now-1s)==now,"expired renewal");
    for(bool admitted:{false,true})for(bool invoked:{false,true})for(bool side_effects:{false,true}){
        check(ex::requires_explicit_provision_recovery(admitted,invoked,side_effects)==
            (!admitted&&invoked&&side_effects),"uncertain provision reconnect gate");
    }
    // Реальные параллельные потребители одного immutable grant. Проверка
    // не меняет ни строку, ни expiration, не хранит shared mutable cache.
    std::atomic<bool> bad{false};
    std::vector<std::jthread> threads;
    for(int i=0;i<8;++i)threads.emplace_back([&]{for(int j=0;j<1000;++j)
        if(!ex::valid_upgrade_grant(auth,now)||ex::valid_upgrade_grant(auth,now+61s))bad=true;});
    threads.clear();check(!bad,"immutable grant concurrency");
    std::cout<<"Upgrade grant bounds / origin-form / expiry / concurrency OK\n";
}
