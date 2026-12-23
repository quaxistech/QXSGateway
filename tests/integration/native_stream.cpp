#include <quaxis/gateway/client.hpp>
#include <boost/json.hpp>
#include <iostream>

namespace c=quaxis::gateway::client;
using namespace std::chrono_literals;
namespace {
    c::StreamOutcome result(c::StreamFuture submitted){
        if(!submitted)return std::unexpected(submitted.error());
        if(submitted->wait_for(20s)!=std::future_status::ready)return std::unexpected(c::Failure{c::FailureKind::timeout});
        return submitted->get();
    }
}
int main(int argc,char** argv){
    // Native SDK client, actual Unix/WSS transport, not fake StreamWire.
    try{
        if(argc==3){
            c::Options endpoint;endpoint.unix_socket=argv[1];endpoint.token_file=argv[2];
            auto client=c::Client::create(endpoint);if(!client)return 1;
            std::stop_source source;source.request_stop();
            auto canceled=(*client)->request(c::Route::snapshot,{},1s,source.get_token());
            if(canceled||canceled.error().kind!=c::FailureKind::canceled||canceled.error().possibly_sent)return 1;
            auto pending=(*client)->request(c::Route::reload_checked,R"({"if_match":"synthetic"})",500ms);
            if(!pending||pending->wait_for(3s)!=std::future_status::ready)return 1;
            const auto outcome=pending->get();
            if(outcome||outcome.error().kind!=c::FailureKind::timeout||!outcome.error().possibly_sent)return 1;
            // Stream::open() to a silent Unix socket must classify timeout as timeout, not transport.
            auto ws=c::Stream::open(std::move(endpoint),300ms);
            return !ws&&ws.error().kind==c::FailureKind::timeout?0:1;
        }
        c::AsyncStreamOptions options;std::string ref,expected;
        if(argc==5){options.endpoint.unix_socket=argv[1];options.endpoint.token_file=argv[2];ref=argv[3];expected=argv[4];}
        else if(argc==7){options.endpoint.https_origin=argv[1];options.endpoint.ca_file=argv[2];options.endpoint.certificate_file=argv[3];options.endpoint.key_file=argv[4];ref=argv[5];expected=argv[6];}
        else return 2;
        auto opened=c::AsyncStream::create(std::move(options));if(!opened)return 1;
        auto& stream=**opened;
        auto sub=result(stream.subscribe_private("binance.fixture.ws.stream",ref,R"({"topic":"binary"})",15s));
        if(!sub||sub->kind!=c::StreamEventKind::subscribed||!sub->subscription)return 1;
        bool verified=false;
        for(int i=0;i<32;++i){
            auto event=result(stream.next(5s));if(!event)return 1;
            if(event->kind!=c::StreamEventKind::data)continue;
            if(event->subscription!=sub->subscription||event->connection_epoch!=sub->connection_epoch||!event->frame.binary||
                event->frame.payload!=std::string("\0\xff",2)+expected)return 1;
            const auto o=boost::json::parse(event->frame.json).as_object();
            if(o.at("format").as_string()!="binary"||!o.contains("sequence")||!o.contains("epoch")||!o.contains("received_at_ms")||
                o.at("catalog_revision").as_string()!="binance-fixture-r1")return 1;
            verified=true;break;
        }
        if(!verified)return 1;
        auto unsub=result(stream.unsubscribe(sub->subscription,5s));if(!unsub||unsub->kind!=c::StreamEventKind::unsubscribed)return 1;
        stream.request_stop();std::cout<<"Native SDK exact binary payload and subscription ACK verified\n";return 0;
    }catch(...){return 1;}
}
