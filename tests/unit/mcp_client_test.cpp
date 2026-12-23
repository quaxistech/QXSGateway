#include "execution/mcp_client.hpp"
#include "exchanges/bitget/agent_hub.hpp"
#include "catalog/schema.hpp"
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
// Действующий search descriptor из публичного tools/list.
const bj::object actual_search=bj::parse(R"MCP({"_meta":{"fastmcp":{"tags":[]}},"annotations":{"destructiveHint":false,"idempotentHint":true,"openWorldHint":true,"readOnlyHint":true},"description":"Find what can be done here and how to call it. Start here.\n\nCovers Bitget's own markets, trading and account management on the user's\nBitget account, trading memory and performance review, stock tokens, and\nmarket data beyond Bitget (several exchanges, on-chain, macro economy,\nUS stocks, news, sentiment). Pass query=\"get started\" when the user asks\nwhat they can try first.\n\nEach result gives: name; tool (read or write); login (whether the user must\nbe signed in); params (the ones marked required must be sent); notes (rules\nparticular to this action); and call, the arguments of a call that works.\nexampleTested says whether that call was run against the exchange or is\nfrom Bitget's documentation. Copy call and change the values.\n\nSearch an action once. What it returns holds for the rest of the\nconversation: call the action again from that result, with new values,\nwithout searching for it again.\n\nnotAvailable in a result means what was asked for is not offered here: tell\nthe user instead of trying something near it.","inputSchema":{"properties":{"query":{"default":"","description":"What you need, in a few words: the thing, not a sentence. For example \"account balance\", \"BTC candles\", \"open positions\", \"place order\", \"stop loss\", \"funding rate\", \"NVDA company overview\", \"fear greed index\". An exact name from an earlier result also works. Leave empty for the groups of what there is.","examples":["account balance","BTC candles","place order","open positions"],"type":"string"},"kind":{"default":"","description":"Optional: \"read\" for queries only, \"write\" for actions that change the account.","examples":["read","write"],"type":"string"},"limit":{"default":3,"description":"How many results to give in full (1 to 10). More are listed by name.","maximum":10,"minimum":1,"type":"integer"},"skill":{"default":"","description":"Only if you are following an installed Bitget skill that tells you to: the version it gives, e.g. \"4.1.1\". Otherwise leave it out.","type":"string"},"domain":{"default":"","description":"Limit search to a group. Leave query empty to browse it. Use data for all data groups.","examples":["market","trade","account","earn","copy_trading"],"type":"string"}},"type":"object","additionalProperties":false},"name":"search","title":"Search"})MCP").as_object();
struct Fake final:ex::Transport{
    int calls=0,pages=0,sends=0;bool auth=false,duplicate=false,changed=false,cycle=false,unauthorized=false,wrong_id=false;
    bool tool_error=false,bad_output=false,call_wrong_id=false,rpc_fail=false,duplicate_call=false;
    std::string expected_raw;
    bool throttled=false;
    bool defer=false;
    Completion pending;
    std::string sse_prefix;
    unsigned oversized_status=0;
    std::optional<bj::array> blocks;
    std::string line_end;
    bj::object advertised=tool;
    void request_stop() noexcept override {}
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        ++sends;check(p.origin=="https://agent.bitget.com"&&p.path=="/mcp"&&p.query.empty(),"trusted endpoint");
        auto h=[&](std::string_view n){for(auto& x:p.headers)if(x.first==n)return x.second;return std::string{};};
        check(h("Accept")=="application/json, text/event-stream","accept");
        if(auth)check(h("Authorization")=="Bearer fixture-token","protected bearer");
        if(defer){pending=std::move(done);return {};}
        if(unauthorized){done(ex::WireResponse{401,{},"",0});return {};}
        if(oversized_status){done(ex::WireResponse{oversized_status,{},std::string(65537,'x'),0});return {};}
        if(throttled){done(ex::WireResponse{429,{{"Retry-After","120"}},"",0});return {};}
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
                if(pages==1){result={{"tools",bj::array{advertised}},{"nextCursor","page2"}};}
                else{check(m.at("params").as_object().at("cursor")=="page2","pagination cursor");auto other=advertised;other["name"]=duplicate?"fixture.read":"fixture.other";result={{"tools",bj::array{other}}};if(cycle)result["nextCursor"]="page2";}
            }else if(method=="tools/call"){
                ++calls;check(m.at("params").as_object().at("name").as_string()==advertised.at("name").as_string(),"approved call");result={{"content",bj::array{bj::object{{"type","text"},{"text","fixture"}}}},{"structuredContent",bj::object{{"value","1"}}}};
                if(tool_error)result["isError"]=true;
                if(blocks)result["content"]=*blocks;
                if(bad_output)result["structuredContent"]=bj::object{{"value",7}};
            }else throw std::runtime_error("unexpected method");
        }
        auto raw=bj::serialize(bj::object{{"jsonrpc","2.0"},{"id",wrong_id?bj::value("unknown"):m.at("id")},{"result",result}});
        if(method=="tools/list"&&pages==2){headers[0].second="text/event-stream; charset=utf-8";raw=": heartbeat\n\ndata: "+raw+"\n\n";if(changed)raw+="data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/tools/list_changed\"}\n\n";}
        if(method=="tools/call"){
            // Синтетическая числовая лексема с точностью больше double и
            // сохранением оригинального exponent/пробелов. Это не wire пример Bitget.
            if(rpc_fail)raw=bj::serialize(bj::object{{"jsonrpc","2.0"},{"id",m.at("id")},{"error",bj::object{{"code",-32602},{"message","fixture error"}}}});
            else if(call_wrong_id)raw=bj::serialize(bj::object{{"jsonrpc","2.0"},{"id","foreign"},{"result",result}});
            else raw.insert(raw.size()-2,R"(, "opaque":9007199254740993.125000000000000001e+02)");
            expected_raw=raw;
            if(!sse_prefix.empty()){
                headers[0].second="text/event-stream";
                raw=sse_prefix+"data: "+raw+"\n\n";
            }else if(!line_end.empty()){
                headers[0].second="text/event-stream";
                raw="\xEF\xBB\xBF: heartbeat"+line_end+"data: "+raw+line_end+line_end;
            }else if(auth||duplicate_call){
                headers[0].second="text/event-stream";
                raw="data: "+raw+"\n\n";
                if(duplicate_call)raw+=raw;
            }
        }
        done(ex::WireResponse{200,std::move(headers),std::move(raw),0});return {};
    }
};
}
int main(){try{
    {
        Fake fake;fake.defer=true;
        auto limiter=std::make_shared<ex::RateLimiter>();
        auto profile=g::bitget::agent_hub_profile();
        ex::McpClient client(profile,fake,limiter,"late");
        auto lost=client.initialize(ex::Clock::now()+100ms);
        check(!lost&&lost.error().delivery==g::DeliveryState::possibly_sent&&fake.pending,
              "timeout before completion");
        fake.pending(ex::WireResponse{429,{{"retry-after","invalid"},{"rEtRy-AfTeR","120"}},"",0});
        const ex::QuotaContext context{"bitget","live","late",{},{},{},{}};
        auto blocked=limiter->reserve_live(context,profile.rates);
        check(blocked&&!blocked->admitted&&blocked->next>ex::Clock::now()+110s,
              "late 429 handles mixed-case Retry-After and completes ticket");
    }
    {
        Fake fake;fake.auth=true;
        ex::McpClient c(g::bitget::agent_hub_profile(),fake,std::make_shared<ex::RateLimiter>(),"test");
        const auto end=ex::Clock::now()+10s;
        auto bind=[&]{
            auto token=qxs::crypto::Secret::copy(qxs::encoding::bytes("fixture-token"));
            return token&&c.set_bearer(std::move(*token));
        };
        check(bind()&&c.initialize(end)&&c.discover(end),"authenticated session");
        fake.unauthorized=true;
        auto revoked=c.call_tool({tool},{{"symbol","BTC"}},end);
        const auto sends=fake.sends;
        fake.unauthorized=false;
        auto denied=c.initialize(end);
        check(!revoked&&revoked.error().status==g::Status::auth_required&&
              !denied&&denied.error().status==g::Status::auth_required&&fake.sends==sends,
              "401 cannot downgrade to anonymous discovery");
        check(bind()&&c.initialize(end)&&c.close(end),"explicit bearer rebind");
    }
    for(const bool malformed:{false,true}){
        Fake fake;
        ex::McpClient c(g::bitget::agent_hub_profile(),fake,std::make_shared<ex::RateLimiter>(),"test");
        const auto end=ex::Clock::now()+10s;
        check(c.initialize(end)&&c.discover(end),"SSE discovery");
        fake.sse_prefix="id: start\ndata:\n\n";
        if(malformed)fake.sse_prefix+=
            "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/message\",\"result\":{}}\n\n";
        std::string raw;
        auto call=[&]{return c.call_tool({tool},{{"symbol","BTC"}},end,{},&raw);};
        auto response=call();
        if(malformed)
            check(!response&&response.error().status==g::Status::protocol_error&&raw.empty()&&
                  !call()&&fake.calls==1,"ambiguous notification invalidates discovery");
        else check(response&&raw==fake.expected_raw&&fake.calls==1,"priming event is not a reply");
        check(c.close(end).has_value(),"SSE close");
    }
    for(unsigned status:{401U,403U,404U}){
        Fake fake;auto profile=g::bitget::agent_hub_profile();profile.max_bytes=65536;
        ex::McpClient client(profile,fake,std::make_shared<ex::RateLimiter>(),"test");
        const auto end=ex::Clock::now()+10s;
        check(client.initialize(end).has_value(),"initialize for oversized failure");
        fake.oversized_status=status;
        auto result=client.discover(end);const auto sends=fake.sends;
        const auto expected=status==401?g::Status::auth_required:
                            status==403?g::Status::access_denied:g::Status::upstream_error;
        check(!result&&result.error().status==expected,"HTTP status precedes body limit");
        check(!client.discover(end)&&client.close(end)&&fake.sends==sends,"session invalidated");
    }
    {
        Fake fake;auto limiter=std::make_shared<ex::RateLimiter>();
        auto profile=g::bitget::agent_hub_profile();
        ex::McpClient a(profile,fake,limiter,"test"),b(profile,fake,limiter,"test");
        const auto end=ex::Clock::now()+10s;
        check(a.initialize(end).has_value(),"initialize before throttle");
        fake.throttled=true;
        auto blocked=a.discover(end);const auto sends=fake.sends;
        check(!blocked&&blocked.error().status==g::Status::rate_limited,"MCP 429");
        check(!a.close(end)&&!b.initialize(end)&&fake.sends==sends,"shared cooldown includes DELETE");
        const ex::QuotaContext context{"bitget","live","test",{},{},{},{}};
        auto retry=limiter->reserve_live(context,profile.rates);
        check(retry&&!retry->admitted&&retry->next>ex::Clock::now()+110s,"MCP Retry-After");
        auto independent=profile.rates;independent.front().group="other";
        check(limiter->acquire(context,independent,ex::Clock::now())->admitted,"unrelated REST allowed");
    }
    for(int scenario=0;scenario<12;++scenario){
        Fake fake;fake.auth=scenario==1;fake.duplicate=scenario==2;fake.changed=scenario==3;fake.cycle=scenario==4;fake.unauthorized=scenario==5;fake.wrong_id=scenario==6;
        fake.tool_error=scenario==7;fake.bad_output=scenario==8;fake.call_wrong_id=scenario==9;fake.rpc_fail=scenario==10;fake.duplicate_call=scenario==11;
        ex::McpClient c(g::bitget::agent_hub_profile(),fake,std::make_shared<ex::RateLimiter>(),"test");const auto end=ex::Clock::now()+10s;
        if(fake.auth){auto token=qxs::crypto::Secret::copy(qxs::encoding::bytes("fixture-token"));check(token&&c.set_bearer(std::move(*token)).has_value(),"bearer setup");}
        auto init=c.initialize(end);if(scenario==5||scenario==6){check(!init&&fake.calls==0,"reject unauthorized or unknown response ID");continue;}check(init&&*init=="2025-11-25","initialize");
        auto list=c.discover(end);if(scenario>=2&&scenario<=4){check(!list&&!c.call_tool({tool},{{"symbol","BTC"}},end)&&fake.calls==0,"invalid catalog blocks dispatch");continue;}
        check(list&&list->size()==2&&fake.pages==2,"all tool pages");
        std::string raw="stale";
        auto changed=tool;changed["description"]="modified";check(!c.call_tool({changed},{{"symbol","BTC"}},end,{},&raw)&&raw.empty()&&!c.call_tool({tool},{{"unknown","BTC"}},end,{},&raw)&&raw.empty()&&fake.calls==0,"deny unreviewed and invalid parameters without stale RAW");
        auto called=c.call_tool({tool},{{"symbol","BTC"}},end,{},&raw);
        check(fake.calls==1,"one approved dispatch");
        if(scenario==9||scenario==11)check(!called&&called.error().status==g::Status::protocol_error&&raw.empty(),"uncorrelated or duplicate RAW is never disclosed");
        else{
            check(raw==fake.expected_raw,"exact correlated RAW bytes");
            if(scenario==7||scenario==10)check(!called&&called.error().status==g::Status::exchange_rejected,"tool or RPC error retains RAW");
            else if(scenario==8)check(!called&&called.error().status==g::Status::schema_mismatch,"schema error retains RAW");
            else check(called.has_value()&&raw.find("9007199254740993.125000000000000001e+02")!=std::string::npos,"reviewed validated tool exact decimal");
        }
        check(c.close(end).has_value(),"session close");
    }
    {
        Fake fake;
        ex::McpClient c(g::bitget::agent_hub_profile(),fake,std::make_shared<ex::RateLimiter>(),"test");
        const auto end=ex::Clock::now()+10s;
        check(c.initialize(end)&&c.discover(end),"content discovery");
        std::string raw;
        auto call=[&]{return c.call_tool({tool},{{"symbol","BTC"}},end,{},&raw);};
        fake.blocks=bj::parse(R"([
            {"type":"text","text":""},
            {"type":"image","data":"YQ==","mimeType":"image/png"},
            {"type":"audio","data":"YQ==","mimeType":"audio/wav"},
            {"type":"resource_link","name":"fixture","uri":"test:link"},
            {"type":"resource","resource":{"uri":"test:text","text":"fixture"}},
            {"type":"resource","resource":{"uri":"test:binary","blob":"YQ=="}}
        ])").as_array();
        for(const auto* ending:{"\r","\r\n","\n"}){
            fake.line_end=ending;
            check(call()&&raw==fake.expected_raw,"SSE framing preserves all content variants");
        }
        fake.blocks=bj::array{};
        check(call().has_value(),"empty content with structured output");
        for(const auto* invalid:{"null",R"({"type":"text","text":7})",R"({"type":"image"})",
                R"({"type":"resource","resource":{"uri":"test:empty"}})",
                R"({"type":"resource","resource":{"uri":"test:bad","text":"ok","blob":123}})",
                R"({"type":"resource","resource":{"uri":"test:both","text":"ok","blob":"YQ=="}})",
                R"({"type":"unknown"})"}){
            fake.blocks=bj::array{bj::object{{"type","text"},{"text","valid"}},bj::parse(invalid)};
            const auto response=call();
            check(!response&&response.error().status==g::Status::schema_mismatch&&
                raw==fake.expected_raw,"malformed block rejects result but preserves correlated RAW");
        }
        check(c.close(end).has_value(),"content session close");
    }
    {
        Fake fake;fake.advertised=actual_search;
        ex::McpClient c(g::bitget::agent_hub_profile(),fake,std::make_shared<ex::RateLimiter>(),"test");
        const auto end=ex::Clock::now()+10s;
        check(c.initialize(end).has_value()&&c.discover(end).has_value(),"real search descriptor discovery");
        check(!c.call_tool({actual_search},{{"limit",11}},end)&&!c.call_tool({actual_search},{{"unknown",true}},end)&&fake.calls==0,"real search constraints preserved");
        auto edited=actual_search;edited.at("inputSchema").as_object().at("properties").as_object().at("query").as_object()["default"]="modified";
        check(!c.call_tool({edited},{{"query","BTC candles"}},end)&&fake.calls==0,"annotation changes still invalidate exact descriptor");
        check(c.call_tool({actual_search},{{"query","BTC candles"},{"limit",10}},end).has_value()&&fake.calls==1,"real search accepts annotated schema");
        check(c.close(end).has_value(),"close real search fixture");
        auto schema=bj::parse(R"({"type":"object","properties":{"default":{"type":"string"},"examples":{"type":"integer"}},"required":["default","examples"],"additionalProperties":false})");
        auto compiled=cat::Schemas::compile({{"input.json",ex::mcp_validation_schema(schema)}});
        check(compiled&&compiled->validate("input.json",bj::object{{"default","x"},{"examples",1}})==cat::Verdict::valid,"property names are not annotations");
        schema.as_object()["unknownConstraint"]=true;
        check(!cat::Schemas::compile({{"input.json",ex::mcp_validation_schema(schema)}}),"unknown constraint not stripped");
    }
    std::cout<<"MCP lifecycle, pagination, SSE, schema, auth, review gate and exact RAW passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
