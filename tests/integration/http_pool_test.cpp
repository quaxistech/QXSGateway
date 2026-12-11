#include <quaxis/gateway/http.hpp>
#include <qxs/net/url.hpp>
#include <boost/asio/ip/address.hpp>
#include <array>
#include <cstdlib>
#include <future>
#include <iostream>
#include <string>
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
    // Тестовый CA не разрешает выход за пределы exact origin.
    request.origin="https://example.com";auto denied=call(**transport,request);check(!denied&&denied.error().delivery==g::DeliveryState::not_sent,"origin denied before send");
    transport->reset();
    auto normal=ex::make_public_transport(options);check(normal.has_value(),"public transport create");
    request.origin=argv[1];auto rejected=call(**normal,request);check(!rejected&&rejected.error().delivery==g::DeliveryState::not_sent,"loopback blocked in public client");
    normal->reset();
    std::cout<<"QXS HTTP/TLS connection pool tests passed\n";
}
