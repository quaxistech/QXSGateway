#include "execution/rate_limiter.hpp"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace ex=quaxis::gateway::execution;
namespace cat=quaxis::gateway::catalog;
using namespace std::chrono_literals;
namespace {
    void check(bool condition,const char* message){if(!condition){std::cerr<<message<<'\n';std::exit(1);}}
    cat::QuotaCharge charge(std::string group,cat::Scope scope,std::uint64_t max,std::uint64_t weight=1,
        std::chrono::milliseconds window=1s){return {std::move(group),scope,max,weight,window};}
    bool allowed(ex::RateLimiter& limiter,const ex::QuotaContext& context,std::span<const cat::QuotaCharge> plan,ex::Clock::time_point t){
        auto r=limiter.acquire(context,plan,t);check(r.has_value(),"rate decision");return r->admitted;
    }
}
int main(){
    const auto t=ex::Clock::now();
    ex::QuotaContext a{"bitget","live","egress","uid-a","sub-a","key-a","socket-a"};
    auto b=a;b.credential="key-b";b.connection="socket-b";
    auto c=b;c.uid="uid-c";c.account="sub-c";
    const std::vector plan{charge("ip",cat::Scope::ip,2),charge("uid",cat::Scope::uid,1),charge("key",cat::Scope::api_key,1)};
    ex::RateLimiter limiter;
    check(allowed(limiter,a,plan,t),"initial admission");
    check(!allowed(limiter,b,plan,t),"different key same uid must share quota");
    check(allowed(limiter,c,plan,t),"failed atomic reserve must not spend IP or key quota");
    check(!allowed(limiter,a,plan,t+999ms),"strict rolling window");
    check(allowed(limiter,a,plan,t+1s),"exact window boundary");
    auto wrong=plan;wrong[0].maximum=3;
    check(!limiter.acquire(a,wrong,t+1s),"limit change cannot reset history");
    auto invalid=a;invalid.uid.clear();check(!limiter.acquire(invalid,plan,t+1s),"missing scope rejected");
    check(limiter.block(a,t+10s,t+1s).has_value(),"cooldown");
    check(!allowed(limiter,c,plan,t+2s),"ban shared across accounts/keys");
    auto other=c;other.exchange="gate";
    check(allowed(limiter,other,plan,t+2s),"another exchange isolated");
    check(!limiter.acquire(a,plan,t),"clock regression rejected");
    ex::RateLimiter uid_limits;
    auto bybit=a;bybit.exchange="bybit";
    const std::vector wallet{charge("ip",cat::Scope::ip,20),charge("wallet",cat::Scope::uid,50)};
    const std::vector positions{wallet.front(),charge("positions",cat::Scope::uid,50)};
    auto request=uid_limits.reserve(bybit,wallet,t);
    check(request&&request->admitted&&uid_limits.block_uid_live(request->ticket,t+60s),"UID cooldown");
    check(uid_limits.complete(request->ticket,ex::Clock::now()).has_value(),"complete blocked request");
    check(!uid_limits.block_uid_live(request->ticket,t+90s),"stale ticket cannot extend cooldown");
    auto rotated=bybit;rotated.egress="another";rotated.credential="another-key";
    auto blocked=uid_limits.acquire(rotated,wallet,t+2s);
    check(blocked&&!blocked->admitted&&blocked->next==t+60s,"UID cooldown follows key and IP changes");
    check(allowed(uid_limits,bybit,positions,t+2s),"other endpoint unaffected");
    auto neighbor=bybit;neighbor.uid="neighbor";
    check(allowed(uid_limits,neighbor,wallet,t+2s),"other UID unaffected");
    check(allowed(uid_limits,bybit,wallet,t+60s),"UID cooldown exact boundary");
    ex::RateLimiter sockets;
    const cat::QuotaPlan spot{{charge("attempts",cat::Scope::ip,3,1,5min)},
        {{"spot",cat::Scope::ip,1,1}}};
    auto linear=spot;linear.acquire.front().group="linear";
    auto second=bybit;second.connection="second";
    auto third=bybit;third.connection="third";
    auto first_socket=sockets.reserve_connection_live(bybit,spot);
    check(first_socket&&first_socket->admitted&&sockets.complete_live(first_socket->ticket),"first handshake");
    auto full=sockets.reserve_connection_live(second,spot);
    check(full&&!full->admitted&&full->pending,"handshake completion keeps shared category slot");
    auto independent=sockets.reserve_connection_live(third,linear);
    check(independent&&independent->admitted&&sockets.complete_live(independent->ticket),"category isolation");
    check(sockets.retire_connection(bybit).has_value(),"disconnect releases spot slot");
    auto replacement=sockets.reserve_connection_live(second,spot);
    check(replacement&&replacement->admitted&&sockets.complete_live(replacement->ticket),"full slot did not spend attempt");
    check(sockets.retire_connection(second)&&sockets.retire_connection(third),"release remaining slots");
    auto attempts=sockets.reserve_connection_live(bybit,spot);
    check(attempts&&!attempts->admitted&&!attempts->pending,"attempt limit shared across categories after disconnect");
    ex::RateLimiter family;
    auto sub1=a;sub1.master_account="parent";
    auto sub2=c;sub2.master_account="parent";
    const std::vector parent_plan{charge("family",cat::Scope::master_account,1)};
    check(allowed(family,sub1,parent_plan,t),"master account budget");
    check(!allowed(family,sub2,parent_plan,t),"subaccounts share documented parent quota");
    sub2.master_account="another-parent";
    check(allowed(family,sub2,parent_plan,t),"unrelated parent independent");
    const std::vector single{charge("network",cat::Scope::ip,1)};
    ex::RateLimiter external;
    auto gate=std::make_shared<ex::QuotaWake>();
    auto active=external.reserve_live(a,single);
    auto waiting=external.reserve_live(b,single,gate);
    check(active&&active->admitted&&waiting&&waiting->pending&&!waiting->admitted,"shared pending ticket");
    check(external.complete_live(active->ticket)&&gate->wait(ex::Clock::now()),"external completion wakes dispatcher");
    check(!gate->wait(ex::Clock::now()),"quota wake consumed exactly once");
    ex::RateLimiter pending;
    auto held=pending.reserve(a,single,t);check(held&&held->admitted&&held->ticket,"reservation ticket");
    auto denied=pending.reserve(a,single,t+5s);check(denied&&!denied->admitted&&denied->pending,"active DNS/TLS reservation never expires");
    check(pending.complete(held->ticket,t+5s).has_value(),"completion commits window");
    check(!pending.complete(held->ticket,t+5s),"duplicate completion denied");
    check(!allowed(pending,b,single,t+5999ms),"completion starts full window");
    check(allowed(pending,b,single,t+6s),"window completed");
    ex::RateLimiter bounded(1,1);
    check(allowed(bounded,a,single,t),"bounded initial");
    check(!bounded.acquire(other,single,t),"bucket cap fail closed");
    ex::RateLimiter parallel;
    const std::vector shared{charge("shared",cat::Scope::ip,8)};
    std::atomic<int> admitted=0;
    std::vector<std::jthread> threads;
    for(int i=0;i<32;++i)threads.emplace_back([&]{auto r=parallel.acquire(a,shared,t);if(r&&r->admitted)++admitted;});
    threads.clear();check(admitted.load()==8,"atomic concurrent quota");
    ex::RateLimiter live;
    const std::vector mixed{charge("ip-shared",cat::Scope::ip,32,1,1h),charge("conn",cat::Scope::connection,32,1,1h)};
    std::atomic<int> completed=0,errors=0;
    for(int i=0;i<32;++i)threads.emplace_back([&]{auto r=live.reserve_live(a,mixed);if(!r||!r->admitted||!live.complete_live(r->ticket)){++errors;return;}++completed;});
    threads.clear();check(completed.load()==32&&errors.load()==0,"live clock taken under mutex");
    check(live.retire_connection(a).has_value(),"retire stopped physical connection");
    auto still_blocked=live.reserve_live(b,mixed);check(still_blocked&&!still_blocked->admitted,"retire does not reset IP budget");
    ex::RateLimiter live_pending;
    auto active_ticket=live_pending.reserve_live(a,mixed);check(active_ticket&&active_ticket->admitted,"active connection ticket");
    check(!live_pending.retire_connection(a),"cannot retire in-flight ticket");
    check(live_pending.complete_live(active_ticket->ticket).has_value()&&live_pending.retire_connection(a).has_value(),"retire after completion");
    // Scope::ip connection lease must also block retire until connect ticket completes.
    ex::RateLimiter ip_sockets;
    cat::QuotaPlan ip_plan;
    ip_plan.rates={charge("bybit.ws.connect",cat::Scope::ip,500,1,5min)};
    ip_plan.acquire={cat::CapacityClaim{"bybit.ws.spot.connections",cat::Scope::ip,1000,1}};
    auto ip_first_socket=ip_sockets.reserve_connection_live(a,ip_plan);
    check(ip_first_socket&&ip_first_socket->admitted&&ip_first_socket->ticket,"IP connection lease admitted");
    check(!ip_sockets.retire_connection(a),"cannot retire connection lease before connect ticket completion");
    check(ip_sockets.complete_live(ip_first_socket->ticket).has_value()&&ip_sockets.retire_connection(a).has_value(),"retire IP connection lease after completion");
    ex::RateLimiter bans;
    check(bans.block(a,t+10s,t).has_value(),"soft cooldown");
    auto soft_ban=bans.banned_until(a,t+1s);check(soft_ban&&!*soft_ban,"soft 429 cooldown is not hard IP ban");
    check(bans.ban(a,t+20s,t+1s).has_value(),"hard IP ban");
    auto hard_ban=bans.banned_until(a,t+2s);check(hard_ban&&*hard_ban&&**hard_ban==t+20s,"hard ban reported");
    // Soft block must not silently extend hard IP ban duration.
    check(bans.block(a,t+30s,t+2s).has_value(),"soft block extends cooldown separately from hard ban");
    hard_ban=bans.banned_until(a,t+3s);check(hard_ban&&*hard_ban&&**hard_ban==t+20s,"hard ban unchanged by soft block");
    auto other_ban=bans.banned_until(other,t+3s);check(other_ban&&!*other_ban,"ban isolated per exchange");
    auto expired_hard=bans.banned_until(a,t+20s);check(expired_hard&&!*expired_hard,"hard ban expires at its own deadline");
    check(!allowed(bans,a,single,t+25s),"soft cooldown still blocks requests past hard ban expiry");
    check(allowed(bans,a,single,t+30s),"soft cooldown expires at boundary");
    // register_ban_wake enforces max_buckets_ bound.
    ex::RateLimiter tiny_wakes(1,1);
    auto w1=std::make_shared<ex::QuotaWake>(),w2=std::make_shared<ex::QuotaWake>();
    check(tiny_wakes.register_ban_wake(w1).has_value(),"first ban wake accepted");
    check(!tiny_wakes.register_ban_wake(w2),"second ban wake rejected when full");
    std::cout<<"rate limiter tests passed\n";
}
