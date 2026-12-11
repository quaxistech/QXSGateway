#include <quaxis/gateway/client.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <chrono>
namespace c=quaxis::gateway::client;
using namespace std::chrono_literals;
int main(int argc,char** argv){
    try{
        c::Options options;int i=1;
        if(i<argc&&std::string_view(argv[i])=="--socket"&&i+1<argc){options.unix_socket=argv[i+1];i+=2;}
        else if(i<argc&&std::string_view(argv[i])=="--remote"&&i+4<argc){options.https_origin=argv[i+1];options.ca_file=argv[i+2];options.certificate_file=argv[i+3];options.key_file=argv[i+4];i+=5;}
        else{auto* x=std::getenv("XDG_RUNTIME_DIR");if(!x)return 2;options.unix_socket=(std::filesystem::path(x)/"quaxis-gateway/gateway.sock").string();}
        if(i<argc&&std::string_view(argv[i])=="--token-file"&&i+1<argc){options.token_file=argv[i+1];i+=2;}
        if(i>=argc){std::cerr<<"Usage: gatewayctl [--socket PATH | --remote HTTPS_ORIGIN CA CERT KEY] [--token-file PATH] health|status|capabilities|call|reload|subscribe|recovery|reconcile\nCall/subscribe/recovery/reconcile JSON from stdin.\n";return 2;}
        const std::string_view cmd=argv[i++];if(i!=argc)return 2;
        std::string input;if(cmd=="call"||cmd=="subscribe"||cmd=="recovery"||cmd=="reconcile"){
            char ch;while(std::cin.get(ch)){if(input.size()>=2U*1024U*1024U)return 2;input.push_back(ch);}if(input.empty())return 2;}
        if(cmd=="subscribe"){
            auto s=c::Stream::open(options);if(!s){std::cerr<<"Stream open failed\n";return 1;}if(!(*s)->send(input,10s)){std::cerr<<"Stream send failed\n";return 1;}
            while(true){auto message=(*s)->next(60s);if(!message){if(message.error().kind==c::FailureKind::timeout)continue;std::cerr<<"Stream closed\n";return 1;}std::cout<<*message<<std::endl;if(!std::cout)return 1;}}
        c::Route route;if(cmd=="health")route=c::Route::health;else if(cmd=="status")route=c::Route::status;else if(cmd=="capabilities")route=c::Route::capabilities;else if(cmd=="call")route=c::Route::call;else if(cmd=="reload"){route=c::Route::reload;input="{}";}else if(cmd=="recovery")route=c::Route::recovery;else if(cmd=="reconcile")route=c::Route::reconcile;else return 2;
        auto client=c::Client::create(std::move(options));if(!client){std::cerr<<"Client configuration rejected\n";return 1;}
        auto submitted=(*client)->request(route,std::move(input),70s);if(!submitted){std::cerr<<"Request admission failed\n";return 1;}auto outcome=submitted->get();if(!outcome){std::cerr<<"IPC request failed\n";return 1;}
        std::cout<<outcome->json<<'\n';return outcome->http_status>=200&&outcome->http_status<300?0:1;
    }catch(...){std::cerr<<"Gateway client failed\n";return 1;}
}
