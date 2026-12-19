#include "access/mcp_access.hpp"
#include "exchanges/bitget/agent_hub.hpp"
#include <boost/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
namespace g=quaxis::gateway;namespace ac=g::access;namespace ex=g::execution;namespace bj=boost::json;namespace cat=g::catalog;
using namespace std::chrono_literals;
namespace {
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
const std::string rev(g::bitget::reviewed::revision);
const std::string issuer="https://auth.example.invalid";
 const std::string public_id="bitget.uta.mcp.fixture.market",read_id="bitget.uta.mcp.fixture.read",
     proof_id="bitget.uta.mcp.fixture.proof",write_id="bitget.uta.mcp.fixture.trade";
bj::object obj_schema(bj::object properties,bj::array required){return {{"type","object"},{"properties",std::move(properties)},{"required",std::move(required)},{"additionalProperties",false}};}
const bj::object text_schema{{"type","string"}};
const bj::object pub_tool{{"name","search"},{"inputSchema",obj_schema({{"query",text_schema}}, {"query"})}};
const bj::object proof_tool{{"name","fixture.identity"},{"inputSchema",obj_schema({}, {})},{"outputSchema",obj_schema({{"uid",text_schema}}, {"uid"})}};
 const bj::object write_tool{{"name","write"},{"inputSchema",obj_schema({{"name",text_schema},{"symbol",text_schema}}, {"name","symbol"})}};
 const bj::object read_tool{{"name","read"},{"inputSchema",obj_schema({{"name",text_schema}}, {"name"})}};
bj::object contract(const std::string& id,const bj::object& tool,bool priv,bool write){
     bj::object c{{"id",id},{"access",priv?"private":"public"},{"effect",write?"trade":"read"},{"descriptor",tool},{"fixed_arguments",write?bj::object{{"name","fixture-order"}}:bj::object{}}};
     if(write){
         c["action_request_schema"]=obj_schema({{"name",text_schema},{"symbol",bj::object{{"enum",bj::array{"BTC","ETH"}}}}}, {"name","symbol"});
         c["action_success_schema"]=obj_schema({{"success",bj::object{{"const",true}}}}, {"success"});
     }
    if(priv){c["proof_operation"]=proof_id;c["proof_arguments"]=bj::object{};c["uid_path"]=bj::array{"uid"};}return c;
}
 bj::object contracts(){
     auto search=contract(public_id,pub_tool,false,false);
     search["action_success_schema"]=obj_schema({{"success",bj::object{{"const",true}}},
         {"results",bj::object{{"type","array"}}}}, {"success","results"});
     auto read=contract(read_id,read_tool,false,false);
     read["fixed_arguments"]=bj::object{{"name","fixture-read"}};
     read["action_request_schema"]=obj_schema({{"name",text_schema}}, {"name"});
     read["action_success_schema"]=obj_schema({{"success",bj::object{{"const",true}}},{"value",text_schema}}, {"success","value"});
     return {{"catalog_revision",rev},{"issuer",issuer},{"operations",bj::array{
         std::move(search),contract(proof_id,proof_tool,true,false),
         contract(write_id,write_tool,true,true),std::move(read)}}};
 }
struct Temp{std::filesystem::path path;Temp(){char name[]="/tmp/qxs-mcp-test-XXXXXX";const char* made=::mkdtemp(name);if(!made)throw std::runtime_error("mkdtemp");path=made;}~Temp(){std::error_code e;std::filesystem::remove_all(path,e);}};
void put(const std::filesystem::path& path,const bj::object& doc){std::ofstream f(path);f<<bj::serialize(doc);f.close();check(bool(f)&&::chmod(path.c_str(),0600)==0,"protected fixture file");}
bj::object policy_doc(const Temp& t){
    bj::array accounts{bj::object{{"id","agent"},{"master","agent"},{"exchange","bitget"},{"uid","123"},{"profile","uta-agent-hub"},{"environment","live"}}};
    bj::array refs{bj::object{{"ref","agent-ref"},{"account","agent"}}};
    bj::array credentials{bj::object{{"id","oauth"},{"account","agent"},{"generation",1},{"file",(t.path/"token.json").string()},{"effects",bj::array{"read","trade"}}}};
     bj::array grants{bj::object{{"operation",public_id},{"effect","read"}},bj::object{{"operation",proof_id},{"effect","read"},{"account_ref","agent-ref"},{"credential","oauth"}},bj::object{{"operation",write_id},{"effect","trade"},{"account_ref","agent-ref"},{"credential","oauth"}},
         bj::object{{"operation",read_id},{"effect","read"}}};
    bj::array principals{bj::object{{"id","operator"},{"uid",static_cast<std::uint32_t>(::geteuid())},{"grants",std::move(grants)}}};
    return {{"accounts",std::move(accounts)},{"account_refs",std::move(refs)},{"credentials",std::move(credentials)},{"principals",std::move(principals)}};
}
std::shared_ptr<const ac::Policy> load(const Temp& t,const bj::object& p){put(t.path/"policy.json",p);auto loaded=ac::Policy::load(t.path/"policy.json");check(loaded.has_value(),"policy load");return std::make_shared<const ac::Policy>(std::move(*loaded));}
struct Fake final:ex::Transport{
     int init=0,proof=0,writes=0,reads=0,requests=0;bool private_mode=false,wrong_uid=false,changed=false,lost=false,deny=false;
     bj::object action_output{{"success",true},{"value","0.012345678901234567890"}};
     bj::object search_output{{"success",true},{"results",bj::array{}}};
    void request_stop()noexcept override{}
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        ++requests;check(p.origin=="https://agent.bitget.com"&&p.path=="/mcp","fixed hosted endpoint");
        const auto token=std::ranges::find_if(p.headers,[](const auto& h){return h.first=="Authorization";});
        check(private_mode?(token!=p.headers.end()&&token->second=="Bearer fixture-A"):token==p.headers.end(),"auth boundary");
        if(deny){done(ex::WireResponse{401,{},"",0});return {};}
        if(p.method==cat::Method::delete_){done(ex::WireResponse{204,{},"",0});return {};}
        auto m=bj::parse(p.body).as_object();auto method=m.at("method").as_string();bj::object result;std::vector<std::pair<std::string,std::string>> headers{{"Content-Type","application/json"}};
        if(method=="initialize"){++init;result={{"protocolVersion","2025-11-25"},{"capabilities",bj::object{{"tools",bj::object{}}}},{"serverInfo",bj::object{{"name","fixture"},{"version","1"}}}};headers.emplace_back("Mcp-Session-Id","fixture-session");}
        else if(method=="notifications/initialized"){done(ex::WireResponse{202,{},"",0});return {};}
         else if(method=="tools/list"){auto w=write_tool;if(changed)w["description"]="changed";result={{"tools",bj::array{pub_tool,proof_tool,w,read_tool}}};}
        else if(method=="tools/call"){
            auto params=m.at("params").as_object();const auto name=params.at("name").as_string();result={{"content",bj::array{bj::object{{"type","text"},{"text","fixture"}}}}};
            if(name=="fixture.identity"){++proof;result["structuredContent"]=bj::object{{"uid",wrong_uid?"124":"123"}};}
             else if(name=="search"){++reads;result["structuredContent"]=search_output;}
             else if(name=="read"){++reads;result["structuredContent"]=action_output;}
             else if(name=="write"){++writes;check(params.at("arguments").as_object().at("name")=="fixture-order","exact selector");if(lost){done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::possibly_sent}));return {};}}
            else throw std::runtime_error("unknown tool dispatched");
        }else throw std::runtime_error("unexpected method");
        auto body=bj::serialize(bj::object{{"jsonrpc","2.0"},{"id",m.at("id")},{"result",result}});
        done(ex::WireResponse{200,std::move(headers),std::move(body),0});return {};
    }
};
}
int main(){try{
     auto parsed=ac::McpContracts::parse(bj::serialize(contracts()),rev);check(parsed&&parsed->operations.size()==4,"review registry");
    auto bad=contracts();bad["catalog_revision"]="obsolete";check(!ac::McpContracts::parse(bj::serialize(bad),rev),"revision pin");
     bad=contracts();bad.at("operations").as_array()[2].as_object()["fixed_arguments"]=bj::object{};check(!ac::McpContracts::parse(bj::serialize(bad),rev),"generic write selector required");
     bad=contracts();bad.at("operations").as_array()[2].as_object()["fixed_arguments"]=bj::object{{"symbol","BTC"}};
     check(!ac::McpContracts::parse(bj::serialize(bad),rev),"pinning a field other than the selector is insufficient");
     bad=contracts();bad.at("operations").as_array()[2].as_object().erase("action_success_schema");
     check(!ac::McpContracts::parse(bj::serialize(bad),rev),"action response schema required");
    bad=contracts();bad.at("operations").as_array()[2].as_object()["effect"]="read";check(!ac::McpContracts::parse(bj::serialize(bad),rev),"write cannot be read");
    Temp t;auto expiry=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()+3600;
    bj::object token{{"format","QXG-BITGET-AGENT-OAUTH-1"},{"resource","https://agent.bitget.com/mcp"},{"issuer",issuer},{"client_id","fixture-client"},{"account_uid","123"},{"scope","fixture"},{"access_token","fixture-A"},{"refresh_token","fixture-R"},{"expires_at",expiry}};put(t.path/"token.json",token);
    auto doc=policy_doc(t);auto policy=load(t,doc);ac::PolicySlot slot(policy);auto journal=ac::CommandJournal::open(t.path/"journal.sqlite");check(journal.has_value(),"durable journal");
    auto limiter=std::make_shared<ex::RateLimiter>();Fake fake;auto call=[&](ac::McpInvocation invocation){return ac::execute_mcp(*parsed,invocation,slot,fake,limiter,journal->get(),{ex::Clock::now()+10s,{}},4U*1024U*1024U);};
     const ac::McpInvocation search{policy,"operator","","",public_id,{{"query","BTC"}}};
     auto pub=call(search);check(pub.result.status==g::Status::ok&&fake.reads==1,"search uses published request schema");
     auto forbidden=search;forbidden.principal="wrong";
     auto denied=call(forbidden);check(denied.result.status==g::Status::access_denied&&fake.init==1,"principal denial before dispatch");
     fake.search_output.erase("results");
     pub=call(search);
     check(pub.result.status==g::Status::schema_mismatch&&pub.result.payload,"invalid search payload preserves RAW");
     const ac::McpInvocation read{policy,"operator","","",read_id,{{"name","fixture-read"}}};
     auto read_result=call(read);
     check(read_result.result.status==g::Status::ok&&read_result.result.payload&&
         read_result.result.payload->raw.find("0.012345678901234567890")!=std::string::npos,"reviewed action preserves RAW");
     fake.action_output["value"]=42;
     read_result=call(read);
     check(read_result.result.status==g::Status::schema_mismatch&&read_result.result.payload,"bad action data returns RAW with schema mismatch");
     fake.action_output={{"success",false},{"error","fixture provider reject"}};
     read_result=call(read);
     check(read_result.result.status==g::Status::exchange_rejected&&read_result.result.payload,"action failure without MCP isError");
     fake.private_mode=true;
     const ac::McpInvocation identity{policy,"operator","agent-ref","",proof_id,{}};
     auto verified=call(identity);
     check(verified.result.status==g::Status::ok&&verified.result.payload&&fake.proof==1&&
           verified.result.payload->raw.find(R"("uid":"123")")!=std::string::npos,"deliver the checked identity response without a second call");
     fake.wrong_uid=true;
     verified=call(identity);
     check(verified.result.status==g::Status::auth_failed&&!verified.result.payload&&fake.proof==2,"no RAW for a failed identity proof");
     fake.wrong_uid=false;
     ac::McpInvocation trade{policy,"operator","agent-ref","command-1",write_id,{{"name","fixture-order"},{"symbol","BTC"}}};
     auto invalid=trade;invalid.arguments["name"]="other";auto result=call(invalid);check(result.result.status==g::Status::invalid_request&&fake.writes==0,"selector deny");
     invalid=trade;invalid.arguments["symbol"]="elsewhere";result=call(invalid);
     check(result.result.status==g::Status::invalid_request&&fake.writes==0,"action schema runs before dispatch");
    fake.wrong_uid=true;result=call(trade);check(result.result.status==g::Status::auth_failed&&fake.writes==0,"account UID proof denies write");fake.wrong_uid=false;
    fake.changed=true;result=call(trade);check(result.result.delivery==g::DeliveryState::not_sent&&fake.writes==0,"changed descriptor denies write");fake.changed=false;trade.command_id="command-2";
    result=call(trade);check(result.command_state==g::CommandState::unknown_outcome&&result.result.payload&&fake.writes==1,"ACK not financial evidence");
     auto replay=trade;replay.arguments=bj::object{{"symbol","BTC"},{"name","fixture-order"}};result=call(replay);check(result.command_state==g::CommandState::unknown_outcome&&fake.writes==1,"durable canonical replay no dispatch");
    replay.arguments["symbol"]="ETH";result=call(replay);check(result.result.status==g::Status::command_conflict&&fake.writes==1,"durable conflict");
    trade.command_id="command-3";fake.lost=true;result=call(trade);check(result.command_state==g::CommandState::unknown_outcome&&fake.writes==2,"lost ACK unknown");result=call(trade);check(fake.writes==2&&result.command_state==g::CommandState::unknown_outcome,"no lost ACK retry");
    auto page=(*journal)->recovery_page({},20);check(page&&page->size()==2,"two unresolved writes only");for(const auto& item:*page)check(item.operation_id==write_id&&item.reconciliation_ref.size()==64&&item.uid=="123","safe metadata");
    auto revoked=doc;revoked.at("principals").as_array()[0].as_object().at("grants").as_array().erase(revoked.at("principals").as_array()[0].as_object().at("grants").as_array().begin()+1);
    auto next=load(t,revoked);check(slot.publish(policy,next),"revoke proof grant");trade.command_id="command-4";result=call(trade);check(result.result.status==g::Status::access_denied&&fake.writes==2,"revoked proof blocks trade");
    token["expires_at"]=expiry-7200;put(t.path/"token.json",token);auto expired=load(t,doc);ac::PolicySlot expired_slot(expired);trade.admitted=expired;result=ac::execute_mcp(*parsed,trade,expired_slot,fake,limiter,journal->get(),{ex::Clock::now()+10s,{}},4U*1024U*1024U);check(result.result.status==g::Status::auth_required&&fake.writes==2,"expired OAuth never dispatched");
    std::cout<<"MCP ACL, UID proof, exact selectors, OAuth binding, replay and unknown outcome passed\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
