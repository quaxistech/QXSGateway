#include "execution/mcp_client.hpp"
#include "exchanges/bitget/agent_hub.hpp"
#include <qxs/encoding.hpp>
#include <iostream>
#include <stdexcept>
namespace g=quaxis::gateway;
namespace ex=g::execution;
namespace cat=g::catalog;
namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
const bj::object tool{{"name","fixture.read"},{"inputSchema",bj::object{{"type","object"},{"properties",bj::object{{"symbol",bj::object{{"type","string"}}}}},{"required",bj::array{"symbol"}},{"additionalProperties",false}}},{"outputSchema",bj::object{{"type","object"},{"properties",bj::object{{"value",bj::object{{"type","string"}}}}},{"required",bj::array{"value"}},{"additionalProperties",false}}}};
struct Fake final:ex::Transport{
    int calls=0,pages=0,sends=0;bool auth=false,duplicate=false,changed=false,cycle=false,unauthorized=false,wrong_id=false;
    void request_stop() noexcept override {}
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        ++sends;check(p.origin=="https://agent.bitget.com"&&p.path=="/mcp"&&p.query.empty(),"trusted endpoint");
        auto h=[&](std::string_view n){for(auto& x:p.headers)if(x.first==n)return x.second;return std::string{};};
        check(h("Accept")=="application/json, text/event-stream","accept");
        if(auth)check(h("Authorization")=="Bearer fixture-token","protected bearer");
        if(unauthorized){done(ex::WireResponse{401,{},"",0});return {};}
        if(p.method==cat::Method::delete_){check(h("Mcp-Session-Id")=="fixture-session","delete session");done(ex::WireResponse{204,{},"",0});return {};}
        const auto m=bj::parse(p.body).as_object();const auto method=m.at("method").as_string();
        bj::object result;std::vector<std::pair<std::string,std::string>> headers{{"Content-Type","application/json"}};
        if(method=="initialize"){
            check(h("Mcp-Session-Id").empty(),"initial session absent");
            result={{"protocolVersion","2025-11-25"},{"capabilities",bj::object{{"tools",bj::object{}}}},{"serverInfo",bj::object{{"name","fixture"},{"version","1"}}}};headers.emplace_back("Mcp-Session-Id","fixture-session");
        }else{
            check(h("Mcp-Session-Id")=="fixture-session"&&h("MCP-Protocol-Version")=="2025-11-25","session binding");
            if(method=="notifications/initialized"){check(!m.contains("id"),"notification id");done(ex::WireResponse{202,{},"",0});return {};}
            if(method=="tools/list"){
                ++pages;
                if(pages==1){result={{"tools",bj::array{tool}},{"nextCursor","page2"}};}
                else{check(m.at("params").as_object().at("cursor")=="page2","pagination cursor");auto other=tool;other["name"]=duplicate?"fixture.read":"fixture.other";result={{"tools",bj::array{other}}};if(cycle)result["nextCursor"]="page2";}
            }else if(method=="tools/call"){
                ++calls;check(m.at("params").as_object().at("name")=="fixture.read","approved call");result={{"content",bj::array{bj::object{{"type","text"},{"text","fixture"}}}},{"structuredContent",bj::object{{"value","1"}}}};
            }else throw std::runtime_error("unexpected method");
        }
        auto raw=bj::serialize(bj::object{{"jsonrpc","2.0"},{"id",wrong_id?bj::value("unknown"):m.at("id")},{"result",result}});
        if(method=="tools/list"&&pages==2){headers[0].second="text/event-stream; charset=utf-8";raw=": heartbeat\n\ndata: "+raw+"\n\n";if(changed)raw+="data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/tools/list_changed\"}\n\n";}
        done(ex::WireResponse{200,std::move(headers),std::move(raw),0});return {};
    }
};
}
int main(){try{
    for(int scenario=0;scenario<7;++scenario){
        Fake fake;fake.auth=scenario==1;fake.duplicate=scenario==2;fake.changed=scenario==3;fake.cycle=scenario==4;fake.unauthorized=scenario==5;fake.wrong_id=scenario==6;
        ex::McpClient c(g::bitget::agent_hub_profile(),fake,std::make_shared<ex::RateLimiter>(),"test");const auto end=ex::Clock::now()+10s;
        if(fake.auth){auto token=qxs::crypto::Secret::copy(qxs::encoding::bytes("fixture-token"));check(token&&c.set_bearer(std::move(*token)).has_value(),"bearer setup");}
        auto init=c.initialize(end);if(scenario>=5){check(!init&&fake.calls==0,"reject unauthorized or unknown response ID");continue;}check(init&&*init=="2025-11-25","initialize");
        auto list=c.discover(end);if(scenario>=2){check(!list&&!c.call_read({tool},{{"symbol","BTC"}},end)&&fake.calls==0,"invalid catalog blocks dispatch");continue;}
        check(list&&list->size()==2&&fake.pages==2,"all tool pages");
        auto changed=tool;changed["description"]="modified";check(!c.call_read({changed},{{"symbol","BTC"}},end)&&!c.call_read({tool},{{"unknown","BTC"}},end)&&fake.calls==0,"deny unreviewed and invalid parameters");
        auto called=c.call_read({tool},{{"symbol","BTC"}},end);if(!called)std::cerr<<g::wire_name(called.error().status)<<" calls="<<fake.calls<<"\n";check(called.has_value()&&fake.calls==1,"reviewed validated tool");check(c.close(end).has_value(),"session close");
    }
    std::cout<<"MCP lifecycle, pagination, SSE, schema, auth and review gate passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
