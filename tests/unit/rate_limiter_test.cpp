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
    ex::RateLimiter family;
    auto sub1=a;sub1.master_account="parent";
    auto sub2=c;sub2.master_account="parent";
    const std::vector parent_plan{charge("family",cat::Scope::master_account,1)};
    check(allowed(family,sub1,parent_plan,t),"master account budget");
    check(!allowed(family,sub2,parent_plan,t),"subaccounts share documented parent quota");
    sub2.master_account="another-parent";
    check(allowed(family,sub2,parent_plan,t),"unrelated parent independent");
    ex::RateLimiter pending;
    const std::vector single{charge("network",cat::Scope::ip,1)};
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
    std::cout<<"rate limiter tests passed\n";
}
