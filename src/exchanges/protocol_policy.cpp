#include "exchanges/bitget/sbe.hpp"
#include "exchanges/protocol_policy.hpp"
#include <stdexcept>
#include <array>

namespace quaxis::gateway::exchanges
{
    namespace {
        using namespace catalog;
        using P=Protocol; using E=FrameEncoding; using A=SessionAuth; using H=Heartbeat;
        using W=StreamWire; using S=SymbolFormat; using D=StreamData;
        constexpr auto pub=Access::public_data;
        constexpr auto priv=Access::private_account;
        constexpr auto live=Environment::live;
        constexpr auto demo=Environment::demo;
        void profile(ProtocolTrust& t,std::string id,std::string endpoint,std::string source,
            P protocol,E encoding,A auth,H heartbeat,Access access,Environment env=live,
            std::string provisioned={}) {
            ProtocolProfile p{id,std::move(endpoint),std::move(source),std::move(provisioned),env,protocol,encoding,auth,heartbeat,access};
            if (!t.profiles.emplace(std::move(id),std::move(p)).second) throw std::logic_error("duplicate protocol profile");
        }
        using namespace std::chrono_literals;
        using QA=QuotaAction; using Q=QuotaCharge; using C=CapacityClaim;
        constexpr auto ip=Scope::ip;
        constexpr auto conn=Scope::connection;
        void quota(ProtocolTrust& t,std::string_view id,QA action,std::string source,
            std::vector<Q> rates,std::vector<C> acquire={}) {
            t.profiles.at(std::string(id)).quotas.push_back({action,{std::move(rates),std::move(acquire)},std::move(source)});
        }
        // Неподтверждённые message/connection limits не объявляются официальными.
        // Это локальная минимальная безопасная политика для single-channel
        // public baseline; до live activation обязательно сверить реальные квоты.
        void local_stream_quotas(ProtocolTrust& t,std::string_view id,const std::string& exchange,
            const std::string& source,QA heartbeat) {
            const auto group="local."+exchange+".ws.";
            quota(t,id,QA::connect,source,{{group+"connect",ip,10,1,5min}},{{group+"connections",ip,8,1}});
            quota(t,id,QA::subscribe,source,{{group+"messages",conn,5,1,1s}},{{group+"channels",conn,40,1}});
            quota(t,id,QA::unsubscribe,source,{{group+"messages",conn,5,1,1s}});
            quota(t,id,heartbeat,source,{{group+"messages",conn,5,1,1s}});
        }
        void stream(ProtocolTrust& t,std::string id,std::string p,std::string topic,std::string source,
            W wire,S symbol,D data=D::snapshot) {
            if (!t.streams.emplace(std::move(id),StreamRule{std::move(p),std::move(topic),std::move(source),wire,symbol,data}).second)
                throw std::logic_error("duplicate stream rule");
        }
    }
    catalog::ProtocolTrust bitget_protocols() {
        ProtocolTrust t;
        const std::string q="https://www.bitget.com/docs/uta/quick-start";
        profile(t,"uta-ws-public","wss://ws.bitget.com/v3/ws/public",q,P::websocket_stream,E::json,A::none,H::client_text,pub);
        profile(t,"uta-ws-private","wss://ws.bitget.com/v3/ws/private",q,P::websocket_stream,E::json,A::signed_login,H::client_text,priv);
        const std::string reality="uta-ws-reality";
        const std::string reality_source="https://www.bitget.com/docs/uta/websocket/reality/public/Reality-Fills-Channel";
        profile(t,reality,"wss://ws.bitget.com/v3/ws/public",reality_source,P::websocket_stream,E::json,A::signed_login,H::client_text,priv);
        profile(t,"uta-sbe","wss://ws.bitget.com/v3/ws/public/sbe",q,P::websocket_stream,E::json_sbe,A::none,H::client_text,pub);
        profile(t,"uta-agent-hub","https://agent.bitget.com/mcp","https://www.bitget.com/docs/uta/agent-hub",P::mcp,E::json,A::oauth,H::unreviewed,priv);
        // Layout вычислен из актуального bitget-v5.xml (не из старых
        // примеров integration guide, где фигурирует schema version 2).
        t.profiles.at("uta-sbe").sbe_frame=SbeFrameRule{"schemas/sbe/bitget-v5.xml",
            "https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro",1,5,
            {{1001,40,{16,16}},{1002,64,{}},{1003,16,{40}}}};
        const std::string id="uta-ws-public";
        quota(t,id,QA::connect,q,{{"bitget.uta.ws.connect",ip,300,1,5min}},{{"bitget.uta.ws.connections",ip,100,1}});
        quota(t,id,QA::subscribe,q,{{"bitget.uta.ws.subscription-requests",conn,240,1,1h},
            {"bitget.uta.ws.subscribe",conn,50,1,5s}},{{"bitget.uta.ws.channels",conn,1000,1},{"local.bitget.uta.ws.channels",conn,40,1}});
        // Консервативно считаем unsubscribe в общей часовой квоте тоже;
        // отдельно документирован предел сообщений unsubscribe/5s.
        quota(t,id,QA::unsubscribe,q,{{"bitget.uta.ws.subscription-requests",conn,240,1,1h},
            {"bitget.uta.ws.unsubscribe",conn,50,1,5s}});
        quota(t,id,QA::ping,q,{{"bitget.uta.ws.ping",conn,10,1,5s}});
        // Same conservative IP pool as JSON WS, separate per-connection
        // counters. SBE is a codec, not a second connection manager.
        t.profiles.at("uta-sbe").quotas=t.profiles.at(id).quotas;
        t.profiles.at("uta-ws-private").quotas=t.profiles.at(id).quotas;
        t.profiles.at(reality).quotas=t.profiles.at(id).quotas;
        quota(t,reality,QA::login,q,{{"bitget.uta.ws.login",conn,2,1,5s}});
        quota(t,"uta-ws-private",QA::login,q,{{"bitget.uta.ws.login",conn,2,1,5s}});
        // На одном private socket идут подписки и торговые RPC. Расходы
        // конкретной команды берутся из REST descriptor (shared UID/IP).
        quota(t,"uta-ws-private",QA::rpc,q,{{"local.bitget.uta.ws.rpc",conn,20,1,1s}});
        const std::string demo_source="https://www.bitget.com/docs/uta/demo-trading/websocket";
        profile(t,"uta-ws-public-demo","wss://wspap.bitget.com/v3/ws/public",demo_source,P::websocket_stream,E::json,A::none,H::client_text,pub,demo);
        profile(t,"uta-ws-private-demo","wss://wspap.bitget.com/v3/ws/private",demo_source,P::websocket_stream,E::json,A::signed_login,H::client_text,priv,demo);
        for(const auto& [dest,src]:std::array<std::pair<std::string,std::string>,2>{{{"uta-ws-public-demo","uta-ws-public"},{"uta-ws-private-demo","uta-ws-private"}}}){
            auto rules=t.profiles.at(src).quotas;
            for(auto& rule:rules){rule.source=demo_source;for(auto& rate:rule.plan.rates)rate.group="local.demo."+rate.group;for(auto& claim:rule.plan.acquire)claim.group="local.demo."+claim.group;}
            t.profiles.at(dest).quotas=std::move(rules);
        }
        t.profiles.at("uta-sbe").binary_decoder=&bitget::route_sbe;
        stream(t,"bitget.uta.sbe.books50","uta-sbe","books50","https://www.bitget.com/docs/uta/websocket/sbe/sbe-depth50",W::bitget_args,S::upper_alnum,D::delta);
        stream(t,"bitget.uta.sbe.books1","uta-sbe","books1","https://www.bitget.com/docs/uta/websocket/sbe/sbe-bbo",W::bitget_args,S::upper_alnum);
        stream(t,"bitget.uta.sbe.public-trade","uta-sbe","publicTrade","https://www.bitget.com/docs/uta/websocket/sbe/sbe-trade",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.ticker","uta-ws-public","ticker","https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel",W::bitget_args,S::upper_alnum);
        stream(t,"bitget.uta.ws.books","uta-ws-public","books","https://www.bitget.com/docs/uta/websocket/public/Order-Book-Channel",W::bitget_args,S::upper_alnum,D::delta);
        stream(t,"bitget.uta.ws.books1","uta-ws-public","books1","https://www.bitget.com/docs/uta/websocket/public/Order-Book-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        stream(t,"bitget.uta.ws.books5","uta-ws-public","books5","https://www.bitget.com/docs/uta/websocket/public/Order-Book-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        stream(t,"bitget.uta.ws.books50","uta-ws-public","books50","https://www.bitget.com/docs/uta/websocket/public/Order-Book-Channel",W::bitget_args,S::upper_alnum,D::delta);
        stream(t,"bitget.uta.ws.rpi-books","uta-ws-public","rpi-books","https://www.bitget.com/docs/uta/websocket/public/RPI-OrderBook-Channel",W::bitget_args,S::upper_alnum,D::delta);
        stream(t,"bitget.uta.ws.rpi-books1","uta-ws-public","rpi-books1","https://www.bitget.com/docs/uta/websocket/public/RPI-OrderBook-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        stream(t,"bitget.uta.ws.rpi-books5","uta-ws-public","rpi-books5","https://www.bitget.com/docs/uta/websocket/public/RPI-OrderBook-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        stream(t,"bitget.uta.ws.rpi-books50","uta-ws-public","rpi-books50","https://www.bitget.com/docs/uta/websocket/public/RPI-OrderBook-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        stream(t,"bitget.uta.ws.kline","uta-ws-public","kline","https://www.bitget.com/docs/uta/websocket/public/Candlesticks-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.public-trade","uta-ws-public","publicTrade","https://www.bitget.com/docs/uta/websocket/public/New-Trades-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.funding-rate","uta-ws-public","funding-rate","https://www.bitget.com/docs/uta/websocket/public/Funding-Rate-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.instruments","uta-ws-public","instruments","https://www.bitget.com/docs/uta/websocket/public/Instruments-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.liquidation","uta-ws-public","liquidation","https://www.bitget.com/docs/uta/websocket/public/Liquidation-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.margin-coins","uta-ws-public","margin-coins","https://www.bitget.com/docs/uta/websocket/public/Margin-Coins-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.margin-loan","uta-ws-public","margin-loan","https://www.bitget.com/docs/uta/websocket/public/Margin-Loan-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.open-interest-limit","uta-ws-public","open-interest-limit","https://www.bitget.com/docs/uta/websocket/public/Open-Interest-Limit-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.position-tier","uta-ws-public","position-tier","https://www.bitget.com/docs/uta/websocket/public/Position-Tier-Channel",W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.reality-fills",reality,"reality-fills",reality_source,W::bitget_args,S::upper_alnum,D::event);
        stream(t,"bitget.uta.ws.reality-orderbook",reality,"reality-orderbook","https://www.bitget.com/docs/uta/websocket/reality/public/Reality-OrderBook-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        stream(t,"bitget.uta.ws.reality-orderbook-segmented",reality,"reality-orderbook-segmented","https://www.bitget.com/docs/uta/websocket/reality/public/Reality-OrderBook-Segmented-Channel",W::bitget_args,S::upper_alnum,D::snapshot);
        for(const std::string_view channel:{"ticker","books","books1","books5","books50","kline","public-trade","funding-rate"}){
            auto rule=t.streams.at("bitget.uta.ws."+std::string(channel));rule.profile="uta-ws-public-demo";
            t.streams.emplace("bitget.uta.demo.ws."+std::string(channel),std::move(rule));
        }
        return t;
    }
    catalog::ProtocolTrust binance_protocols() {
        ProtocolTrust t;
        const std::string ws="https://developers.binance.com/en/docs/catalog/core-trading-spot-trading/api/ws-streams/~";
        const std::string fix="https://developers.binance.com/en/docs/products/spot/fix-api";
        profile(t,"spot-ws-json","wss://stream.binance.com:9443/stream",ws,P::websocket_stream,E::json,A::none,H::websocket_control,pub);
        profile(t,"spot-ws-rpc","wss://ws-api.binance.com:443/ws-api/v3","https://developers.binance.com/en/docs/products/spot/web-socket-api",P::websocket_rpc,E::json,A::unreviewed,H::websocket_control,priv);
        profile(t,"spot-ws-rpc-public","wss://ws-api.binance.com:443/ws-api/v3","https://developers.binance.com/en/docs/products/spot/web-socket-api",P::websocket_rpc,E::json,A::none,H::websocket_control,pub);
        t.rpcs.emplace("binance.spot.ws.time",RpcRule{"spot-ws-rpc-public","time","https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-api.md#check-server-time",RpcWire::binance_time,1});
        // SBE market data требует Ed25519 API key; не разделяем с anonymous streams.
        profile(t,"spot-sbe","wss://stream-sbe.binance.com:9443/ws","https://developers.binance.com/en/docs/products/spot/sbe-market-data-streams",P::websocket_stream,E::json_sbe,A::api_key,H::websocket_control,priv);
        for (const std::string_view role:{"oe","dc","md"}) {
            const auto prefix="spot-fix-"+std::string(role);
            const auto endpoint="tcp+tls://fix-"+std::string(role)+".binance.com:";
            profile(t,prefix,endpoint+"9000",fix,P::fix,E::fix_tag_value,A::fix_logon,H::fix_session,priv);
            profile(t,prefix+"-hybrid",endpoint+"9001",fix,P::fix,E::fix_tag_value_sbe,A::fix_logon,H::fix_session,priv);
            profile(t,prefix+"-sbe",endpoint+"9002",fix,P::fix,E::sbe,A::fix_logon,H::fix_session,priv);
            const auto fix_role=role=="oe"?FixRole::order_entry:role=="dc"?FixRole::drop_copy:FixRole::market_data;
            t.profiles.at(prefix).fix_session=FixSessionRule{fix_role,fix,"FIX.4.4",true,FixRecovery::review_required,5s,60s};
            t.profiles.at(prefix+"-hybrid").fix_session=t.profiles.at(prefix).fix_session;
            t.profiles.at(prefix+"-sbe").fix_session=FixSessionRule{fix_role,fix,std::nullopt,true,FixRecovery::review_required,5s,60s};
            for (const std::string_view suffix:{"-hybrid","-sbe"})
                t.profiles.at(prefix+std::string(suffix)).fix_sofh=FixSofhRule{0xEB50U,20,fix};
        }
        const std::string ws_limits="https://developers.binance.com/en/docs/products/spot/web-socket-streams";
        const std::string rpc_limits="https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-api.md#rate-limits";
        // IP pool объединён консервативно для обеих JSON WS семей; это
        // не утверждение, что биржа считает их одним физическим счётчиком.
        const Q attempts{"local.binance.spot.ws.connect",ip,300,1,5min};
        quota(t,"spot-ws-json",QA::connect,ws_limits,{attempts});
        const Q message{"binance.spot.ws.messages",conn,5,1,1s};
        quota(t,"spot-ws-json",QA::subscribe,ws_limits,{message},{{"binance.spot.ws.channels",conn,1024,1}});
        quota(t,"spot-ws-json",QA::unsubscribe,ws_limits,{message});
        quota(t,"spot-ws-json",QA::ping,ws_limits,{message});
        quota(t,"spot-ws-json",QA::pong,ws_limits,{message});
        // Тот же локальный REQUEST_WEIGHT pool, что REST market.json.
        // Официальный текущий ceiling читается из exchangeInfo/rateLimits.
        quota(t,"spot-ws-rpc-public",QA::connect,rpc_limits,{attempts,
            {"local.binance.spot.request-weight",ip,100,2,1s},{"local.binance.spot.request-weight",ip,1200,2,60s}});
        quota(t,"spot-ws-rpc-public",QA::rpc,rpc_limits,{{"local.binance.spot.request-weight",ip,100,1,1s},
            {"local.binance.spot.request-weight",ip,1200,1,60s}});
        // Не переносим limit JSON Streams на отдельный RPC endpoint.
        quota(t,"spot-ws-rpc-public",QA::pong,rpc_limits,{{"local.binance.spot.rpc.control",conn,5,1,1s}});
        quota(t,"spot-ws-rpc-public",QA::ping,rpc_limits,{{"local.binance.spot.rpc.control",conn,5,1,1s}});
        stream(t,"binance.spot.ws.book-ticker","spot-ws-json","bookTicker",ws,W::binance_stream,S::upper_alnum);
        return t;
    }
    catalog::ProtocolTrust bingx_protocols() {
        ProtocolTrust t;
        const std::string ws="https://developers.bingx.com/api-docs/?view=docs&id=swap-ws-depth";
        // Адрес и форма dataType сверены с актуальными docs-v3 и AI Skills.
        profile(t,"swap-ws-public","wss://open-api-swap.bingx.com/swap-market",ws,P::websocket_stream,E::gzip_json,A::none,H::server_text,pub);
        profile(t,"swap-ws-private","wss://open-api-swap.bingx.com/swap-market",
            "https://developers.bingx.com/api-docs/?view=docs&id=swap-ws-listenkey-post",
            P::websocket_stream,E::gzip_json,A::listen_key,H::server_text,priv);
        local_stream_quotas(t,"swap-ws-public","bingx",ws,QA::pong);
        // Явно выбираем документированный 500 ms вариант limited depth.
        // Старый docs bundle также описывает depth5 без интервала, но даёт
        // противоречивый пример dataType ответа. Не переключаем topic скрыто.
        stream(t,"bingx.swap.ws.depth5","swap-ws-public","depth5@500ms",
            "https://github.com/BingX-API/api-ai-skills/blob/74472e365ab83d08734ff1e810c7e8d202687cdf/skills/swap-ws-market/api-reference.md",
            W::bingx_data_type,S::upper_dash_pair);
        const std::string source="https://developers.bingx.com/api-docs/?view=docs&id=swap-ws-";
        for(const auto& [id,channel]:{std::pair{"ticker","ticker"},{"book-ticker","bookTicker"},
                                     {"mark-price","markPrice"},{"last-price","lastPrice"}})
            stream(t,"bingx.swap.ws."+std::string(id),"swap-ws-public",channel,source+id,
                W::bingx_data_type,S::upper_dash_pair);
        for(const auto* topic:{"trade","kline"})
            stream(t,"bingx.swap.ws."+std::string(topic),"swap-ws-public",topic,source+topic,
                W::bingx_data_type,S::upper_dash_pair,D::event);
        return t;
    }
    catalog::ProtocolTrust bybit_protocols() {
        ProtocolTrust t;
        const std::string ws="https://bybit-exchange.github.io/docs/v5/ws/connect";
        const std::string sbe="https://bybit-exchange.github.io/docs/v5/sbe/sbe-basic-info";
        const std::string fix="https://bybit-exchange.github.io/docs/fix-api/guide";
        for (const std::string_view market:{"spot","linear","inverse","option","rfq","event"}) {
            profile(t,"v5-ws-"+std::string(market),"wss://stream.bybit.com/v5/public/"+std::string(market),ws,P::websocket_stream,E::json,A::none,H::client_json,pub);
        }
        profile(t,"v5-ws-private","wss://stream.bybit.com/v5/private",ws,P::websocket_stream,E::json,A::signed_login,H::client_json,priv);
        profile(t,"v5-ws-trade","wss://stream.bybit.com/v5/trade","https://bybit-exchange.github.io/docs/v5/websocket/trade/guideline",P::websocket_rpc,E::json,A::signed_login,H::client_json,priv);
        // MMWS host выдаётся институциональному пользователю. Только path
        // из официального контракта, никакого фиктивного имени хоста.
        for (const std::string_view market:{"spot","linear","inverse"}) {
            profile(t,"v5-sbe-"+std::string(market),"",sbe,P::websocket_stream,E::json_sbe,A::unreviewed,H::unreviewed,priv,live,"/v5/public-sbe/"+std::string(market));
        }
        profile(t,"v5-sbe-trade","",sbe,P::websocket_rpc,E::json_sbe,A::unreviewed,H::unreviewed,priv,live,"/v5/trade-sbe");
        profile(t,"v5-sbe-private","",sbe,P::websocket_stream,E::json_sbe,A::unreviewed,H::unreviewed,priv,live,"/v5/private-sbe");
        profile(t,"spot-fix-oe","tcp+tls://fix-oe.bybit.com:9000",fix,P::fix,E::fix_tag_value,A::fix_logon,H::fix_session,priv);
        profile(t,"spot-fix-oe-testnet","tcp+tls://fix-oe-testnet.bybit.com:9000",fix,P::fix,E::fix_tag_value,A::fix_logon,H::fix_session,priv,demo);
        for (const char* id:{"spot-fix-oe","spot-fix-oe-testnet"})
            t.profiles.at(id).fix_session=FixSessionRule{FixRole::order_entry,fix,"FIX.4.4",false,FixRecovery::reset_without_resume,10s,10s};
        const std::string limits="https://bybit-exchange.github.io/docs/v5/rate-limit";
        const std::string docs="https://bybit-exchange.github.io/docs/v5/websocket/public/";
        for (const std::string_view cat:{"spot","linear","inverse","option"}) {
            const auto pid="v5-ws-"+std::string(cat);
            const auto prefix="bybit.ws."+std::string(cat);
            const auto local="local.bybit."+std::string(cat)+".ws.";
            quota(t,pid,QA::connect,limits,{{"bybit.ws.connect",ip,500,1,5min}},{{prefix+".connections",ip,1000,1}});
            const Q control{local+"messages",conn,5,1,1s};
            quota(t,pid,QA::subscribe,ws,{control},{{local+"channels",conn,40,1}});
            quota(t,pid,QA::unsubscribe,ws,{control});
            quota(t,pid,QA::ping,ws,{control});

            const auto base="bybit."+std::string(cat)+".ws.";
            const bool futures=cat=="linear"||cat=="inverse";
            const auto market=[&](std::string id,std::string topic,std::string page,D mode){
                const bool contract=futures?id!="adl-alert"&&id!="insurance":
                    cat=="option"&&id!="public-trade";
                stream(t,base+id,pid,std::move(topic),docs+page,W::bybit_args,
                    contract?S::upper_alnum_dash:S::upper_alnum,mode);
            };
            const auto book=[&](int depth){
                const auto level=std::to_string(depth);
                market("orderbook-"+level,"orderbook."+level,"orderbook",depth==1?D::snapshot:D::delta);
            };
            market("ticker","tickers","ticker",futures?D::delta:D::snapshot);
            market("public-trade","publicTrade","trade",D::event);
            if(cat=="option"){
                for(int depth:{25,100})book(depth);
                continue;
            }
            for(int depth:{1,50,200,1000})book(depth);
            market("orderbook-rpi","orderbook.rpi","orderbook-rpi",D::delta);
            market("orderbook-full","orderbook.full","full-ob",D::delta);
            market("price-limit","priceLimit","order-price-limit",D::snapshot);
            market("kline","kline","kline",D::event);
            if(futures){
                market("all-liquidation","allLiquidation","all-liquidation",D::event);
                market("adl-alert","adlAlert","adl-alert",D::event);
                market("insurance","insurance","insurance-pool",D::event);
            }
        }
        return t;
    }
    catalog::ProtocolTrust gate_protocols() {
        ProtocolTrust t;
        const std::string ws="https://www.gate.com/docs/developers/apiv4/ws/en/";
        profile(t,"v4-spot-ws-public","wss://api.gateio.ws/ws/v4/",ws,P::websocket_stream,E::json,A::none,H::websocket_control,pub);
        profile(t,"v4-spot-ws-private","wss://api.gateio.ws/ws/v4/",ws,P::websocket_stream,E::json,A::signed_login,H::websocket_control,priv);
        profile(t,"v4-spot-ws-rpc","wss://api.gateio.ws/ws/v4/",ws,P::websocket_rpc,E::json,A::signed_login,H::websocket_control,priv);
        profile(t,"v4-spot-sbe","wss://api.gateio.ws/ws/v4/ws/spot/sbe",ws,P::websocket_stream,E::json_sbe,A::none,H::websocket_control,pub);
        profile(t,"exchange-mcp","https://api.gatemcp.ai/mcp/exchange","https://www.gate.com/docs/developers/agent/en/",P::mcp,E::json,A::unreviewed,H::unreviewed,priv);
        local_stream_quotas(t,"v4-spot-ws-public","gate",ws,QA::pong);
        stream(t,"gate.spot.ws.ticker","v4-spot-ws-public","spot.tickers",ws,W::gate_channel,S::upper_underscore_pair);
        return t;
    }
}
