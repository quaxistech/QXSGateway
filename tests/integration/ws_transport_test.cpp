#include "execution/qxs_ws_transport.hpp"
#include <qxs/net/url.hpp>
#include <boost/asio/ip/address.hpp>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
namespace g=quaxis::gateway;
namespace ex=g::execution;
namespace cat=g::catalog;
using namespace std::chrono_literals;
namespace {
    void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
    template<class Predicate> ex::WsTransportEvent await(ex::WsTransport& t,Predicate predicate){const auto end=ex::Clock::now()+8s;
        do{auto batch=t.drain();check(!batch.fatal,"transport mailbox");for(auto& event:batch.events)if(predicate(event))return std::move(event);t.wait_for(20ms);}while(ex::Clock::now()<end);throw std::runtime_error("event deadline");}
}
int main(int argc,char** argv){try{
    check(argc==3,"origin and CA");auto url=qxs::net::parse_url(argv[1]);check(url.has_value(),"parse fixture URL");
    const std::array allowed{boost::asio::ip::make_address("127.0.0.1")};auto policy=qxs::net::EndpointPolicy::trusted_origin(*url,allowed);check(policy.has_value(),"fixture policy");
    ex::WsTransportOptions options;options.max_connections=2;options.max_message_bytes=4096;
    auto t=ex::make_scoped_ws_transport(options,std::move(*policy),{false,argv[2]});check(t.has_value(),"scoped WS create");
    cat::ProtocolProfile p;p.id="fixture";p.endpoint=argv[1];p.auth=cat::SessionAuth::none;p.access=g::Access::public_data;p.environment=g::Environment::demo;
    check((*t)->connect(1,p),"public demo connect admission");await(**t,[](const auto& event){return event.kind==ex::WsEventKind::opened&&event.session==1;});
    // Два сообщения одного сокета, exact bytes. Fixture шлёт binary echo;
    // не меняем type и не пересериализуем payload в transport.
    for(std::uint64_t token=1;token<=2;++token){const std::string message="exact-"+std::to_string(token);check((*t)->send(1,token,message,ex::Clock::now()+5s),"send admission");
        bool sent=false,received=false;const auto end=ex::Clock::now()+5s;
        while(ex::Clock::now()<end&&(!sent||!received)){auto batch=(*t)->drain();check(!batch.fatal,"mailbox overflow");for(const auto& e:batch.events){
            if(e.kind==ex::WsEventKind::sent&&e.token==token){check(e.success,"send complete");sent=true;}
            if(e.kind==ex::WsEventKind::message){check(!e.text&&e.bytes==message,"exact binary echo");received=true;}}
            if(!sent||!received)(*t)->wait_for(20ms);}
        check(sent&&received,"send/receive deadline");}
    (*t)->abort(1);await(**t,[](const auto& e){return e.kind==ex::WsEventKind::stopped&&e.session==1;});
    // Отказ upgrade на том же проверенном origin. Сохраняем обе части
    // terminal sequence из одного drain, не теряем stopped при поиске error.
    auto reject=p;reject.environment=g::Environment::live;const auto slash=reject.endpoint.rfind('/');check(slash!=std::string::npos,"fixture path");
    reject.endpoint.replace(slash,reject.endpoint.size()-slash,"/reject");
    check((*t)->connect(2,reject),"rejected upgrade admission");
    bool connecting=false,disconnected=false,stopped=false;
    const auto reject_deadline=ex::Clock::now()+8s;
    while(!stopped&&ex::Clock::now()<reject_deadline){
        auto batch=(*t)->drain();check(!batch.fatal,"reject mailbox");
        for(const auto& event:batch.events){
            if(event.session!=2)continue;
            check(event.kind!=ex::WsEventKind::opened,"403 cannot be opened");
            if(event.kind==ex::WsEventKind::connecting){check(event.token>0&&event.stage==ex::WsTransportStage::dns,"connecting metadata");connecting=true;}
            if(event.kind==ex::WsEventKind::disconnected){
                check(event.stage==ex::WsTransportStage::upgrade&&event.error&&event.token>0,"upgrade error metadata");
                check(event.http_status==403,"upgrade status preserved");disconnected=true;}
            if(event.kind==ex::WsEventKind::stopped)stopped=true;
        }
        if(!stopped)(*t)->wait_for(20ms);
    }
    check(connecting&&disconnected&&stopped,"403 lifecycle delivered");
    auto wrong=p;wrong.endpoint="wss://example.com/fixture";check(!(*t)->connect(4,wrong),"scoped demo origin denied");
    wrong=p;wrong.environment=g::Environment::unspecified;check(!(*t)->connect(4,wrong),"undeclared environment denied");
    (*t)->shutdown();
    auto public_transport=ex::make_ws_transport(options);check(public_transport.has_value(),"public transport");
    // Отказ может прийти асинхронно после DNS/policy, но ни одного
    // loopback TLS upgrade в production policy не должно быть.
    if((*public_transport)->connect(3,p))await(**public_transport,[](const auto& e){check(e.kind!=ex::WsEventKind::opened,"public loopback unexpectedly open");return e.kind==ex::WsEventKind::stopped;});
    (*public_transport)->shutdown();std::cout<<"QXS WSS transport fixture passed\n";return EXIT_SUCCESS;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
