#include <quaxis/gateway/catalog.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
    namespace cat=quaxis::gateway::catalog;
    namespace bj=boost::json;
    using namespace std::chrono_literals;
    void check(bool value,const char* why) {if(!value) throw std::runtime_error(why);}
    void definitions() {
        cat::QuotaDefinitions d;
        const cat::QuotaCharge q{"local.test.weight",cat::Scope::ip,100,1,1s};
        check(d.add(q).has_value(),"first group");
        auto x=q;x.weight=2;check(d.add(x).has_value(),"same group different charge");
        x.maximum=200;check(!d.add(x),"conflicting same window");
        x.window=60s;check(d.add(x).has_value(),"independent window");
        check(!d.add(cat::CapacityClaim{q.group,q.scope,10,1}),"rate and capacity collision");
        x.weight=0;check(!d.add(x),"zero charge");
        x=q;x.window=0ms;check(!d.add(x),"zero window");
        const cat::ProtocolQuotaRule rule{cat::QuotaAction::subscribe,{{q},{{"channels",cat::Scope::connection,40,1}}},"https://example.invalid/test"};
        const std::vector rules{rule};
        check(d.add(rules).has_value(),"valid action");
        check(cat::quota_plan(rules,cat::QuotaAction::subscribe)->acquire.size()==1,"capacity lease plan");
        check(!cat::quota_plan(rules,cat::QuotaAction::login),"unsupported action");
        const std::vector duplicate{rule,rule};check(!d.add(duplicate),"duplicate action");
        auto malformed=rule;malformed.plan.rates.push_back(q);
        check(!d.add(std::span(&malformed,1)),"duplicate group/window in action");
        malformed=rule;malformed.action=cat::QuotaAction::unsubscribe;
        check(!d.add(std::span(&malformed,1)),"unsubscribe cannot acquire lease");
    }
    void verify(const std::filesystem::path& root) {
        auto registry=quaxis::gateway::exchanges::builtin_registry();check(registry.has_value(),"registry");
        // Меняем доверенную WS policy, сохраняя внутреннюю согласованность
        // connect/RPC. Отклонить кандидат должен именно общий REST+WS registry.
        const auto* bn_adapter=registry->find("binance");check(bn_adapter!=nullptr,"binance trust");
        auto conflict=bn_adapter->trust;
        auto& rules=conflict.protocol_trust.profiles.at("spot-ws-rpc-public").quotas;
        for(auto& rule:rules)for(auto& charge:rule.plan.rates)
            if(charge.group=="local.binance.spot.request-weight"&&charge.window==1s)charge.maximum=101;
        check(!cat::Revision::load(root/"binance",conflict),"REST/RPC conflicting quota rejected by loader");
        cat::MultiStore store(std::move(*registry));auto loaded=store.initialize(root);check(loaded.has_value(),"load");
        const auto snapshot=*loaded;
        const auto revision=snapshot->exchange("binance");check(static_cast<bool>(revision),"binance");
        const auto http=cat::prepare_public_http(*revision,"binance.spot.market.time","{}");check(http.has_value(),"public HTTP");
        const auto rpc=cat::prepare_rpc(revision->protocols(),"binance.spot.ws.time",bj::object{},17);check(rpc.has_value(),"public RPC");
        check(rpc->quota.rates.size()==2,"RPC shared windows");
        const auto connect=cat::quota_plan(rpc->profile.quotas,cat::QuotaAction::connect);check(connect.has_value(),"connect plan");
        for(const auto& charge:rpc->quota.rates) {
            check(charge.weight==1&&charge.local_policy(),"RPC weight");
            check(std::ranges::find(http->charges,charge)!=http->charges.end(),"same REST/RPC budget");
            auto connection=charge;connection.weight=2;
            check(std::ranges::find(connect->rates,connection)!=connect->rates.end(),"connection weight");
        }
        const auto bg=snapshot->exchange("bitget");check(static_cast<bool>(bg),"bitget");
        const auto sub=cat::prepare_stream(bg->protocols(),"bitget.uta.ws.ticker",bj::object{{"symbol","BTCUSDT"}},cat::StreamCommand::subscribe,{17,1700000000});
        check(sub.has_value()&&sub->quota.rates.size()==2&&sub->quota.acquire.size()==2,"subscribe quota and capacity");
        const auto unsub=cat::prepare_stream(bg->protocols(),"bitget.uta.ws.ticker",bj::object{{"symbol","BTCUSDT"}},cat::StreamCommand::unsubscribe,{18,1700000000});
        check(unsub.has_value()&&unsub->quota.acquire.empty(),"unsubscribe holds lease until ack");
        const auto* private_profile=bg->protocols().profile("uta-ws-private");
        check(private_profile&&cat::quota_plan(private_profile->quotas,cat::QuotaAction::login).has_value(),"reviewed private login quota");
    }
}
int main(int argc,char** argv) {
    try {check(argc==2,"exchanges root required");definitions();verify(argv[1]);std::cout<<"Quota contract checks passed\n";return EXIT_SUCCESS;}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}
}
