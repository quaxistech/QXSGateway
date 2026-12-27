#include "access/service.hpp"
#include "exchanges/bingx/private_rest.hpp"
#include "exchanges/bitget/private_rest.hpp"
#include "exchanges/bybit/private_rest.hpp"
#include <boost/json.hpp>
#include "exchanges/registry.hpp"
#include <qxs/encoding.hpp>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <map>
#include <fstream>
#include <thread>
#include <vector>
namespace g=quaxis::gateway;namespace ex=g::execution;namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
    constexpr auto fixture_operation="binance.fixture.write";
    constexpr auto fixture_reconcile="binance.fixture.reconcile";
    std::expected<std::string,g::Status> signature(qxs::crypto::ByteView key,std::string_view timestamp,std::string_view method,std::string_view target,std::string_view body){
        // Synthetic fixture protocol only; NOT an exchange signature scheme.
        const auto bytes=std::string(method)+"\n"+std::string(target)+"\n"+std::string(timestamp)+"\n"+std::string(body);
        auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,key,qxs::encoding::bytes(bytes));
        if(!mac)return std::unexpected(g::Status::auth_failed);
        auto hex=qxs::encoding::hex_encode(*mac);if(!hex)return std::unexpected(g::Status::auth_failed);return std::move(*hex);
    }
    // Только synthetic wire contract: не используется ни одной реальной биржей.
    constexpr auto ws_write="binance.fixture.ws.write";
    constexpr auto ws_stream="binance.fixture.ws.stream";
    constexpr auto ws_rpc_profile="fixture-ws-rpc";
    constexpr auto ws_stream_profile="fixture-ws-stream";
    constexpr auto fixture_source="https://fixture.invalid/";
    std::string get_text(const bj::object& o,const char* key){const auto* v=o.if_contains(key);return v&&v->is_string()?std::string(v->as_string()):std::string{};}
    std::shared_ptr<const g::access::PrivateWsSessionContract> auth_contract(const char* profile){
        auto c=std::make_shared<g::access::PrivateWsSessionContract>();
        c->exchange="binance";c->profile=profile;c->revision="binance-fixture-r1";c->time_operation="binance.spot.market.time";c->time_profile="spot-v3";
        c->environment=g::Environment::live;c->auth=g::catalog::SessionAuth::signed_login;c->max_sample_age=30s;c->max_uncertainty=2s;
        if(std::string_view(profile)==ws_stream_profile){
            c->auth=g::catalog::SessionAuth::oauth;c->max_sample_age=1500ms;
            c->provision_commands.insert("binance.fixture.session.issue");
            // Upgrade-only протокол также подписывает каждую подписку.
            // Renewal через 4s требует refresh более старого clock sample.
            c->sign_command=[](const g::OperationIdentity&,const ex::WsWireCommand& cmd,qxs::crypto::ByteView material,g::access::SigningTime time)
                ->std::expected<std::string,g::Status>{
                auto obj=bj::parse(cmd.message).as_object();auto timestamp=std::to_string(time.timestamp_ms);
                auto mac=signature(material,timestamp,"WS",get_text(obj,"method"),get_text(obj,"id")+":"+get_text(obj,"ref"));
                if (!mac) {
                    return std::unexpected(mac.error());
                }
                obj["timestamp"] = timestamp;
                obj["mac"] = *mac;
                return bj::serialize(obj);
            };
            c->provision_http.emplace("binance.fixture.session",g::access::SessionHttpRule{
                [](const g::catalog::PreparedHttp& p,qxs::crypto::ByteView material)->std::expected<g::access::SignedFields,g::Status>{
                    auto mac=signature(material,"session","GET",p.target(),{});if(!mac)return std::unexpected(mac.error());
                    return g::access::SignedFields{p.query,p.body,{{"X-Fixture-Mac",*mac}}};
                }});
            c->provision=[](std::shared_ptr<const qxs::crypto::Secret>,g::access::SessionProviderServices services)
                ->std::expected<ex::WsUpgradePoll,g::Status>{
                struct Poll {
                    std::uint64_t token=0;bool issued=false;std::string command_id;
                    std::optional<std::future<g::access::SessionHttpReply>> pending;
                    std::optional<std::future<g::access::SessionCommandReply>> issue;
                };
                auto poll=std::make_shared<Poll>();
                return ex::WsUpgradePoll([poll,http=std::move(services.http),command=std::move(services.command)](std::uint64_t token,ex::Clock::time_point deadline,std::stop_token stop)
                    ->std::expected<std::optional<ex::WsUpgradeGrant>,g::Status>{
                    if(stop.stop_requested()||ex::Clock::now()>=deadline)return std::unexpected(g::Status::timeout);
                    if(poll->token!=token){poll->token=token;poll->pending.reset();poll->issue.reset();poll->issued=false;poll->command_id.clear();}
                    if(!poll->issued){
                        if(!poll->issue){
                            // Durable namespace must survive a process restart.
                            // Session ID alone would collide with old intents.
                            if(poll->command_id.empty()){
                                auto bytes=qxs::crypto::random_bytes(16);if(!bytes)return std::unexpected(g::Status::unavailable);
                                auto hex=qxs::encoding::hex_encode(*bytes);if(!hex)return std::unexpected(g::Status::unavailable);
                                poll->command_id="session-"+*hex;
                            }
                            auto f=command("binance.fixture.session.issue",bj::serialize(bj::object{{"clientId",poll->command_id}}),poll->command_id,{deadline,stop});
                            if(!f){if(f.error()==g::Status::overloaded||f.error()==g::Status::rate_limited)return std::optional<ex::WsUpgradeGrant>{};return std::unexpected(f.error());}
                            poll->issue.emplace(std::move(*f));return std::optional<ex::WsUpgradeGrant>{};
                        }
                        if(poll->issue->wait_for(0ms)!=std::future_status::ready)return std::optional<ex::WsUpgradeGrant>{};
                        auto issued=poll->issue->get();poll->issue.reset();
                        if(issued.result.command_state==g::CommandState::confirmed&&issued.result.result.status==g::Status::ok&&issued.result.result.payload){poll->issued=true;}
                        else if(issued.result.result.delivery==g::DeliveryState::not_sent&&
                            (issued.result.result.status==g::Status::overloaded||issued.result.result.status==g::Status::rate_limited)){
                            // Only proven no-send permits a new intent. Lost
                            // response/unknown outcome never starts another issue.
                            poll->command_id.clear();return std::optional<ex::WsUpgradeGrant>{};
                        }else return std::unexpected(issued.result.result.status==g::Status::ok?g::Status::auth_failed:issued.result.result.status);
                    }
                    if(!poll->pending){
                        auto f=http("binance.fixture.session",bj::serialize(bj::object{{"clientId",std::to_string(token)}}),{deadline,stop});
                        if(!f){if(f.error()==g::Status::overloaded||f.error()==g::Status::rate_limited)return std::optional<ex::WsUpgradeGrant>{};return std::unexpected(f.error());}
                        poll->pending.emplace(std::move(*f));return std::optional<ex::WsUpgradeGrant>{};
                    }
                    if(poll->pending->wait_for(0ms)!=std::future_status::ready)return std::optional<ex::WsUpgradeGrant>{};
                    auto reply=poll->pending->get();poll->pending.reset();
                    if(!reply.outcome||reply.outcome->status!=200)return std::unexpected(g::Status::auth_required);
                    boost::system::error_code ec;auto value=bj::parse(reply.outcome->body,ec);
                    if(ec||!value.is_object())return std::unexpected(g::Status::auth_failed);
                    auto proof=get_text(value.as_object(),"grant");if(proof.empty())return std::unexpected(g::Status::auth_failed);
                    return std::optional<ex::WsUpgradeGrant>{ex::WsUpgradeGrant{"/fixture-"+std::to_string(token),
                        {{"Authorization","Bearer "+proof}},ex::Clock::now()+4s}};
                });
            };return c;
        }
        c->login=[profile](qxs::crypto::ByteView key,g::access::SigningTime time,std::uint64_t token)->std::expected<ex::WsLoginRequest,g::Status>{
            auto timestamp=std::to_string(time.timestamp_ms);auto correlation=std::to_string(token);
            auto mac=signature(key,timestamp,"LOGIN",profile,correlation);if(!mac)return std::unexpected(mac.error());
            return ex::WsLoginRequest{token,bj::serialize(bj::object{{"method","LOGIN"},{"id",correlation},{"timestamp",timestamp},{"mac",*mac}}),correlation,60s};
        };
        c->classify_login=[](const ex::WsLoginRequest& request,std::string_view bytes,bool text){
            if(!text)return ex::WsFrameClass::unrelated;
            boost::system::error_code ec;auto v=bj::parse(bytes,ec);if(ec||!v.is_object())return ex::WsFrameClass::malformed;
            const auto& o=v.as_object();if(get_text(o,"id")!=request.correlation)return ex::WsFrameClass::unrelated;
            return get_text(o,"kind")=="login"&&get_text(o,"status")=="ok"?ex::WsFrameClass::ack:ex::WsFrameClass::nack;
        };
        return c;
    }
    ex::WsOperationContract operation_contract(bool write){
        ex::WsOperationContract c;c.identity.id=write?ws_write:ws_stream;c.identity.exchange="binance";
        c.identity.profile=write?ws_rpc_profile:ws_stream_profile;c.identity.catalog_revision="binance-fixture-r1";
        c.identity.environment=g::Environment::live;c.identity.access=g::Access::private_account;
        c.identity.kind=write?g::OperationKind::websocket_rpc:g::OperationKind::websocket_subscription;
        c.identity.effect=write?g::Effect::write:g::Effect::read;
        c.prepare=[write](std::string_view params,std::uint64_t token,bool remove)->std::expected<ex::WsWireCommand,g::Status>{
            boost::system::error_code ec;auto v=bj::parse(params,ec);if(ec||!v.is_object())return std::unexpected(g::Status::invalid_request);
            const auto& o=v.as_object();const auto cid=get_text(o,write?"clientId":"topic");const auto mode=get_text(o,"mode");
            if(!g::valid_identifier(cid)||(write?(remove||o.size()!=2||(mode!="ok"&&mode!="unknown"&&mode!="reject")):(o.size()!=1||cid!="binary")))return std::unexpected(g::Status::invalid_request);
            auto id=std::to_string(token);
            return ex::WsWireCommand{token,bj::serialize(bj::object{{"method",write?"WRITE":remove?"PRIVATE_UNSUB":"PRIVATE_SUB"},{"id",id},{"ref",cid},{"mode",mode}}),cid,remove};
        };
        c.classify=[write](const ex::WsWireCommand& cmd,std::string_view raw,bool text){
            if(!text){if(write||cmd.unsubscribe)return ex::WsFrameClass::unrelated;
                return raw.size()==3&&raw[0]=='\0'&&static_cast<unsigned char>(raw[1])==255U?ex::WsFrameClass::snapshot:ex::WsFrameClass::malformed;}
            boost::system::error_code ec;auto v=bj::parse(raw,ec);if(ec||!v.is_object())return ex::WsFrameClass::malformed;
            const auto& o=v.as_object();if(get_text(o,"id")!=std::to_string(cmd.token))return ex::WsFrameClass::unrelated;
            const auto status=get_text(o,"status");if(get_text(o,"ref")!=cmd.correlation)return ex::WsFrameClass::malformed;
            if(!write)return status=="ok"?ex::WsFrameClass::ack:ex::WsFrameClass::nack;
            return status=="ok"?ex::WsFrameClass::rpc_success:status=="reject"?ex::WsFrameClass::rpc_rejected:ex::WsFrameClass::rpc_unknown;
        };
        if(write){
            c.reconciliation_ref=[](std::string_view params,std::string_view cid)->std::expected<std::string,g::Status>{
                boost::system::error_code ec;auto v=bj::parse(params,ec);if(ec||!v.is_object()||get_text(v.as_object(),"clientId")!=cid)return std::unexpected(g::Status::invalid_request);return std::string(cid);};
            c.evidence=[](std::string_view raw,bool binary){if(binary)return g::CommandState::unknown_outcome;
                boost::system::error_code ec;auto v=bj::parse(raw,ec);if(ec||!v.is_object())return g::CommandState::unknown_outcome;
                const auto proof=get_text(v.as_object(),"terminal");return proof=="confirmed"?g::CommandState::confirmed:proof=="rejected"?g::CommandState::rejected:g::CommandState::unknown_outcome;};
        }
        return c;
    }
    g::catalog::ProtocolProfile fixture_profile(bool rpc){
        namespace cat=g::catalog;using QA=cat::QuotaAction;using Scope=cat::Scope;
        cat::ProtocolProfile p;p.id=rpc?ws_rpc_profile:ws_stream_profile;p.endpoint=std::string("wss://fixture.invalid/")+p.id;p.source=fixture_source;
        p.protocol=rpc?cat::Protocol::websocket_rpc:cat::Protocol::websocket_stream;p.encoding=rpc?cat::FrameEncoding::json:cat::FrameEncoding::json_sbe;
        p.auth=rpc?cat::SessionAuth::signed_login:cat::SessionAuth::oauth;p.heartbeat=cat::Heartbeat::websocket_control;p.access=g::Access::private_account;
        p.quotas.push_back({QA::connect,{{{"local.fixture.ws.connect",Scope::ip,100,1,1s}},{{"local.fixture.ws.connections",Scope::account,8,1}}},fixture_source});
        p.quotas.push_back({QA::login,{{{"local.fixture.ws.login",Scope::account,100,1,1s}},{}},fixture_source});
        if(rpc)p.quotas.push_back({QA::rpc,{{{"local.fixture.account",Scope::account,3,1,60s}},{}},fixture_source});
        else{
            p.quotas.push_back({QA::subscribe,{{{"local.fixture.ws.subscription",Scope::account,100,1,1s}},{{"local.fixture.ws.channels",Scope::account,8,1}}},fixture_source});
            p.quotas.push_back({QA::unsubscribe,{{{"local.fixture.ws.subscription",Scope::account,100,1,1s}},{}},fixture_source});
        }
        return p;
    }
    class Http final:public ex::Transport{
        std::atomic<unsigned> dispatches_{0},retry_reads_{0};
        std::filesystem::path clock_disabled_,bingx_examples_;
        std::atomic<bool> stopping_{false};
        std::mutex slow_mutex_;
        std::vector<std::jthread> slow_;
    public:
        Http(std::filesystem::path clock_disabled,std::filesystem::path bingx_examples):
            clock_disabled_(std::move(clock_disabled)),bingx_examples_(std::move(bingx_examples)){}
        ~Http()override{request_stop();}
        std::expected<void,ex::WireFailure> send(const g::catalog::PreparedHttp& p,ex::Clock::time_point deadline,std::stop_token stop,Completion done)override{
            if(p.identity.exchange=="bingx"){
                const bool demo=p.identity.environment==g::Environment::demo;
                if(p.origin!=(demo?"https://open-api-vst.bingx.com":"https://open-api.bingx.com")||
                   p.method!=g::catalog::Method::get||!p.body.empty())
                    return std::unexpected(ex::WireFailure{g::Status::config_error});
                if(p.identity.id==(demo?"bingx.vst.market.time":"bingx.swap.market.time")){
                    if(!p.headers.empty()||!p.query.empty())return std::unexpected(ex::WireFailure{g::Status::invalid_request});
                    const auto now=std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    done(ex::WireResponse{200,{},bj::serialize(bj::object{{"code",0},{"msg",""},{"data",bj::object{{"serverTime",now}}}}),0L});return {};
                }
                auto prefix=std::string_view(p.query);
                const auto split=prefix.rfind("&signature=");
                const auto expected_key=demo?"fixture-vst-key":"fixture-swap-key";
                if(split==prefix.npos||p.headers!=std::vector<std::pair<std::string,std::string>>{{"X-BX-APIKEY",expected_key}})
                    return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,
                    qxs::encoding::bytes(demo?"fixture-vst-secret":"fixture-swap-secret"),qxs::encoding::bytes(prefix.substr(0,split)));
                if(!mac)return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                auto hex=qxs::encoding::hex_encode(*mac);
                if(!hex||prefix.substr(split+11)!=*hex)return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                if(std::filesystem::exists(clock_disabled_.parent_path()/"signed-throttle")){
                    done(ex::WireResponse{429,{{"Retry-After","120"},{"Set-Cookie","fixture-private"}},
                        R"({"code":100410,"msg":"slow down"})",0L});return {};
                }
                auto fixture=p.identity.id.substr(6);
                std::ranges::replace(fixture,'.','-');
                std::ifstream input(bingx_examples_/(fixture+".success.json"),std::ios::binary);
                if(!input)return std::unexpected(ex::WireFailure{g::Status::config_error});
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},
                    {std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>()},0L});return {};
            }
            // Hosted MCP fixture: production IPC, ACL, transport and parser.
            // Это синтетический инструмент, не дескриптор биржи.
            if(p.identity.id=="mcp.internal"){
                if(p.origin!="https://agent.bitget.com"||p.path!="/mcp"||!p.query.empty()||
                   std::ranges::any_of(p.headers,[](const auto& h){return h.first=="Authorization";}))
                    return std::unexpected(ex::WireFailure{g::Status::access_denied});
                if(p.method==g::catalog::Method::delete_){done(ex::WireResponse{204,{},"",0L});return {};}
                auto obj=bj::parse(p.body).as_object();const auto method=get_text(obj,"method");
                bj::object value;std::vector<std::pair<std::string,std::string>> headers{{"Content-Type","application/json"}};
                if(method=="initialize"){
                    value={{"protocolVersion","2025-11-25"},{"capabilities",bj::object{{"tools",bj::object{}}}},{"serverInfo",bj::object{{"name","fixture"},{"version","1"}}}};
                    headers.emplace_back("Mcp-Session-Id","fixture-mcp-session");
                }else if(method=="notifications/initialized"){done(ex::WireResponse{202,{},"",0L});return {};}
                else if(method=="tools/list"){
                    auto tool=bj::parse(R"({"name":"search","inputSchema":{"type":"object","properties":{"symbol":{"type":"string"}},"required":["symbol"],"additionalProperties":false}})");
                    value={{"tools",bj::array{std::move(tool)}}};
                }else if(method=="tools/call"){
                    if(std::filesystem::exists(clock_disabled_.parent_path()/"mcp-throttle")){
                        done(ex::WireResponse{429,{{"Retry-After","60"}},"",0L});return {};
                    }
                    const auto& params=obj.at("params").as_object();
                    if(get_text(params,"name")!="search"||get_text(params.at("arguments").as_object(),"symbol")!="BTC")return std::unexpected(ex::WireFailure{g::Status::invalid_request});
                    value={{"content",bj::array{bj::object{{"type","text"},{"text","fixture-mcp-response"}}}}};
                    value["structuredContent"]=bj::object{{"symbol","BTC"}};
                }else return std::unexpected(ex::WireFailure{g::Status::unsupported_operation});
                done(ex::WireResponse{200,std::move(headers),bj::serialize(bj::object{{"jsonrpc","2.0"},{"id",obj.at("id")},{"result",value}}),0L});return {};
            }
            if(p.identity.id==fixture_operation){
                if(p.identity.access!=g::Access::private_account||p.method!=g::catalog::Method::post||p.path!="/api/v3/qxg-fixture-write"||!p.query.empty()||p.content_type!="application/json")return std::unexpected(ex::WireFailure{g::Status::config_error});
                std::string timestamp,mac;
                for(const auto& [name,value]:p.headers){if(name=="X-Fixture-Timestamp")timestamp=value;if(name=="X-Fixture-Mac")mac=value;}
                if(timestamp.empty()||mac.empty())return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                std::string key_name;
                for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                    auto expected=signature(qxs::encoding::bytes(key),timestamp,"POST",p.target(),p.body);
                    if(expected&&*expected==mac)key_name=std::string(1,std::string_view(key).back());
                }
                if(key_name.empty())return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                const auto parsed=bj::parse(p.body);const auto& obj=parsed.as_object();
                if(obj.at("amount").as_string()!="0.00000000000000000001"&&obj.at("amount").as_string()!="0.00000000000000000002")return std::unexpected(ex::WireFailure{g::Status::invalid_request});
                const auto mode=obj.at("mode").as_string();
                if(mode=="not-sent")return std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::not_sent});
                const auto dispatch=++dispatches_;
                if(mode=="unknown"){done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::possibly_sent}));return {};}
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"serverTime",1700000000000LL},{"dispatch",dispatch},{"key",key_name},{"clientId",obj.at("clientId")}}),0L});return {};
            }
            if(p.identity.id=="binance.fixture.session.issue"){
                if(p.identity.effect!=g::Effect::credential||p.method!=g::catalog::Method::post||p.path!="/api/v3/qxg-fixture-session-issue"||
                    !p.query.empty()||p.content_type!="application/json")return std::unexpected(ex::WireFailure{g::Status::config_error});
                std::string timestamp,mac;
                for(const auto& [name,value]:p.headers){if(name=="X-Fixture-Timestamp")timestamp=value;if(name=="X-Fixture-Mac")mac=value;}
                bool verified=false;
                for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                    auto expected=signature(qxs::encoding::bytes(key),timestamp,"POST",p.target(),p.body);if(expected&&*expected==mac)verified=true;}
                auto obj=bj::parse(p.body).as_object();const auto cid=get_text(obj,"clientId");
                if(!verified||timestamp.empty()||!cid.starts_with("session-"))return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                if(std::filesystem::exists(clock_disabled_.parent_path()/"session-stall")){
                    try{
                        std::lock_guard lock(slow_mutex_);
                        if(slow_.size()>=16)return std::unexpected(ex::WireFailure{g::Status::overloaded});
                        slow_.emplace_back([this,deadline,stop,done=std::move(done)](std::stop_token cancelled)mutable{
                            while(!stop.stop_requested()&&!cancelled.stop_requested()&&
                                !stopping_.load(std::memory_order_acquire)&&ex::Clock::now()<deadline){
                                std::this_thread::sleep_for(10ms);
                            }
                            done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent}));
                        });
                        return {};
                    }catch(...){return std::unexpected(ex::WireFailure{g::Status::overloaded});}
                }
                if(std::filesystem::exists(clock_disabled_.parent_path()/"session-drop")){
                    done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::possibly_sent}));return {};
                }
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},R"({"serverTime":1700000000000})",0L});return {};
            }
            if(p.identity.id=="binance.fixture.session"){
                if(p.identity.access!=g::Access::private_account||p.method!=g::catalog::Method::get||p.path!="/api/v3/qxg-fixture-session"||!p.query.starts_with("clientId="))
                    return std::unexpected(ex::WireFailure{g::Status::config_error});
                std::string mac;for(const auto& [name,value]:p.headers)if(name=="X-Fixture-Mac")mac=value;
                for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                    auto material=qxs::encoding::bytes(key);auto expected=signature(material,"session","GET",p.target(),{});
                    if(expected&&*expected==mac){
                        auto proof=signature(material,p.query.substr(9),"UPGRADE",ws_stream_profile,"");
                        if(!proof)return std::unexpected(ex::WireFailure{proof.error()});
                        done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"grant",*proof}}),0L});return {};
                    }
                }
                return std::unexpected(ex::WireFailure{g::Status::auth_failed});
            }
            if(p.identity.id==fixture_reconcile){
                if(p.identity.access!=g::Access::private_account||p.method!=g::catalog::Method::get||p.path!="/api/v3/qxg-fixture-reconcile"||!p.query.starts_with("clientId=")||!p.body.empty())return std::unexpected(ex::WireFailure{g::Status::config_error});
                std::string timestamp,mac;
                for(const auto& [name,value]:p.headers){if(name=="X-Fixture-Timestamp")timestamp=value;if(name=="X-Fixture-Mac")mac=value;}
                if(timestamp.empty()||mac.empty())return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                const auto ref=p.query.substr(9);bool verified=false;
                for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                    auto expected=signature(qxs::encoding::bytes(key),timestamp,"GET",p.target(),{});if(expected&&*expected==mac)verified=true;}
                if(!verified)return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                // Controlled asynchronous hold, only in the synthetic
                // fixture. Transport admission never waits on the worker.
                if(ref.starts_with("fair-")){
                    const auto directory=clock_disabled_.parent_path();
                    if(!g::valid_identifier(ref))return std::unexpected(ex::WireFailure{g::Status::invalid_request});
                    try{
                        std::lock_guard lock(slow_mutex_);
                        if(slow_.size()>=16)return std::unexpected(ex::WireFailure{g::Status::overloaded});
                        {std::ofstream marker(directory/("started-"+ref));if(!marker)return std::unexpected(ex::WireFailure{g::Status::unavailable});}
                        slow_.emplace_back([this,directory,ref,deadline,stop,done=std::move(done)](std::stop_token cancelled)mutable{
                            const auto end=std::min(deadline,ex::Clock::now()+12s);
                            while(std::filesystem::exists(directory/"hold-private")&&!stop.stop_requested()&&!cancelled.stop_requested()&&
                                !stopping_.load(std::memory_order_acquire)&&ex::Clock::now()<end)std::this_thread::sleep_for(10ms);
                            if(stop.stop_requested()||cancelled.stop_requested()||stopping_.load(std::memory_order_acquire)||ex::Clock::now()>=end){
                                done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent}));return;}
                            done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"clientId",ref},{"terminal","unknown"}}),0L});
                        });return {};
                    }catch(...){return std::unexpected(ex::WireFailure{g::Status::overloaded});}
                }
                // Контролируемый transient read: повтор требует новой подписи и квоты.
                if(ref=="retry"&&retry_reads_.fetch_add(1)==0){done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::possibly_sent,{},true}));return {};}
                // Контролируемый read fixture: только three известен бирже.
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"clientId",ref},{"terminal",(ref=="three"||ref=="ws-recover")?"confirmed":"unknown"}}),0L});return {};
            }
            if(p.identity.id!="binance.spot.market.time")return std::unexpected(ex::WireFailure{g::Status::unsupported_operation});
            if(std::filesystem::exists(clock_disabled_)){done(ex::WireResponse{200,{},R"({"serverTime":0})",0L});return {};}
            // Сохраняем число, которое нельзя безопасно round-trip через double.
            done(ex::WireResponse{200,{{"Content-Type","application/json"},{"Set-Cookie","do-not-forward"}}," { \"serverTime\" : 1700000000000, \"unknown\":9007199254740993 } \n",1L});return {};
        }
        void request_stop()noexcept override{stopping_.store(true,std::memory_order_release);}
    };
    class Ws final:public ex::WsTransport{
        std::filesystem::path markers_;
        ex::Clock::time_point next_data_{};
        struct Session{std::string profile;bool subscribed=false;std::string key{};};
        std::mutex mutex_;std::condition_variable cv_;std::vector<ex::WsTransportEvent> events_;std::map<std::uint64_t,Session> sessions_;bool dirty_=false;
        void push(ex::WsTransportEvent e){events_.push_back(std::move(e));dirty_=true;cv_.notify_one();}
    public:
        explicit Ws(std::filesystem::path markers):markers_(std::move(markers)){}
        bool connect(std::uint64_t id,const g::catalog::ProtocolProfile& profile)override{
            std::lock_guard lock(mutex_);sessions_.emplace(id,Session{profile.id,false});push({ex::WsEventKind::opened,id,1});return true;}
        bool connect_authenticated(std::uint64_t id,const g::catalog::ProtocolProfile& profile,const ex::WsUpgradeGrant* grant)override{
            if(profile.id==ws_rpc_profile)return !grant&&connect(id,profile);
            if(profile.id!=ws_stream_profile||!grant||!ex::valid_upgrade_grant(*grant,ex::Clock::now())||
                grant->suffix!="/fixture-"+std::to_string(id)||grant->headers.size()!=1||grant->headers.front().first!="Authorization")return false;
            std::string key_name;
            for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                auto expected=signature(qxs::encoding::bytes(key),std::to_string(id),"UPGRADE",ws_stream_profile,"");
                if(expected&&grant->headers.front().second=="Bearer "+*expected)key_name=std::string(1,std::string_view(key).back());
            }
            if(key_name.empty())return false;
            std::lock_guard lock(mutex_);sessions_.emplace(id,Session{profile.id,false,std::move(key_name)});
            push({ex::WsEventKind::opened,id,1});return true;
        }
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point)override{
            std::lock_guard lock(mutex_);auto session=sessions_.find(id);if(session==sessions_.end())return false;
            const auto v=bj::parse(bytes);const auto& o=v.as_object();push({ex::WsEventKind::sent,id,token});
            if(o.contains("op")){
                const auto op=get_text(o,"op");
                if(op!="subscribe"&&op!="unsubscribe")return false;
                const auto& arg=o.at("args").as_array().at(0);
                bj::object ack;
                if(session->second.profile=="v5-ws-spot"&&arg=="tickers.BTCUSDT")
                    ack={{"req_id",o.at("req_id")},{"op",op},{"success",true}};
                else if(session->second.profile=="uta-ws-public"&&arg.at("topic")=="ticker")
                    ack={{"event",op},{"arg",arg}};
                else return false;
                session->second.subscribed=op=="subscribe";
                push({ex::WsEventKind::message,id,1,bj::serialize(ack)});return true;
            }
            auto method=o.at("method").as_string();
            if(session->second.profile==ws_rpc_profile||session->second.profile==ws_stream_profile){
                auto& state=session->second;const auto request_id=get_text(o,"id");
                if(method=="LOGIN"){
                    if(std::filesystem::exists(markers_/"login-drop"))return true;
                    if(std::filesystem::exists(markers_/"login-nack")){
                        push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",request_id},{"kind","login"},{"status","reject"}})});return true;
                    }
                    const auto timestamp=get_text(o,"timestamp");const auto mac=get_text(o,"mac");
                    for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                        auto expected=signature(qxs::encoding::bytes(key),timestamp,"LOGIN",state.profile,request_id);
                        if(expected&&*expected==mac)state.key=std::string(1,std::string_view(key).back());
                    }
                    push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",request_id},{"kind","login"},{"status",state.key.empty()?"reject":"ok"}})});return true;
                }
                if(state.key.empty())return false;
                const auto ref=get_text(o,"ref");const auto mode=get_text(o,"mode");
                if(method=="WRITE"&&state.profile==ws_rpc_profile){
                    if(mode=="unknown"){push({ex::WsEventKind::disconnected,id,1});return true;}
                    push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",request_id},{"ref",ref},{"key",state.key},{"status",mode=="reject"?"reject":"ok"},{"terminal",mode=="reject"?"rejected":"confirmed"}})});return true;
                }
                if(state.profile!=ws_stream_profile||(method!="PRIVATE_SUB"&&method!="PRIVATE_UNSUB"))return false;
                const auto timestamp=get_text(o,"timestamp");const auto mac=get_text(o,"mac");
                auto expected=signature(qxs::encoding::bytes("fixture-key-"+state.key),timestamp,"WS",std::string_view(method),request_id+":"+ref);
                if(timestamp.empty()||!expected||*expected!=mac)return false;
                state.subscribed=method=="PRIVATE_SUB";
                push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",request_id},{"ref",ref},{"status","ok"}})});return true;
            }
            if(method=="time"){push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",o.at("id")},{"status",200},{"result",bj::object{{"serverTime",123456}}}})});return true;}
            if(method=="SUBSCRIBE")session->second.subscribed=true;else if(method=="UNSUBSCRIBE")session->second.subscribed=false;else return false;
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",o.at("id")},{"result",nullptr}})});return true;
        }
        void abort(std::uint64_t id)noexcept override{std::lock_guard lock(mutex_);if(sessions_.erase(id))push({ex::WsEventKind::stopped,id,1});}
        ex::WsTransportBatch drain()override{std::lock_guard lock(mutex_);ex::WsTransportBatch b;b.events.swap(events_);dirty_=false;return b;}
        void notify()noexcept override{std::lock_guard lock(mutex_);dirty_=true;cv_.notify_one();}
        void wait_for(std::chrono::milliseconds timeout)override{
            std::unique_lock lock(mutex_);if(cv_.wait_for(lock,std::min(timeout,100ms),[&]{return dirty_;}))return;
            const auto now=ex::Clock::now();
            if(now<next_data_)return;
            next_data_=now+25ms;
            if(events_.empty()&&std::filesystem::exists(markers_/"spot-ticker-burst")){
                for(const auto& [id,s]:sessions_)if(s.subscribed&&s.profile=="v5-ws-spot"){
                    std::filesystem::remove(markers_/"spot-ticker-burst");
                    for(int i=1;i<=24;++i){
                        const auto msg=bj::serialize(bj::object{{"topic","tickers.BTCUSDT"},{"type","snapshot"},
                            {"data",bj::object{{"symbol","BTCUSDT"},{"lastPrice",std::to_string(100+i)}}}});
                        push({ex::WsEventKind::message,id,1,msg});
                    }
                    return;
                }
            }
            if(events_.empty())for(const auto& [id,s]:sessions_)if(s.subscribed){
                if(s.profile==ws_stream_profile)
                    push({ex::WsEventKind::message,id,1,std::string("\0\xff",2)+s.key,false});
                else if(s.profile=="v5-ws-spot")
                    push({ex::WsEventKind::message,id,1,R"({"topic":"tickers.BTCUSDT","type":"snapshot","data":{"symbol":"BTCUSDT","lastPrice":"1.23"}})"});
                else if(s.profile=="uta-ws-public")
                    push({ex::WsEventKind::message,id,1,R"({"action":"snapshot","arg":{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"},"data":[{"lastPrice":"1.24"}]})"});
                else push({ex::WsEventKind::message,id,1,R"({"stream":"btcusdt@bookTicker","data":{"u":9007199254740993,"s":"BTCUSDT","b":"1.00000000000000000001","B":"2","a":"1.2","A":"3"}})"});
            }
        }
        void shutdown()noexcept override{std::lock_guard lock(mutex_);sessions_.clear();}
    };
}
int main(int argc,char** argv){
    if(argc!=4)return 2;
    namespace ac=g::access;namespace cat=g::catalog;
    ac::PrivateContract contract;contract.operation=fixture_operation;contract.exchange="binance";contract.profile="spot-v3";
    contract.revision="binance-fixture-r1";contract.auth="fixture-hmac";contract.time_profile="spot-v3";contract.time_operation="binance.spot.market.time";contract.environment=g::Environment::live;
    contract.path="/api/v3/qxg-fixture-write";contract.method=cat::Method::post;contract.effect=g::Effect::write;
    contract.max_sample_age=30s;contract.max_uncertainty=2s;
    contract.sign=[](const cat::PreparedHttp& p,qxs::crypto::ByteView key,ac::SigningTime time)->std::expected<ac::SignedFields,g::Status>{
        auto timestamp=std::to_string(time.timestamp_ms);auto mac=signature(key,timestamp,"POST",p.target(),p.body);if(!mac)return std::unexpected(mac.error());
        ac::SignedFields result{p.query,p.body,p.headers};result.headers.emplace_back("X-Fixture-Timestamp",std::move(timestamp));result.headers.emplace_back("X-Fixture-Mac",std::move(*mac));return result;
    };
    contract.reconciliation_ref=[](const cat::PreparedHttp& p,std::string_view command)->std::expected<std::string,g::Status>{
        auto parsed=bj::parse(p.body);const auto& id=parsed.as_object().at("clientId").as_string();
        if(std::string_view(id)!=command)return std::unexpected(g::Status::invalid_request);
        return std::string(id);
    };
    contract.evidence=[](const ex::Inspected& result){return result.result.status==g::Status::ok?g::CommandState::confirmed:g::CommandState::unknown_outcome;};
    contract.reconciliation=ac::ReconciliationRule{fixture_reconcile,
        [](std::string_view ref)->std::expected<std::string,g::Status>{return bj::serialize(bj::object{{"clientId",std::string(ref)}});},
        [](const ex::HttpResult& result,std::string_view ref){
            if(!result.payload||!result.payload->json_valid)return g::CommandState::unknown_outcome;
            const auto o=bj::parse(result.payload->raw).as_object();
            return std::string_view(o.at("clientId").as_string())==ref&&o.at("terminal").as_string()=="confirmed"?g::CommandState::confirmed:g::CommandState::unknown_outcome;
        }};
    ac::PrivateContract reader;reader.operation=fixture_reconcile;reader.exchange=contract.exchange;reader.profile=contract.profile;reader.revision=contract.revision;
    reader.auth=contract.auth;reader.time_profile=contract.time_profile;reader.time_operation=contract.time_operation;reader.environment=contract.environment;
    reader.path="/api/v3/qxg-fixture-reconcile";reader.method=cat::Method::get;reader.effect=g::Effect::read;reader.max_sample_age=30s;reader.max_uncertainty=2s;
    reader.sign=[](const cat::PreparedHttp& p,qxs::crypto::ByteView key,ac::SigningTime time)->std::expected<ac::SignedFields,g::Status>{
        auto timestamp=std::to_string(time.timestamp_ms);auto mac=signature(key,timestamp,"GET",p.target(),{});if(!mac)return std::unexpected(mac.error());
        ac::SignedFields result{p.query,p.body,p.headers};result.headers.emplace_back("X-Fixture-Timestamp",std::move(timestamp));result.headers.emplace_back("X-Fixture-Mac",std::move(*mac));return result;
    };
    auto ws_contracts=std::make_shared<const ex::WsOperationContracts>(ex::WsOperationContracts{{ws_write,operation_contract(true)},{ws_stream,operation_contract(false)}});
    auto ws_sessions=std::make_shared<const ac::PrivateWsSessions>(ac::PrivateWsSessions{
        {ac::ws_session_key("binance",ws_rpc_profile),auth_contract(ws_rpc_profile)},
        {ac::ws_session_key("binance",ws_stream_profile),auth_contract(ws_stream_profile)}});
    auto ws_recs=std::make_shared<const ac::WsReconciliations>(ac::WsReconciliations{{ws_write,*contract.reconciliation}});
    auto session_issue=contract;
    session_issue.operation="binance.fixture.session.issue";session_issue.path="/api/v3/qxg-fixture-session-issue";
    session_issue.effect=g::Effect::credential;session_issue.session_only=true;
    auto contracts=std::make_shared<ac::PrivateContracts>(ac::PrivateContracts{{fixture_operation,std::move(contract)},{fixture_reconcile,std::move(reader)},{"binance.fixture.session.issue",std::move(session_issue)}});
    g::bingx::register_private_rest(*contracts);
    g::bybit::register_private_rest(*contracts);
    const auto bitget=g::bitget::private_rest_contracts();
    contracts->insert(bitget->begin(),bitget->end());
    auto registry=[root=std::filesystem::path(argv[1]),markers=std::filesystem::path(argv[2]).parent_path()]()->std::expected<cat::Registry,cat::LoadError>{
        if(std::filesystem::exists(markers/"hold-reload")){
            std::ofstream(markers/"reload-started").put('1');
            const auto deadline=ex::Clock::now()+std::chrono::seconds(8);
            while(std::filesystem::exists(markers/"hold-reload")&&ex::Clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        auto builtin=g::exchanges::builtin_registry();if(!builtin)return std::unexpected(builtin.error());
        std::vector<cat::AdapterDefinition> definitions;for(const auto& [name,definition]:builtin->entries()){
            auto d=definition;if(name=="binance"){
                d.trust.signed_auth.insert("fixture-hmac");
                if(std::filesystem::exists(root/"fixture-ws-enabled")){
                    for(const bool rpc:{false,true}){auto p=fixture_profile(rpc);auto id=p.id;d.trust.protocol_trust.profiles.emplace(std::move(id),std::move(p));}
                }
            }definitions.push_back(std::move(d));}
        return cat::Registry::create(std::move(definitions));
    };
    return ac::serve_with_transports(argv[1],argv[2],argv[3],{
        [disabled=std::filesystem::path(argv[2]).parent_path()/"clock-disabled",
         examples=std::filesystem::path(argv[1])/"bingx"/"examples"]()->std::expected<std::unique_ptr<ex::Transport>,g::Status>{return std::make_unique<Http>(disabled,examples);},
        [markers=std::filesystem::path(argv[2]).parent_path()]()->std::expected<std::unique_ptr<ex::WsTransport>,g::Status>{return std::make_unique<Ws>(markers);},std::move(contracts),registry,{},std::move(ws_contracts),std::move(ws_sessions),std::move(ws_recs)});
}
