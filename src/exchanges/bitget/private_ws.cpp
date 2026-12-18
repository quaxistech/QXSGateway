#include "exchanges/bitget/private_ws.hpp"
#include "exchanges/bitget/trading_ws.hpp"
#include "exchanges/bitget/private_rest.hpp"
#include "exchanges/bitget/reviewed_rest.hpp"
#include <qxs/json.hpp>
#include <array>
#include <algorithm>
namespace quaxis::gateway::bitget {
    namespace {
        namespace bj=boost::json;
        namespace ex=execution;
        using namespace std::chrono_literals;
        struct Rule {const char* topic;const char* permission;bool default_symbol;bool object;bool snapshot;};
        constexpr std::array<Rule,7> rules{{
            {"account","uta_mgt",false,false,true}, {"position","uta_trade",false,false,true},
            {"order","uta_trade",false,false,false}, {"fill","uta_trade",false,false,false},
            {"fast-fill","uta_trade",true,true,false}, {"strategy-order","uta_trade",true,false,false},
            {"adl-notification","uta_trade",false,false,false}}};
        std::string_view text(const bj::object& o,std::string_view name){
            const auto* v=o.if_contains(name);return v&&v->is_string()?std::string_view(v->as_string().data(),v->as_string().size()):std::string_view{};
        }
        bool strings(const bj::object& o,std::initializer_list<std::string_view> names){
            return std::ranges::all_of(names,[&](auto n){return !text(o,n).empty();});
        }
        bool row(const Rule& r,const bj::value& v){
            if(!v.is_object())return false;
            const auto& o=v.as_object();const std::string_view topic=r.topic;
            if(topic=="account"){
                auto* coins=o.if_contains("coin");
                if(!strings(o,{"totalEquity"})||!coins||!coins->is_array())return false;
                return std::ranges::all_of(coins->as_array(),[](const auto& c){return c.is_object()&&strings(c.as_object(),{"coin","balance"});});
            }
            if(topic=="position")return strings(o,{"symbol","posSide","size","updatedTime"});
            if(topic=="order")return strings(o,{"symbol","category","orderId","orderStatus","updatedTime"});
            if(topic=="strategy-order")return strings(o,{"symbol","category","orderId","type","status"});
            if(topic=="adl-notification")return strings(o,{"symbol","side","status","price","amount","ts"});
            return strings(o,{"symbol","orderId","execId","execQty","execPrice","execTime"});
        }
        std::expected<ex::WsWireCommand,Status> prepare(const Rule& r,std::string_view raw,std::uint64_t token,bool remove){
            if(!token||raw.size()>128)return std::unexpected(Status::invalid_request);
            auto v=qxs::parse_json(raw);if(!v||!v->is_object()||!v->as_object().empty())return std::unexpected(Status::invalid_request);
            bj::object arg{{"instType","UTA"},{"topic",r.topic}};if(r.default_symbol)arg["symbol"]="default";
            return ex::WsWireCommand{token,bj::serialize(bj::object{{"op",remove?"unsubscribe":"subscribe"},{"args",bj::array{arg}}}),r.topic,remove};
        }
        ex::WsFrameClass classify(const Rule& r,const ex::WsWireCommand& wire,std::string_view raw,bool is_text){
            using F=ex::WsFrameClass;if(!is_text)return F::unrelated;
            qxs::JsonLimits limits;limits.max_bytes=1024U*1024U;limits.max_depth=24;limits.max_nodes=65536;
            auto v=qxs::parse_json(raw,limits);if(!v||!v->is_object())return F::unrelated;
            const auto& o=v->as_object();const auto* a=o.if_contains("arg");if(!a||!a->is_object())return F::unrelated;
            const auto& arg=a->as_object();
            if(text(arg,"topic")!=r.topic||text(arg,"instType")!="UTA"||wire.correlation!=r.topic)return F::unrelated;
            if(const auto* sym=arg.if_contains("symbol");sym&&(!r.default_symbol||!sym->is_string()||text(arg,"symbol")!="default"))return F::unrelated;
            if(std::string_view(r.topic)=="strategy-order"&&text(arg,"symbol")!="default")return F::unrelated;
            if(auto* ev=o.if_contains("event")){
                if(!ev->is_string())return F::malformed;
                const auto e=text(o,"event");if(e=="error")return F::nack;
                if(e!=(wire.unsubscribe?"unsubscribe":"subscribe"))return F::unrelated;
                if(const auto* code=o.if_contains("code");code&&(!code->is_string()||(text(o,"code")!=""&&text(o,"code")!="0")))return F::nack;
                return F::ack;
            }
            const auto action=text(o,"action");if(action!="snapshot"&&action!="update")return F::malformed;
            if(wire.unsubscribe)return F::event;
            const auto* data=o.if_contains("data");if(!data)return F::malformed;
            if(r.object){if(!row(r,*data))return F::malformed;}
            else if(!data->is_array()||(!r.snapshot&&data->as_array().empty())||
                !std::ranges::all_of(data->as_array(),[&](const auto& x){return row(r,x);}))return F::malformed;
            return r.snapshot&&action=="snapshot"?F::snapshot:F::event;
        }
        ex::WsFrameClass login_result(const ex::WsLoginRequest& request,std::string_view raw,bool is_text){
            using F=ex::WsFrameClass;if(!is_text||raw.size()>65536||request.correlation!="login")return F::unrelated;
            auto v=qxs::parse_json(raw);if(!v||!v->is_object())return F::unrelated;
            const auto& o=v->as_object();if(text(o,"event")=="error")return F::nack;
            if(text(o,"event")!="login")return F::unrelated;
            const auto* code=o.if_contains("code");
            const bool zero=code&&((code->is_int64()&&code->as_int64()==0)||(code->is_uint64()&&code->as_uint64()==0));
            return zero||text(o,"code")=="0"?F::ack:F::nack;
        }
    }
    std::shared_ptr<const execution::WsOperationContracts> private_ws_contracts(){
        auto out=std::make_shared<ex::WsOperationContracts>();
        for(bool demo:{false,true})for(const auto r:rules){
            ex::WsOperationContract c;c.identity={std::string(demo?"bitget.uta.demo.ws.":"bitget.uta.ws.")+r.topic,"bitget",demo?"uta-ws-private-demo":"uta-ws-private",std::string(reviewed::revision),demo?Environment::demo:Environment::live,OperationKind::websocket_subscription,Access::private_account,Effect::read,false};
            c.prepare=[r](auto raw,auto token,auto remove){return prepare(r,raw,token,remove);};
            c.classify=[r](const auto& w,auto raw,auto t){return classify(r,w,raw,t);};c.quiet_events=!r.snapshot;
            out->emplace(c.identity.id,std::move(c));
        }
        register_trading_ws(*out);register_trading_ws(*out,nullptr,true);
        return out;
    }
    std::shared_ptr<const access::PrivateWsSessions> private_ws_sessions(){
        auto out=std::make_shared<access::PrivateWsSessions>();
        for(bool demo:{false,true}){
        auto c=std::make_shared<access::PrivateWsSessionContract>();
        c->exchange="bitget";c->profile=demo?"uta-ws-private-demo":"uta-ws-private";c->revision=reviewed::revision;c->environment=demo?Environment::demo:Environment::live;
        c->auth=catalog::SessionAuth::signed_login;c->time_operation=demo?"bitget.uta.demo.market.instruments":"bitget.uta.market.time";c->time_profile=demo?"uta-v3-demo":"uta-v3";
        c->max_sample_age=30s;c->max_uncertainty=2s;c->login=demo?sign_demo_ws_login:sign_ws_login;c->classify_login=login_result;
        c->proof_read=demo?"bitget.uta.demo.account.info":"bitget.uta.account.info";
        for(const auto& r:rules)c->proof_permissions.emplace(std::string(demo?"bitget.uta.demo.ws.":"bitget.uta.ws.")+r.topic,r.permission);
        ex::WsOperationContracts registrations;register_trading_ws(registrations,c.get(),demo);
        out->emplace(access::ws_session_key(c->exchange,c->profile),c);
        }
        auto reality=std::make_shared<access::PrivateWsSessionContract>();
        reality->exchange="bitget";reality->profile="uta-ws-reality";reality->revision=reviewed::revision;reality->environment=Environment::live;
        reality->auth=catalog::SessionAuth::signed_login;
        reality->time_operation="bitget.uta.market.time";reality->time_profile="uta-v3";
        reality->max_sample_age=30s;reality->max_uncertainty=2s;
        reality->login=sign_ws_login;reality->classify_login=login_result;
        reality->proof_read="bitget.uta.account.info";
        for(const auto* topic:{"reality-fills","reality-orderbook","reality-orderbook-segmented"})
            reality->proof_permissions.emplace(std::string("bitget.uta.ws.")+topic,"signed-key");
        out->emplace(access::ws_session_key(reality->exchange,reality->profile),reality);
        return out;
    }
}
