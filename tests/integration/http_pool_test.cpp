#include <quaxis/gateway/http.hpp>
#include <algorithm>
#include <qxs/net/url.hpp>
#include <boost/asio/ip/address.hpp>
#include <array>
#include <cstdlib>
#include <future>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <utility>

namespace g=quaxis::gateway;
namespace ex=g::execution;
namespace cat=g::catalog;
using namespace std::chrono_literals;
namespace {
    void check(bool condition,const char* message){if(!condition){std::cerr<<message<<'\n';std::exit(1);}}
    ex::WireOutcome call(ex::Transport& transport,const cat::PreparedHttp& p){
        std::promise<ex::WireOutcome> promise;auto future=promise.get_future();
        auto admitted=transport.send(p,ex::Clock::now()+5s,{},[promise=std::move(promise)](ex::WireOutcome result)mutable{promise.set_value(std::move(result));});
        if(!admitted)return std::unexpected(admitted.error());
        check(future.wait_for(6s)==std::future_status::ready,"transport deadline");return future.get();
    }
    std::string connection(const ex::WireResponse& response){
        for(const auto& [n,v]:response.headers)if(n=="X-Connection-Id"||n=="x-connection-id")return v;
        return {};
    }
}
int main(int argc,char** argv){
    check(argc==3,"origin and CA required");
    auto origin=qxs::net::parse_url(argv[1]);check(origin.has_value(),"parse test origin");
    const std::array allowed{boost::asio::ip::make_address("127.0.0.1")};
    auto policy=qxs::net::EndpointPolicy::trusted_origin(*origin,allowed);check(policy.has_value(),"test-only scoped policy");
    ex::PoolOptions options;options.active=2;options.request_bytes=4096;options.response_bytes=4096;options.transport_bytes=1024*1024;
    options.total_connections=2;options.host_connections=2;options.cached_connections=2;
    // Narrow transport_bytes that cannot cover QXSLib +64 KiB response/header
    // reserve must fail explicitly at configuration time.
    {
        auto narrow_policy=qxs::net::EndpointPolicy::trusted_origin(*origin,allowed);
        check(narrow_policy.has_value(),"narrow policy");
        ex::PoolOptions narrow=options;narrow.response_bytes=4096;narrow.transport_bytes=69632+65536+161792;
        check(!ex::make_scoped_transport(narrow,std::move(*narrow_policy),{false,argv[2]}),
              "narrow PoolOptions rejected before silent admission deadlock");
        auto p2=qxs::net::EndpointPolicy::trusted_origin(*origin,allowed);
        ex::PoolOptions huge=options;huge.transport_bytes=std::numeric_limits<std::size_t>::max();
        check(!ex::make_scoped_transport(huge,std::move(*p2),{false,argv[2]}),
              "SIZE_MAX transport_bytes rejected");
        auto p3=qxs::net::EndpointPolicy::trusted_origin(*origin,allowed);
        ex::PoolOptions one=options;one.total_connections=1;one.host_connections=1;one.cached_connections=1;
        check(!ex::make_scoped_transport(one,std::move(*p3),{false,argv[2]}),
              "total_connections=1 rejected after pool partition");
    }
    auto transport=ex::make_scoped_transport(options,std::move(*policy),{false,argv[2]});check(transport.has_value(),"QXS transport create");
    // При default initialization конструируются все строки и контейнеры,
    // включая OperationIdentity. Поле method задаём до первого использования.
    // Не используем вложенный aggregate initializer из-за предупреждения GCC 15 при -O3.
    cat::PreparedHttp request;
    request.identity.access=g::Access::public_data;
    request.identity.effect=g::Effect::read;
    request.identity.kind=g::OperationKind::rest;
    request.method=cat::Method::get;
    request.origin=argv[1];
    request.path="/exact";
    request.query="symbol=BTC%2FUSDT";
    auto first=call(**transport,request);
    if(!first)std::cerr<<"transport status: "<<g::wire_name(first.error().status)<<" / "<<first.error().cause.message()<<'\n';
    check(first&&first->status==200&&first->body=="{\"ok\":true}","first TLS response / exact target");
    auto second=call(**transport,request);check(second&&second->status==200,"second TLS response");
    check(!connection(*first).empty()&&connection(*first)==connection(*second),"TLS socket reused");
    auto bybit=request;bybit.identity.exchange="bybit";
    auto large=bybit;
    large.query.clear();
    for(const auto* path:{"/large-200","/large-429"}){
        large.path=path;
        auto result=call(**transport,large);
        check(result&&result->body.size()==4097&&result->status==(large.path=="/large-429"?429U:200U),
            "small application overrun preserves HTTP status for the inspector");
        if(result->status==429)check(std::ranges::any_of(result->headers,[](const auto& h){
            return h.first=="Retry-After"&&h.second=="90";
        }),"oversized 429 preserves Retry-After");
    }
    auto warm=call(**transport,bybit);
    check(warm&&warm->status==200&&!connection(*warm).empty()&&
        connection(*warm)!=connection(*first),"isolated Bybit cache");
    // External quarantine (e.g. from WS 403 via RateLimiter::ban_live) must
    // block Bybit and close its warmed socket without disturbing non-Bybit.
    (*transport)->quarantine_exchange("bybit",ex::Clock::now()+500ms);
    auto quarantined=call(**transport,bybit);
    check(!quarantined&&quarantined.error().status==g::Status::rate_limited,"external quarantine blocks Bybit");
    auto unaffected_q=call(**transport,request);
    check(unaffected_q&&unaffected_q->status==200&&unaffected_q->body=="{\"ok\":true}"&&
        connection(*unaffected_q)==connection(*first),"non-Bybit socket alive after quarantine");
    // Recreate Bybit client cleanly after short quarantine expires.
    std::this_thread::sleep_for(550ms);
    auto recovered=call(**transport,bybit);
    check(recovered&&recovered->status==200&&!connection(*recovered).empty()&&
        connection(*recovered)!=connection(*warm),"Bybit client recreated after quarantine");
    bybit.path="/ban";bybit.query.clear();
    auto banned=call(**transport,bybit);
    check(banned&&banned->status==403&&banned->body.size()==4097&&connection(*banned)==connection(*recovered),"oversized 403 over reused connection");
    auto retry=call(**transport,bybit);
    check(!retry&&retry.error().status==g::Status::rate_limited,"no connection after ban");
    auto probe=request;probe.path="/ban-closed";probe.query.clear();
    auto unaffected=call(**transport,probe);
    check(unaffected&&unaffected->status==200&&unaffected->body=="{\"closed\":true}"&&
        connection(*unaffected)==connection(*first),"original non-Bybit socket confirms Bybit EOF before reset");
    // Тестовый CA не разрешает выход за пределы exact origin.
    request.origin="https://example.com";auto denied=call(**transport,request);check(!denied&&denied.error().delivery==g::DeliveryState::not_sent,"origin denied before send");
    transport->reset();
    auto normal=ex::make_public_transport(options);check(normal.has_value(),"public transport create");
    request.origin=argv[1];auto rejected=call(**normal,request);check(!rejected&&rejected.error().delivery==g::DeliveryState::not_sent,"loopback blocked in public client");
    normal->reset();
    // Concurrent cold-start Bybit sends exercise single-flight creation of bybit_
    // with shared admission release across all callers.
    {
        auto cold_policy=qxs::net::EndpointPolicy::trusted_origin(*origin,allowed);
        check(cold_policy.has_value(),"cold policy");
        ex::PoolOptions cold_opts=options;cold_opts.active=4;cold_opts.transport_bytes=2*1024*1024;
        auto cold=ex::make_scoped_transport(cold_opts,std::move(*cold_policy),{false,argv[2]});
        check(cold.has_value(),"cold transport create");
        cat::PreparedHttp req;
        req.identity.exchange="bybit";
        req.identity.access=g::Access::public_data;
        req.identity.effect=g::Effect::read;
        req.identity.kind=g::OperationKind::rest;
        req.method=cat::Method::get;
        req.origin=argv[1];
        req.path="/exact";
        req.query="symbol=BTC%2FUSDT";
        std::array<std::future<ex::WireOutcome>,4> results;
        for(auto& f:results)f=std::async(std::launch::async,[&]{
            const auto limit=ex::Clock::now()+5s;
            auto r=call(**cold,req);
            while(!r&&r.error().status==g::Status::unavailable&&r.error().transient&&
                  r.error().delivery==g::DeliveryState::not_sent&&ex::Clock::now()<limit){
                std::this_thread::sleep_for(5ms);
                r=call(**cold,req);
            }
            return r;
        });
        for(auto& f:results){auto r=f.get();check(r&&r->status==200&&r->body=="{\"ok\":true}","concurrent cold Bybit send");}
        cold->reset();
    }
    // Hard response_body_limit overruns preserve exact HTTP status via QXSLib v0.2.1:
    // 200 and 429 must not quarantine Bybit pool; 403 must quarantine only Bybit.
    {
        auto hard_policy=qxs::net::EndpointPolicy::trusted_origin(*origin,allowed);
        check(hard_policy.has_value(),"hard limit policy");
        auto hard=ex::make_scoped_transport(options,std::move(*hard_policy),{false,argv[2]});
        check(hard.has_value(),"hard limit transport create");
        cat::PreparedHttp bybit_req;
        bybit_req.identity.exchange="bybit";
        bybit_req.identity.access=g::Access::public_data;
        bybit_req.identity.effect=g::Effect::read;
        bybit_req.identity.kind=g::OperationKind::rest;
        bybit_req.method=cat::Method::get;
        bybit_req.origin=argv[1];
        bybit_req.path="/hard-large-200";
        auto h200=call(**hard,bybit_req);
        check(!h200&&h200.error().status==g::Status::overloaded&&h200.error().response_limit&&
              h200.error().http_status==200,"hard limit 200 preserves http_status");
        bybit_req.path="/exact";bybit_req.query="symbol=BTC%2FUSDT";
        auto ok200=call(**hard,bybit_req);
        check(ok200&&ok200->status==200,"hard limit 200 does not quarantine Bybit");
        bybit_req.path="/hard-large-429";bybit_req.query.clear();
        auto h429=call(**hard,bybit_req);
        check(!h429&&h429.error().status==g::Status::overloaded&&h429.error().response_limit&&
              h429.error().http_status==429,"hard limit 429 preserves http_status");
        bybit_req.path="/exact";bybit_req.query="symbol=BTC%2FUSDT";
        auto ok429=call(**hard,bybit_req);
        check(ok429&&ok429->status==200,"hard limit 429 does not quarantine Bybit pool");
        bybit_req.path="/hard-large-403";bybit_req.query.clear();
        auto h403=call(**hard,bybit_req);
        check(!h403&&h403.error().status==g::Status::overloaded&&h403.error().response_limit&&
              h403.error().http_status==403,"hard limit 403 preserves http_status");
        bybit_req.path="/exact";bybit_req.query="symbol=BTC%2FUSDT";
        auto blocked403=call(**hard,bybit_req);
        check(!blocked403&&blocked403.error().status==g::Status::rate_limited,
              "hard limit 403 quarantines Bybit");
        auto other_req=bybit_req;other_req.identity.exchange="bitget";
        auto other_ok=call(**hard,other_req);
        check(other_ok&&other_ok->status==200,"hard limit 403 leaves other exchanges unaffected");
        hard->reset();
    }
    std::cout<<"QXS HTTP/TLS connection pool tests passed\n";
}
