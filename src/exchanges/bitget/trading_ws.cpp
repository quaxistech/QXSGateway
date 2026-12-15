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
        struct Rule {std::string_view topic,rest;bool batch,place,cancel;};
        constexpr std::array<Rule,6> rules{{
            {"place-order","place-order",false,true,false},
            {"cancel-order","cancel-order",false,false,true},
            {"modify-order","modify-order",false,false,false},
            {"batch-place","place-batch",true,true,false},
            {"batch-cancel","cancel-batch",true,false,true},
            {"batch-modify","batch-modify-order",true,false,false}}};
        std::string id(const Rule& r,bool demo=false){return std::string(demo?"bitget.uta.demo.ws.trade.":"bitget.uta.ws.trade.")+std::string(r.topic);}
        std::string rest_id(const Rule& r,bool demo=false){return std::string(demo?"bitget.uta.demo.trade.":"bitget.uta.trade.")+std::string(r.rest);}
        std::string_view text(const bj::object& o,std::string_view k){
            auto* p=o.if_contains(k);return p&&p->is_string()?std::string_view(p->as_string().data(),p->as_string().size()):std::string_view{};
        }
        auto parse(std::string_view raw){qxs::JsonLimits l;l.max_bytes=65536;l.max_depth=12;l.max_nodes=4096;return qxs::parse_json(raw,l);}
        std::string lower(std::string_view s){std::string o(s);for(char& c:o)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');return o;}
        bool oid(std::string_view s){return !s.empty()&&s.size()<=32U&&std::ranges::all_of(s,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||c==':'||c=='#'||c=='-'||c=='+'||c==' ';});}
        bool order_id(std::string_view s){return !s.empty()&&s.size()<=64U&&std::ranges::all_of(s,[](char c){return c>='0'&&c<='9';});}
        bool code(std::string_view s){return !s.empty()&&s.size()<=16U&&std::ranges::all_of(s,[](char c){return c>='0'&&c<='9';});}
        // Параметры SDK используют те же финансовые строки и category, что
        // REST. Wire-имена и расположение полей отличаются. Не отправляем
        // REST-only параметры в WS и не теряем их молча.
        std::expected<ex::BoundWsRequest,Status> bind(const Rule& r,std::string_view raw,const ex::WsBinding& b,std::string_view command,
            const access::PrivateContract& c){
            const bool demo=b.operation.environment==Environment::demo;
            if(!b.revision||b.revision->exchange()!="bitget"||b.revision->id()!=reviewed::revision||b.operation.id!=id(r,demo)||!c.bind_write)
                return std::unexpected(Status::config_error);
            auto v=parse(raw);if(!v||!v->is_object())return std::unexpected(Status::invalid_request);
            auto input=v->as_object();bj::object extra;
            if(auto* api=input.if_contains("apiCode")){
                if(r.topic!="place-order"||!api->is_string()||!valid_identifier(text(input,"apiCode"),128))return std::unexpected(Status::invalid_request);
                extra["apiCode"]=*api;input.stable_erase("apiCode");
            }
            auto p=catalog::prepare_private_http(*b.revision,rest_id(r,demo),bj::serialize(input),65536);
            if(!p||p->identity.environment!=b.operation.environment||p->identity.effect!=Effect::write)return std::unexpected(Status::invalid_request);
            access::CommandScope scope{b.principal,b.quota.exchange,demo?"uta-v3-demo":"uta-v3",b.quota.account,b.quota.environment,std::string(command)};
            auto ref=c.bind_write(*p,scope,b.quota.uid);if(!ref)return std::unexpected(ref.error());
            auto body=parse(p->body);if(!body)return std::unexpected(Status::config_error);
            bj::array rows;if(r.batch){if(!body->is_array())return std::unexpected(Status::config_error);rows=body->as_array();}else rows.push_back(*body);
            if(rows.empty()||rows.size()>20U)return std::unexpected(Status::invalid_request);
            bj::array args;std::string category,selector;
            for(const auto& item:rows){
                if(!item.is_object())return std::unexpected(Status::invalid_request);
                auto row=item.as_object();auto cat=lower(text(row,"category"));
                if(cat.empty()||(!category.empty()&&category!=cat))return std::unexpected(Status::invalid_request);
                category=std::move(cat);
                row.stable_erase("category");
                if(row.if_contains("clientOid")&&!oid(text(row,"clientOid")))return std::unexpected(Status::invalid_request);
                if(row.if_contains("orderId")&&!order_id(text(row,"orderId")))return std::unexpected(Status::invalid_request);
                if(r.cancel){
                    const std::string k=row.if_contains("orderId")?"orderId":"clientOid";
                    if(r.batch&&!selector.empty()&&selector!=k)return std::unexpected(Status::invalid_request);
                    selector=k;row.stable_erase("symbol");
                    if(row.size()!=1U||!row.if_contains(k))return std::unexpected(Status::invalid_request);
                }else if(r.place){
                    if(r.batch){
                        // Документ batch-place исключает Reality и reduce-only.
                        if(row.if_contains("reduceOnly")||row.if_contains("marginMode")||row.if_contains("autoBorrow")||row.if_contains("venue")||row.if_contains("rTokenTimeInForce")||row.if_contains("requestTime")||row.if_contains("receiveWindow")||row.if_contains("bboLevel")||row.if_contains("slippageTolerance")||text(row,"symbol").starts_with('r'))return std::unexpected(Status::invalid_request);
                    }else if(auto* t=row.if_contains("requestTime")){extra["requestTime"]=*t;row.stable_erase("requestTime");}
                    if(auto* f=row.if_contains("takeProfit")){auto x=*f;row.stable_erase("takeProfit");row["takeprofit"]=std::move(x);}
                    if(auto* f=row.if_contains("stopLoss")){auto x=*f;row.stable_erase("stopLoss");row["stoploss"]=std::move(x);}
                    if(row.if_contains("reduceOnly"))row["reduceOnly"]=text(row,"reduceOnly")=="yes"?"YES":"NO";
                }else{
                    // Modify WS contract excludes preset TP/SL fields.
                    for(const auto* k:{"takeProfit","stopLoss","tpTriggerBy","slTriggerBy","tpOrderType","slOrderType","tpLimitPrice","slLimitPrice"})if(row.if_contains(k))return std::unexpected(Status::invalid_request);
                    if(category=="coin-futures")return std::unexpected(Status::invalid_request);
                }
                args.push_back(std::move(row));
            }
            extra["category"]=category;extra["args"]=std::move(args);
            if(r.place&&!r.batch&&text(extra.at("args").as_array().front().as_object(),"symbol").starts_with('r')){
                p->charges.push_back({"bitget.uta.trade.place-reality-order",catalog::Scope::uid,5,1,std::chrono::milliseconds(1000)});
            }
            // Cancel selectors alone do not identify the market. Apply the
            // Reality pool conservatively to single/batch cancellation.
            if(r.cancel)p->charges.push_back({"bitget.uta.trade.cancel-reality-order",catalog::Scope::uid,5,1,std::chrono::milliseconds(1000)});
            return ex::BoundWsRequest{bj::serialize(extra),std::move(*ref),std::move(p->charges),r.batch&&!c.external_reconciliation};
        }
        std::expected<ex::WsWireCommand,Status> prepare(const Rule& r,std::string_view raw,std::uint64_t token,bool remove){
            if(!token||remove)return std::unexpected(Status::invalid_request);
            auto v=parse(raw);if(!v||!v->is_object())return std::unexpected(Status::invalid_request);
            auto o=v->as_object();auto* a=o.if_contains("args");
            if(!a||!a->is_array()||a->as_array().empty()||a->as_array().size()>(r.batch?20U:1U)||text(o,"category").empty())return std::unexpected(Status::invalid_request);
            bj::array selectors;std::set<std::string,std::less<>> unique;
            for(const auto& vrow:a->as_array()){
                if(!vrow.is_object())return std::unexpected(Status::invalid_request);
                const auto& row=vrow.as_object();
                auto k=row.if_contains("orderId")?"orderId":"clientOid";auto val=text(row,k);
                if((std::string_view(k)=="orderId"?!order_id(val):!oid(val))||!unique.emplace(std::string(k)+":"+std::string(val)).second)return std::unexpected(Status::invalid_request);
                bj::object expected{{k,val}};
                if(r.place)expected["symbol"]=text(row,"symbol");
                if(const auto* request=row.if_contains("requestId"))expected["requestId"]=*request;
                selectors.push_back(std::move(expected));
            }
            // Correlation retains only selectors, not order parameters.
            auto correlation=bj::serialize(bj::object{{"category",text(o,"category")},{"selectors",std::move(selectors)}});
            if(r.cancel)o.stable_erase("category");
            o["op"]="trade";o["id"]=std::to_string(token);o["topic"]=r.topic;
            return ex::WsWireCommand{token,bj::serialize(o),std::move(correlation),false};
        }
        ex::WsFrameClass classify(const Rule& r,const ex::WsWireCommand& w,std::string_view raw,bool is_text){
            using F=ex::WsFrameClass;if(!is_text)return F::unrelated;
            auto v=parse(raw);if(!v||!v->is_object())return F::unrelated;const auto& o=v->as_object();
            const auto* i=o.if_contains("id");if(!i)return F::unrelated;
            const bool same=i->is_string()?text(o,"id")==std::to_string(w.token):i->is_uint64()?i->as_uint64()==w.token:i->is_int64()&&i->as_int64()>0&&static_cast<std::uint64_t>(i->as_int64())==w.token;
            if(!same)return F::unrelated;
            const auto event=text(o,"event");if(event!="trade"&&event!="error")return F::malformed;
            if(o.if_contains("topic")&&text(o,"topic")!=r.topic)return F::malformed;
            auto expected=parse(w.correlation);if(!expected||!expected->is_object())return F::malformed;
            const auto& e=expected->as_object();if(o.if_contains("category")&&text(o,"category")!=text(e,"category"))return F::malformed;
            // Ни один отрицательный ACK не доказывает terminal outcome.
            if(event=="error"||text(o,"code")!="0")return F::rpc_unknown;
            if(text(o,"topic")!=r.topic)return F::malformed;
            auto* a=o.if_contains("args");const auto& wanted=e.at("selectors").as_array();
            if(!a||!a->is_array()||a->as_array().size()!=wanted.size())return F::malformed;
            std::set<std::size_t> matched;
            for(const auto& item:a->as_array()){
                if(!item.is_object())return F::malformed;
                const auto& row=item.as_object();
                if(r.batch&&(!code(text(row,"code"))||!row.if_contains("msg")||!row.at("msg").is_string()))return F::malformed;
                std::optional<std::size_t> match;
                for(std::size_t n=0;n<wanted.size();++n){const auto& select=wanted[n].as_object();const auto& kv=*select.begin();
                    if(text(row,kv.key())==text(select,kv.key())){
                        if(select.if_contains("symbol")&&text(row,"symbol")!=text(select,"symbol"))return F::malformed;
                        if(select.if_contains("requestId")&&(!row.if_contains("requestId")||row.at("requestId")!=select.at("requestId")))return F::malformed;
                        if(match)return F::malformed;
                        match=n;
                    }}
                if(!match||!matched.emplace(*match).second)return F::malformed;
                const auto* order=row.if_contains("orderId");
                if(order&&!order->is_null()&&(!order->is_string()||(!text(row,"orderId").empty()&&!order_id(text(row,"orderId")))))return F::malformed;
                if(r.place&&(!r.batch||text(row,"code")=="0")&&(!order||(!order->is_null()&&!order_id(text(row,"orderId")))))return F::malformed;
            }
            // Valid correlated ACK, including partial batch, is evidence of
            // receipt only. Durable recovery obtains actual order state.
            return F::rpc_success;
        }
    }
    void register_trading_ws(execution::WsOperationContracts& out,access::PrivateWsSessionContract* session,bool demo){
        const auto rest=private_rest_contracts();
        for(const auto r:rules){
            const auto& rc=rest->at(rest_id(r,demo));ex::WsOperationContract c;
            c.identity={id(r,demo),"bitget",demo?"uta-ws-private-demo":"uta-ws-private",std::string(reviewed::revision),demo?Environment::demo:Environment::live,OperationKind::websocket_rpc,Access::private_account,Effect::write,false};
            c.bind_request=[r,rest,demo](auto raw,const auto& binding,auto command){return bind(r,raw,binding,command,rest->at(rest_id(r,demo)));};
            c.prepare=[r](auto raw,auto t,auto remove){return prepare(r,raw,t,remove);};
            c.classify=[r](const auto& w,auto raw,auto text_frame){return classify(r,w,raw,text_frame);};
            c.evidence=[](auto,auto){return CommandState::unknown_outcome;};
            c.external_reconciliation=rc.external_reconciliation;c.journal_profile=demo?"uta-v3-demo":"uta-v3";c.retain_ack=true;
            if(session){
                session->proof_permissions.emplace(c.identity.id,"uta_trade_write");
                if(rc.reconciliation)session->recovery_reads.emplace(c.identity.id,rc.reconciliation->read_operation);
            }
            out.emplace(c.identity.id,std::move(c));
        }
    }
    std::shared_ptr<const access::WsReconciliations> trading_ws_reconciliations(){
        auto out=std::make_shared<access::WsReconciliations>();const auto rest=private_rest_contracts();
        for(bool demo:{false,true})for(const auto& r:rules){const auto& c=rest->at(rest_id(r,demo));if(c.reconciliation){auto rule=*c.reconciliation;rule.journal_profile=demo?"uta-v3-demo":"uta-v3";out->emplace(id(r,demo),std::move(rule));}}
        return out;
    }
}
