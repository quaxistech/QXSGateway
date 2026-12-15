#include "exchanges/bitget/reviewed_rest.hpp"
#include "catalog/registry.hpp"
#include "exchanges/registry.hpp"
#include <qxs/json.hpp>
#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
    namespace cat=quaxis::gateway::catalog;
    namespace bj=boost::json;
    using quaxis::gateway::Environment;
    using quaxis::gateway::Access;
    using F=cat::FrameKind;
    using C=cat::StreamCommand;
    void check(bool result,const char* message) { if (!result) throw std::runtime_error(message); }
    struct Case {
        const char* exchange; const char* id; const char* symbol; const char* request;
        const char* unsubscribe; const char* ack; const char* nack; const char* push;
        const char* other; const char* bad;
    };
    // Синтетические значения, формы сверены с официальными contracts.
    // Не выдаём fixtures за ответы live сервера.
    const std::array cases{
        Case{"bitget","bitget.uta.ws.ticker","BTCUSDT",
            R"({"op":"subscribe","args":[{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"}]})",
            R"({"op":"unsubscribe","args":[{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"}]})",
            R"({"event":"subscribe","arg":{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"}})",
            R"({"event":"error","arg":{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"},"code":"30001"})",
            R"({"action":"snapshot","arg":{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"},"data":[{"lastPrice":"1.23"}]})",
            R"({"action":"snapshot","arg":{"instType":"spot","topic":"ticker","symbol":"ETHUSDT"},"data":[{}]})",
            R"({"action":"snapshot","arg":{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"},"data":{}})"},
        Case{"binance","binance.spot.ws.book-ticker","BTCUSDT",
            R"({"method":"SUBSCRIBE","params":["btcusdt@bookTicker"],"id":"17"})",
            R"({"method":"UNSUBSCRIBE","params":["btcusdt@bookTicker"],"id":"17"})",
            R"({"id":"17","result":null})",R"({"id":"17","code":2,"msg":"error"})",
            R"({"stream":"btcusdt@bookTicker","data":{"u":9007199254740993,"s":"BTCUSDT","b":"1.1","B":"2","a":"1.2","A":"3"}})",
            R"({"id":"18","result":null})",R"({"id":"17","result":false})"},
        Case{"bingx","bingx.swap.ws.depth5","BTC-USDT",
            R"({"id":"17","reqType":"sub","dataType":"BTC-USDT@depth5@500ms"})",
            R"({"id":"17","reqType":"unsub","dataType":"BTC-USDT@depth5@500ms"})",
            R"({"id":"17","code":0,"msg":""})",R"({"id":"17","code":100400,"msg":"error"})",
            R"({"code":0,"dataType":"BTC-USDT@depth5@500ms","ts":1791849600123,"data":{"bids":[["1.1","2"]],"asks":[["1.2","3"]]}})",
            R"({"dataType":"ETH-USDT@depth5@500ms","data":{}})",R"({"id":"17","code":"0"})"},
        Case{"bybit","bybit.spot.ws.ticker","BTCUSDT",
            R"({"req_id":"17","op":"subscribe","args":["tickers.BTCUSDT"]})",
            R"({"req_id":"17","op":"unsubscribe","args":["tickers.BTCUSDT"]})",
            R"({"req_id":"17","op":"subscribe","success":true})",R"({"req_id":"17","op":"subscribe","success":false})",
            R"({"topic":"tickers.BTCUSDT","type":"snapshot","data":{"symbol":"BTCUSDT","lastPrice":"1.23"}})",
            R"({"req_id":"17","op":"unsubscribe","success":true})",
            R"({"req_id":"17","op":"subscribe","success":"true"})"},
        Case{"gate","gate.spot.ws.ticker","BTC_USDT",
            R"({"time":1700000000,"id":17,"channel":"spot.tickers","event":"subscribe","payload":["BTC_USDT"]})",
            R"({"time":1700000000,"id":17,"channel":"spot.tickers","event":"unsubscribe","payload":["BTC_USDT"]})",
            R"({"id":17,"channel":"spot.tickers","event":"subscribe","error":null,"result":{"status":"success"}})",
            R"({"id":17,"channel":"spot.tickers","event":"subscribe","error":{"code":2,"message":"invalid"}})",
            R"({"channel":"spot.tickers","event":"update","result":{"currency_pair":"BTC_USDT","last":"1.23"}})",
            R"({"id":18,"channel":"spot.tickers","event":"subscribe","result":{"status":"success"}})",
            R"({"id":17,"channel":"spot.tickers","event":"subscribe","result":{"status":"failed"}})"}
    };
    void verify(const std::filesystem::path& root) {
        auto registry=quaxis::gateway::exchanges::builtin_registry();
        check(registry.has_value(),"registry");
        cat::MultiStore store(*registry);
        auto loaded=store.initialize(root);
        check(loaded.has_value(),"load complete protocol set");
        const auto snapshot=*loaded;
        check(snapshot->operation_count()==quaxis::gateway::bitget::reviewed::descriptor_count+14 && snapshot->stream_count()==36 && snapshot->protocol_profile_count()==41 && snapshot->rpc_count()==1,"counts");
        for (const auto& c:cases) {
            const auto resolved=snapshot->resolve_stream(c.id);
            check(resolved && resolved->revision->exchange()==c.exchange && resolved->descriptor->identity.catalog_revision==resolved->revision->id(),"resolve owning stream");
            const auto& catalog=resolved->revision->protocols();
            const bj::object params{{"symbol",c.symbol}};
            const cat::StreamContext context{17,1700000000};
            auto prepared=cat::prepare_stream(catalog,c.id,params,C::subscribe,context);
            check(prepared && prepared->profile.access==Access::public_data,"prepare stream");
            check(bj::parse(prepared->message)==bj::parse(c.request),"subscribe bytes");
            auto unsub=cat::prepare_stream(catalog,c.id,params,C::unsubscribe,context);
            check(unsub && bj::parse(unsub->message)==bj::parse(c.unsubscribe),"unsubscribe bytes");
            check(cat::classify_stream_frame(*prepared,bj::parse(c.ack))==F::ack,"ack");
            check(cat::classify_stream_frame(*prepared,bj::parse(c.nack))==F::nack,"nack");
            check(cat::classify_stream_frame(*prepared,bj::parse(c.push))==F::snapshot,"push");
            check(cat::classify_stream_frame(*prepared,bj::parse(c.other))==F::unrelated,"wrong correlation");
            check(cat::classify_stream_frame(*prepared,bj::parse(c.bad))==F::malformed,"malformed");
            if(std::string_view(c.exchange)=="bingx"){
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"code":0,"dataType":"BTC-USDT@depth5","ts":1,"data":{"bids":[],"asks":[]}})"))==F::unrelated,"legacy topic not silently accepted");
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"code":0,"dataType":"market.depth.BTC-USDT.step0.level5","data":{"bids":[],"asks":[]}})"))==F::unrelated,"conflicting documented example not guessed");
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"code":0,"dataType":"BTC-USDT@depth5@500ms","data":{"bids":[],"asks":[]}})"))==F::malformed,"missing timestamp");
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"code":0,"dataType":"BTC-USDT@depth5@500ms","ts":1,"data":{"bids":[[1,"2"]],"asks":[]}})"))==F::malformed,"non-string price");
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"code":0,"dataType":"BTC-USDT@depth5@500ms","ts":1,"data":{"bids":[["1"]],"asks":[]}})"))==F::malformed,"incomplete level");
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"id":"17","code":0,"dataType":"ETH-USDT@depth5@500ms"})"))==F::malformed,"ACK topic mismatch");
                check(cat::classify_stream_frame(*prepared,bj::parse(R"({"id":"18","code":0,"msg":""})"))==F::unrelated,"wrong ACK id");
                // Точные decoded RAW ACK из журнала live capture; здесь
                // request ID тот же, что на реальном wire. Unsubscribe
                // с тем же envelope — синтетическая проверка, не live факт.
                const auto live_sub=cat::prepare_stream(catalog,c.id,params,C::subscribe,{1,1700000000});
                const auto live_unsub=cat::prepare_stream(catalog,c.id,params,C::unsubscribe,{2,1700000000});
                check(live_sub && live_unsub,"prepare correlated live ACK fixture");
                const auto observed=bj::parse(R"({"id":"1","code":0,"msg":"","dataType":"","data":null})");
                const auto observed2=bj::parse(R"({"id":"2","code":0,"msg":"","dataType":"","data":null})");
                check(cat::classify_stream_frame(*live_sub,observed)==F::ack,"captured BingX ACK");
                check(cat::classify_stream_frame(*live_unsub,observed)==F::unrelated,"old subscribe ACK cannot remove subscription");
                check(cat::classify_stream_frame(*live_unsub,observed2)==F::ack,"matching unsubscribe ACK envelope");
                check(cat::classify_stream_frame(*live_sub,observed2)==F::unrelated,"foreign ID cannot establish ACK");
                check(cat::classify_stream_frame(*live_sub,bj::parse(R"({"id":"1","code":0,"dataType":"BTC-USDT@depth5@500ms","data":null})"))==F::ack,"matching nonempty ACK topic");
                check(cat::classify_stream_frame(*live_sub,bj::parse(R"({"id":"1","code":0,"dataType":"ETH-USDT@depth5@500ms","data":null})"))==F::malformed,"wrong nonempty ACK topic");
                for(const auto* raw:{R"({"id":"1","code":0,"dataType":null,"data":null})",
                    R"({"id":"1","code":0,"dataType":false,"data":null})",
                    R"({"id":"1","code":"0","dataType":"","data":null})",
                    R"({"id":"1","dataType":"","data":null})",
                    R"({"id":"1","code":0,"dataType":"","data":{}})"})
                    check(cat::classify_stream_frame(*live_sub,bj::parse(raw))==F::malformed,"invalid ACK remains malformed");
                check(cat::classify_stream_frame(*live_sub,bj::parse(R"({"id":1,"code":0,"dataType":"","data":null})"))==F::unrelated,"numeric ID not coerced");
                check(cat::classify_stream_frame(*live_sub,bj::parse(R"({"code":0,"dataType":"","data":null})"))==F::unrelated,"missing ID not ACK");
                check(cat::classify_stream_frame(*live_sub,bj::parse(R"({"id":"1","code":100400,"dataType":"","data":null})"))==F::nack,"error code is not success");
                check(cat::classify_stream_frame(*live_sub,bj::parse(R"({"code":0,"dataType":"","ts":1,"data":{"bids":[],"asks":[]}})"))==F::unrelated,"empty topic never routes snapshot");
            }
            check(!cat::prepare_stream(catalog,c.id,bj::object{{"symbol","../x"}},C::subscribe,context),"path/topic injection");
            check(!cat::prepare_stream(catalog,c.id,bj::object{{"symbol",c.symbol},{"endpoint","wss://evil.invalid"}},C::subscribe,context),"endpoint injection");
            check(!cat::prepare_stream(catalog,c.id,params,C::subscribe,{0,1700000000}),"invalid request id");
            check(!cat::prepare_stream(catalog,"unknown.operation",params,C::subscribe,context),"unknown operation");
            // JSON определяет набор разрешённых профилей, но никогда URL/auth.
            const auto* adapter=registry->find(c.exchange);
            check(adapter!=nullptr,"adapter");
            auto document=qxs::load_json(root/c.exchange/"protocols.json");
            check(document.has_value(),"protocol document");
            auto malicious=*document;
            malicious.as_object()["streams"].as_array()[0].as_object()["channel"]="private.orders";
            check(!cat::ProtocolCatalog::compile(c.exchange,"test",adapter->trust.protocol_trust,malicious),"untrusted channel");
            malicious=*document;
            malicious.as_object()["streams"].as_array()[0].as_object()["endpoint"]="wss://evil.invalid";
            check(!cat::ProtocolCatalog::compile(c.exchange,"test",adapter->trust.protocol_trust,malicious),"untrusted descriptor field");
            malicious=*document;
            malicious.as_object()["profiles"].as_array().pop_back();
            check(!cat::ProtocolCatalog::compile(c.exchange,"test",adapter->trust.protocol_trust,malicious),"partial profile set");
            malicious=*document;
            auto& profile_list=malicious.as_object()["profiles"].as_array();
            profile_list[0]=profile_list[1];
            check(!cat::ProtocolCatalog::compile(c.exchange,"test",adapter->trust.protocol_trust,malicious),"duplicate profile");
        }
        const auto rpc=snapshot->resolve_rpc("binance.spot.ws.time");
        check(rpc.has_value() && rpc->descriptor->rule.request_weight==1,"RPC resolution and weight");
        const auto& rpc_catalog=rpc->revision->protocols();
        const auto prepared=cat::prepare_rpc(rpc_catalog,"binance.spot.ws.time",bj::object{},17);
        check(prepared.has_value(),"prepare public RPC");
        check(bj::parse(prepared->message)==bj::parse(R"({"id":"17","method":"time"})"),"RPC bytes");
        check(cat::classify_rpc_frame(*prepared,bj::parse(R"({"id":"17","status":200,"result":{"serverTime":123456}})"))==cat::RpcFrame::success,"RPC success");
        check(cat::classify_rpc_frame(*prepared,bj::parse(R"({"id":"18","status":200,"result":{"serverTime":123456}})"))==cat::RpcFrame::unrelated,"RPC wrong correlation");
        check(cat::classify_rpc_frame(*prepared,bj::parse(R"({"id":"17","status":429,"error":{"code":-1003,"msg":"limit"}})"))==cat::RpcFrame::error,"RPC error");
        check(cat::classify_rpc_frame(*prepared,bj::parse(R"({"id":"17","status":200,"result":{"serverTime":1.25}})"))==cat::RpcFrame::malformed,"RPC invalid time");
        check(!cat::prepare_rpc(rpc_catalog,"binance.spot.ws.time",bj::object{{"apiKey","fake"}},17),"RPC rejects extra params");
        check(!cat::prepare_rpc(rpc_catalog,"binance.spot.ws.time",bj::object{},0),"RPC rejects zero id");
        check(!snapshot->resolve("binance.spot.ws.time") && !snapshot->resolve_stream("binance.spot.ws.time"),"RPC separate from REST and stream");
        const auto& bybit=snapshot->exchange("bybit")->protocols();
        const auto* sbe=bybit.profile("v5-sbe-spot");
        check(sbe && sbe->endpoint.empty() && sbe->provisioned_path=="/v5/public-sbe/spot" && sbe->access==Access::private_account,"no invented MMWS host");
        const auto* demo=bybit.profile("spot-fix-oe-testnet");
        check(demo && demo->environment==Environment::demo,"FIX testnet isolated");
        check(!snapshot->resolve_stream("bitget.uta.market.time") && !snapshot->resolve("bitget.uta.ws.ticker"),"REST and stream resolved separately");
        check(snapshot->exchange("bingx")->protocols().profile("swap-ws-public")->encoding==cat::FrameEncoding::gzip_json,"gzip contract");
        check(!cat::prepare_stream(snapshot->exchange("gate")->protocols(),"gate.spot.ws.ticker",bj::object{{"symbol","BTC_USDT"}},C::subscribe,{17,0}),"Gate time required");
    }
}
int main(int argc,char** argv) {
    try { check(argc==2,"exchanges root required"); verify(argv[1]); std::cout<<"Protocol contract checks passed\n"; return EXIT_SUCCESS; }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return EXIT_FAILURE; }
}
