#include "exchanges/bitget/reviewed_rest.hpp"
#include "catalog/registry.hpp"
#include "exchanges/registry.hpp"
#include <qxs/json.hpp>
#include <array>
#include <chrono>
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
        check(snapshot->operation_count()==quaxis::gateway::bitget::reviewed::descriptor_count+75 && snapshot->stream_count()==81 && snapshot->protocol_profile_count()==42 && snapshot->rpc_count()==1,"counts");
        const auto& bingx=snapshot->exchange("bingx")->protocols();
        struct MarketCase { const char* id; const char* topic; const char* raw; F kind; };
        for(const auto& item:std::array{
            MarketCase{"book-ticker","bookTicker",R"({"data":{"s":"BTC-USDT","T":1797410000000,"b":"1","B":"2","a":"3","A":"4"}})",F::snapshot},
            MarketCase{"ticker","ticker",R"({"data":{"s":"BTC-USDT","c":"2.2","L":"1","h":"3","l":"1","v":"200","p":"0.2","P":"0.01"}})",F::snapshot},
            MarketCase{"trade","trade",R"({"data":[{"t":"1800000000000000001","s":"BTC-USDT","m":false,"T":1797410000000,"q":"2","p":"0.1234567890123456789"}]})",F::event},
            MarketCase{"kline","kline_1m",R"({"s":"BTC-USDT","data":[{"o":"1","h":"3","l":"1","c":"2","v":"22","T":1797410000000}]})",F::event},
            MarketCase{"mark-price","markPrice",R"({"data":{"s":"BTC-USDT","p":"2.123","E":1797410000000}})",F::snapshot},
            MarketCase{"last-price","lastPrice",R"({"data":{"s":"BTC-USDT","e":"lastPriceUpdate","c":"1.0","E":1797410000000}})",F::snapshot}
        }){
            bj::object params{{"symbol","BTC-USDT"}};
            const auto leaf=std::string_view(item.id);
            if(leaf=="kline")params["interval"]="1m";
            const auto id="bingx.swap.ws."+std::string(leaf);
            const auto sub=cat::prepare_stream(bingx,id,params,C::subscribe,{17,1700000000});
            const auto unsub=cat::prepare_stream(bingx,id,params,C::unsubscribe,{18,1700000000});
            const auto topic="BTC-USDT@"+std::string(item.topic);
            check(sub&&unsub&&sub->topic==topic&&unsub->topic==topic,"BingX current topic contract");
            auto frame=bj::parse(item.raw).as_object();
            frame["code"]=0;frame["dataType"]=topic;
            check(cat::classify_stream_frame(*sub,frame)==item.kind,"BingX current data shape");
            check(cat::classify_stream_frame(*unsub,frame)==F::ignored,"BingX late push is not unsubscribe ACK");
            check(cat::classify_stream_frame(*sub,bj::parse(R"({"id":"17","code":0,"dataType":"","data":null})"))==F::ack,"BingX ACK separate from data");
            if(leaf=="kline"){
                params["interval"]="1H";
                check(!cat::prepare_stream(bingx,id,params,C::subscribe,{17,1700000000}),"BingX interval uses own case");
                frame["data"]=bj::parse(R"({"s":"BTC-USDT","K":{"o":"1","h":"3","l":"1","c":"2","v":"22","t":1797410000000,"T":1797410000001}})");
                check(cat::classify_stream_frame(*sub,frame)==F::event,"BingX documented nested candle");
            }
            frame["data"]=bj::object{{"s","ETH-USDT"}};
            check(cat::classify_stream_frame(*sub,frame)==F::malformed,"BingX rejects mismatched payload");
            frame["dataType"]="ETH-USDT@"+std::string(item.topic);
            check(cat::classify_stream_frame(*sub,frame)==F::unrelated,"BingX topic isolates symbols");
        }
        const auto& bybit_ws=snapshot->exchange("bybit")->protocols();
        const bj::object spot{{"symbol","BTCUSDT"}};
        const auto book=cat::prepare_stream(bybit_ws,"bybit.spot.ws.orderbook-1",spot,C::subscribe,{17,1700000000});
        const auto trades=cat::prepare_stream(bybit_ws,"bybit.spot.ws.public-trade",spot,C::subscribe,{17,1700000000});
        check(book && trades && book->topic=="orderbook.1.BTCUSDT" && trades->topic=="publicTrade.BTCUSDT","Bybit spot snapshot topics");
        const auto book_request=bj::parse(book->message).as_object();
        check(book_request.at("op")=="subscribe" && book_request.at("req_id")=="17" &&
              book_request.at("args")==bj::array{"orderbook.1.BTCUSDT"},"Bybit exact subscribe arguments");
        const auto book_snapshot=bj::parse(R"({"topic":"orderbook.1.BTCUSDT","type":"snapshot","data":{"s":"BTCUSDT","b":[["1.1000000000000000001","2"]],"a":[],"u":9007199254740993},"ts":1700000000000})");
        const auto trade_snapshot=bj::parse(R"({"topic":"publicTrade.BTCUSDT","type":"snapshot","data":[{"s":"BTCUSDT","p":"1.2300000000000000001","v":"0.001"}]})");
        check(cat::classify_stream_frame(*book,book_snapshot)==F::snapshot &&
              cat::classify_stream_frame(*trades,trade_snapshot)==F::event,"Bybit book snapshot and trade event");
        for(const auto* category:{"linear","inverse"}){
            for(const auto* leaf:{"ticker","orderbook-50"}){
                auto id="bybit."+std::string(category)+".ws."+leaf;
                for(auto command:{C::subscribe,C::unsubscribe}){
                    auto delivery=cat::prepare_stream(bybit_ws,id,bj::object{{"symbol","HYPEUSDT-01JAN27"}},command,{18});
                    check(delivery&&delivery->topic.ends_with(".HYPEUSDT-01JAN27")&&
                          !cat::prepare_stream(bybit_ws,id,bj::object{{"symbol","HYPEUSDT--01JAN27"}},command,{19}),
                          "delivery topic binding");
                }
            }
        }
        for(const auto* valid:{"BTC-25DEC26-70000-C","XRP-25DEC26-2.5-C","XRP-25DEC26-2.5-P-USDT"})
            check(bool(cat::prepare_stream(bybit_ws,"bybit.option.ws.ticker",bj::object{{"symbol",valid}},C::subscribe,{17})),
                  "option ticker accepts integer and fractional strikes");
        for(const auto* invalid:{"BTC","BTCUSDT","BTC-35DEC26-70000-C","BTC-25DEC26-70000-X",
                                 "XRP-25DEC26-.5-C","XRP-25DEC26-2..5-C","XRP-25DEC26-0-C","XRP-25DEC26-2.-C"})
            check(!cat::prepare_stream(bybit_ws,"bybit.option.ws.ticker",bj::object{{"symbol",invalid}},C::subscribe,{17}),
                  "option ticker requires a valid option contract");
        check(!cat::bybit_full_snapshot(bj::array{})&&
              !cat::bybit_full_snapshot(bj::parse(R"({"u":1,"seq":1,"b":[["1","1"]],"a":[]})"))&&
              !cat::bybit_full_snapshot(bj::parse(R"({"s":"","u":1,"seq":1,"b":[["1","1"]],"a":[]})"))&&
              cat::bybit_full_snapshot(bj::parse(R"({"s":"BTCUSDT","u":1,"seq":1,"b":[["1","1"]],"a":[]})")),
              "bybit_full_snapshot requires object with non-empty symbol");
        check(cat::classify_stream_frame(*book,bj::parse(R"({"topic":"orderbook.1.BTCUSDT","type":"delta","data":{"s":"BTCUSDT","b":[],"a":[],"u":2}})"))==F::unrelated,
              "Bybit level-1 delta is not applied");
        check(cat::classify_stream_frame(*book,bj::parse(R"({"topic":"orderbook.1.BTCUSDT","type":"snapshot","data":{"s":"BTCUSDT","b":[[1.1,"2"]],"a":[],"u":2}})"))==F::malformed,
              "Bybit book price must remain a string");
        const auto check_limits=[](const cat::PreparedStream& sub,const cat::PreparedStream& unsub,
            const std::string& category){
            const auto connect=cat::quota_plan(sub.profile.quotas,cat::QuotaAction::connect);
            const auto local="local.bybit."+category+".ws.";
            check(connect&&connect->rates.size()==1&&connect->acquire.size()==1&&
                connect->rates.front()==cat::QuotaCharge{"bybit.ws.connect",cat::Scope::ip,500,1,std::chrono::minutes(5)}&&
                connect->acquire.front()==cat::CapacityClaim{"bybit.ws."+category+".connections",cat::Scope::ip,1000,1},
                "Bybit shared IP attempts and category connection lease");
            check(sub.quota.rates.size()==1&&sub.quota.rates==unsub.quota.rates&&
                sub.quota.rates.front()==cat::QuotaCharge{local+"messages",cat::Scope::connection,5,1,std::chrono::seconds(1)}&&
                sub.quota.acquire.size()==1&&unsub.quota.acquire.empty()&&
                sub.quota.acquire.front()==cat::CapacityClaim{local+"channels",cat::Scope::connection,40,1},
                "Bybit local control budget and subscription lease");
        };
        struct BookMarket {std::string category,symbol;};
        for(const auto& market:std::array{BookMarket{"spot","BTCUSDT"},BookMarket{"linear","BTCUSDT"},
            BookMarket{"inverse","BTCUSD"},BookMarket{"option","BTC-24SEP27-35000-P-USDT"}}){
            const auto& [category,symbol]=market;
            const auto base="bybit."+category+".ws.orderbook-";
            for(int depth:{1,25,50,100,200,500,1000}){
                const auto level=std::to_string(depth);
                const auto id=base+level;
                const bool supported=category=="option"?(depth==25||depth==100):
                    (depth==1||depth==50||depth==200||depth==1000);
                check(bool(snapshot->resolve_stream(id))==supported,"Bybit depth allowlist");
                if(!supported||depth==1)continue;
                const bj::object params{{"symbol",symbol}};
                const auto sub=cat::prepare_stream(bybit_ws,id,params,C::subscribe,{17});
                const auto unsub=cat::prepare_stream(bybit_ws,id,params,C::unsubscribe,{18});
                const auto topic="orderbook."+level+"."+symbol;
                check(sub&&unsub&&sub->rule.data==cat::StreamData::delta&&sub->topic==topic&&
                    sub->profile.endpoint=="wss://stream.bybit.com/v5/public/"+category&&
                    bj::parse(sub->message)==bj::object{{"req_id","17"},{"op","subscribe"},{"args",bj::array{topic}}}&&
                    bj::parse(unsub->message)==bj::object{{"req_id","18"},{"op","unsubscribe"},{"args",bj::array{topic}}},
                    "Bybit category book exact single-topic wire");
                check_limits(*sub,*unsub,category);
                auto frame=bj::parse(R"({"topic":"orderbook.50.BTCUSDT","type":"snapshot","ts":1672304484978,
                    "data":{"s":"BTCUSDT","b":[["16493.50","0.006"],["16493.00","0.100"]],
                    "a":[["16611.00","0.029"],["16612.00","0.213"]],"u":18521288,"seq":7961638724},
                    "cts":1672304484976})").as_object();
                frame["topic"]=topic;
                auto& data=frame.at("data").as_object();
                data["s"]=symbol;
                check(cat::classify_stream_frame(*sub,frame)==F::snapshot&&
                    cat::classify_stream_frame(*unsub,frame)==F::ignored,"Bybit deep book snapshot");
                data["u"]=1;
                check(cat::classify_stream_frame(*sub,frame)==F::snapshot,"Bybit restart snapshot");
                data["a"].as_array()[1].as_array()[0]="16611.0";
                check(cat::classify_stream_frame(*sub,frame)==F::malformed,"Bybit duplicate price at different scale");
                data["a"]=bj::array{};
                data["b"]=bj::parse(R"([["30247.20","30.028"],["30240.00","0"]])");
                check(cat::classify_stream_frame(*sub,frame)==F::malformed,"Bybit zero size only deletes in delta");
                frame["type"]="delta";
                check(cat::classify_stream_frame(*sub,frame)==F::malformed,"Bybit restart requires snapshot");
                data["u"]=2;
                data["seq"]=9007199254740993ULL;
                check(cat::classify_stream_frame(*sub,frame)==F::delta,"Bybit delete delta and exact cross sequence");
                for(const auto* key:{"u","seq"}){
                    auto invalid=frame;
                    auto& counter=invalid.at("data").as_object().at(key);
                    for(const auto& value:bj::array{0,-1,1.5,"2",true}){
                        counter=value;
                        check(cat::classify_stream_frame(*sub,invalid)==F::malformed,"Bybit positive integer counters");
                    }
                }
                data["s"]="OTHER";
                check(cat::classify_stream_frame(*sub,frame)==F::malformed,"Bybit book symbol mismatch");
                data["s"]=symbol;
                for(const auto* key:{"u","seq","s","a","b"}){
                    auto bad=frame;
                    bad.at("data").as_object().erase(key);
                    check(cat::classify_stream_frame(*sub,bad)==F::malformed,"Bybit incomplete delta");
                }
                for(const auto* bad_level:{R"([[1,"2"]])",R"([["0","1"]])",R"([["1","-1"]])",
                    R"([["1","1e2"]])",R"([["1","2","3"]])"}){
                    data["b"]=bj::parse(bad_level);
                    check(cat::classify_stream_frame(*sub,frame)==F::malformed,"Bybit invalid price level");
                }
                auto& levels=data["b"].as_array();
                levels.clear();
                frame["type"]="snapshot";
                for(int i=depth;i>=1;--i)levels.push_back(bj::array{std::to_string(i+1),"1"});
                check(cat::classify_stream_frame(*sub,frame)==F::snapshot,"Bybit exact depth boundary");
                levels.push_back(bj::array{"1","1"});
                check(cat::classify_stream_frame(*sub,frame)==F::malformed,"Bybit snapshot depth overflow");
            }
        }
        check(!cat::prepare_stream(bybit_ws,"bybit.option.ws.orderbook-25",spot,C::subscribe,{17}),
            "Bybit option book requires a contract");
        const auto option_trade="bybit.option.ws.public-trade";
        const bj::object btc{{"base_coin","BTC"}};
        const auto opt=cat::prepare_stream(bybit_ws,option_trade,btc,C::subscribe,{17});
        const auto off=cat::prepare_stream(bybit_ws,option_trade,btc,C::unsubscribe,{18});
        check(opt&&off&&opt->rule.data==cat::StreamData::event&&
            opt->message==R"({"req_id":"17","op":"subscribe","args":["publicTrade.BTC"]})"&&
            off->message==R"({"req_id":"18","op":"unsubscribe","args":["publicTrade.BTC"]})",
            "Bybit option trades use base coin");
        check_limits(*opt,*off,"option");
        for(const auto* bad:{R"({"symbol":"BTC"})",R"({"base_coin":"btc"})",
            R"({"base_coin":"BTC-6JAN23-17500-C"})",R"({"base_coin":"BTC","symbol":"BTC"})"})
            check(!cat::prepare_stream(bybit_ws,option_trade,bj::parse(bad),C::subscribe,{17}),
                "Bybit option rejects wrong base parameters");
        auto response=bj::parse(R"({"type":"COMMAND_RESP","success":true,"conn_id":"demo",
            "data":{"successTopics":["publicTrade.BTC"],"failTopics":[]}})").as_object();
        check(cat::classify_stream_frame(*opt,response)==F::ack&&
            cat::classify_stream_frame(*off,response)==F::ack,"option COMMAND_RESP without echoed request id");
        response["req_id"]="18";
        check(cat::classify_stream_frame(*opt,response)==F::unrelated&&
            cat::classify_stream_frame(*off,response)==F::ack,"Bybit option exact unsubscribe req_id");
        response["req_id"]="17";
        check(cat::classify_stream_frame(*opt,response)==F::ack&&
            cat::classify_stream_frame(*off,response)==F::unrelated,"Bybit option exact subscribe req_id");
        response["op"]="unsubscribe";
        check(cat::classify_stream_frame(*opt,response)==F::unrelated,"Bybit conflicting option op");
        response["op"]="subscribe";
        response["data"]=bj::parse(R"({"successTopics":["publicTrade.BTCX"],"failTopics":[]})");
        check(cat::classify_stream_frame(*opt,response)==F::unrelated,"Bybit option exact topic required");
        response["data"]=bj::parse(R"({"successTopics":[],"failTopics":[]})");
        check(cat::classify_stream_frame(*opt,response)==F::malformed,"Bybit empty option response");
        response["data"]=bj::parse(R"({"successTopics":[],"failTopics":["publicTrade.BTC"]})");
        check(cat::classify_stream_frame(*opt,response)==F::nack,"Bybit option topic rejection overrides success");
        response["data"]=bj::parse(R"({"successTopics":["publicTrade.BTC"],"failTopics":["publicTrade.BTC"]})");
        check(cat::classify_stream_frame(*opt,response)==F::malformed,"Bybit ambiguous option ACK");
        response.erase("type");
        check(cat::classify_stream_frame(*opt,response)==F::malformed,"Bybit malformed topic lists cannot bypass validation");
        auto option_frame=bj::parse(R"({"topic":"publicTrade.BTC","type":"snapshot","id":"msg1","ts":1797403912112,
            "data":[{"T":1797403912110,"s":"BTC-24SEP27-35000-P-USDT","S":"Sell","v":"0.1","p":"12.50",
            "i":"trade1","BT":false,"RPI":false,"seq":1827,"mP":"12.51","iP":"81000","mIv":"0.62","iv":"0.61"}]})");
        check(cat::classify_stream_frame(*opt,option_frame)==F::event&&
            cat::classify_stream_frame(*off,option_frame)==F::ignored,"Bybit option trades are not coalescible snapshots");
        for(const auto* key:{"id","ts","data"}){
            auto invalid=option_frame;
            invalid.as_object().erase(key);
            check(cat::classify_stream_frame(*opt,invalid)==F::malformed,"Bybit option trade envelope");
        }
        for(const auto* key:{"T","s","S","v","p","i","BT","mP","iP","mIv","iv"}){
            auto invalid=option_frame;
            invalid.as_object().at("data").as_array().front().as_object().erase(key);
            check(cat::classify_stream_frame(*opt,invalid)==F::malformed,"Bybit option trade required fields");
        }
        auto& rows=option_frame.as_object().at("data").as_array();
        const auto first=rows.front();
        rows.push_back(first);
        rows.back().as_object()["T"]=1797403912109LL;
        check(cat::classify_stream_frame(*opt,option_frame)==F::malformed,"Bybit option trades must be ordered");
        rows.back()=first;
        for(const auto* symbol:{"BTCX-24SEP27-35000-P","ETH-24SEP27-35000-P","BTC","BTC-24SEP27-35000-X"}){
            rows.back().as_object()["s"]=symbol;
            check(cat::classify_stream_frame(*opt,option_frame)==F::malformed,"Bybit every trade must match exact base");
        }
        rows.back()=first;
        rows.back().as_object()["iv"]=0.61;
        check(cat::classify_stream_frame(*opt,option_frame)==F::malformed,"Bybit option IV must remain decimal text");
        const auto wire=[&](const std::string& category,const std::string& leaf,const std::string& channel,
            const std::string& suffix,cat::StreamData mode){
            const auto operation="bybit."+category+".ws."+leaf;
            const bool pool_topic=channel=="insurance"||channel=="adlAlert";
            const bj::object params{{pool_topic?"coin":"symbol",suffix}};
            const auto sub=cat::prepare_stream(bybit_ws,operation,params,C::subscribe,{17});
            const auto unsub=cat::prepare_stream(bybit_ws,operation,params,C::unsubscribe,{18});
            const auto topic=channel+"."+suffix;
            check(sub&&unsub&&sub->topic==topic&&sub->rule.data==mode&&
                sub->profile.endpoint=="wss://stream.bybit.com/v5/public/"+category&&
                bj::parse(sub->message)==bj::object{{"req_id","17"},{"op","subscribe"},{"args",bj::array{topic}}}&&
                bj::parse(unsub->message)==bj::object{{"req_id","18"},{"op","unsubscribe"},{"args",bj::array{topic}}},
                "Bybit additional market exact profile, topic, mode and wire");
            check_limits(*sub,*unsub,category);
            check(!cat::prepare_stream(bybit_ws,operation,bj::object{{pool_topic?"symbol":"coin",suffix}},
                C::subscribe,{17}),"Bybit additional market parameter names are exact");
            return *sub;
        };
        for(const auto* leaf:{"price-limit","orderbook-rpi","orderbook-full","insurance","adl-alert"})
            check(!snapshot->resolve_stream("bybit.option.ws."+std::string(leaf)),"Bybit unsupported option channel");
        for(const auto* leaf:{"insurance","adl-alert"}){
            check(!snapshot->resolve_stream("bybit.spot.ws."+std::string(leaf)),"Bybit unsupported spot pool");
            for(const auto* bad:{"BTC","USDT.BTC","usdt","inverse"}){
                check(!cat::prepare_stream(bybit_ws,"bybit.linear.ws."+std::string(leaf),
                    bj::object{{"coin",bad}},C::subscribe,{17}),"Bybit linear pool allowlist");
            }
            check(!cat::prepare_stream(bybit_ws,"bybit.inverse.ws."+std::string(leaf),
                bj::object{{"coin","USDT"}},C::subscribe,{17}),"Bybit inverse pool isolation");
        }
        for(const auto* category:{"linear","inverse"}){
            const auto symbol=std::string_view(category)=="linear"?"BTCUSDT":"BTCUSD";
            wire(category,"price-limit","priceLimit",symbol,cat::StreamData::snapshot);
            wire(category,"orderbook-rpi","orderbook.rpi",symbol,cat::StreamData::delta);
            wire(category,"orderbook-full","orderbook.full",symbol,cat::StreamData::delta);
        }
        const auto limits=wire("spot","price-limit","priceLimit","BTCUSDT",cat::StreamData::snapshot);
        auto prices=bj::parse(R"({"topic":"priceLimit.BTCUSDT","ts":1750059683782,
            "data":{"symbol":"BTCUSDT","buyLmt":"114450.00","sellLmt":"103550.00"}})").as_object();
        check(cat::classify_stream_frame(limits,prices)==F::snapshot,"Bybit price limit example");
        prices["type"]="delta";
        check(cat::classify_stream_frame(limits,prices)==F::malformed,"Bybit price limit has no delta mode");
        prices.erase("type");
        prices.at("data").as_object()["symbol"]="ETHUSDT";
        check(cat::classify_stream_frame(limits,prices)==F::malformed,"Bybit price limit symbol isolation");
        prices.at("data").as_object()["symbol"]="BTCUSDT";
        prices["data"]=bj::array{prices.at("data")};
        check(cat::classify_stream_frame(limits,prices)==F::snapshot,"Bybit price limit singleton table form");
        prices.at("data").as_array().front().as_object()["buyLmt"]=114450;
        check(cat::classify_stream_frame(limits,prices)==F::malformed,"Bybit price limit decimal strings");
        const auto insurance=wire("linear","insurance","insurance","USDT",cat::StreamData::event);
        wire("linear","insurance","insurance","USDC",cat::StreamData::event);
        const auto inverse_pool=wire("inverse","insurance","insurance","inverse",cat::StreamData::event);
        auto pool=bj::parse(R"({"topic":"insurance.USDT","type":"delta","ts":1747722930000,
            "data":[{"coin":"USDT","symbols":"GRIFFAINUSDT","balance":"25614.92972633","updateTime":"1747722930000"}]})").as_object();
        check(cat::classify_stream_frame(insurance,pool)==F::event,"Bybit insurance delta is a balance event");
        pool["type"]="snapshot";
        check(cat::classify_stream_frame(insurance,pool)==F::event,"Bybit insurance snapshot is not a full state");
        auto& balance=pool.at("data").as_array().front().as_object();
        balance["coin"]="USDC";
        check(cat::classify_stream_frame(insurance,pool)==F::malformed,"Bybit insurance exact pool");
        pool["topic"]="insurance.inverse";
        check(cat::classify_stream_frame(inverse_pool,pool)==F::malformed,"Bybit inverse rejects stablecoin pool");
        balance["coin"]="BTC";
        balance["symbols"]="BTCUSD";
        check(cat::classify_stream_frame(inverse_pool,pool)==F::event,"Bybit inverse settlement coin");
        balance["updateTime"]=1747722930000LL;
        check(cat::classify_stream_frame(inverse_pool,pool)==F::malformed,"Bybit insurance timestamp is text");
        pool["data"]=bj::parse(R"({"coin":"BTC","symbols":"BTCUSD","balance":"1","updateTime":"1"})");
        check(cat::classify_stream_frame(inverse_pool,pool)==F::malformed,"Bybit insurance requires a row array");
        const auto adl=wire("linear","adl-alert","adlAlert","USDT",cat::StreamData::event);
        wire("linear","adl-alert","adlAlert","USDC",cat::StreamData::event);
        const auto inverse_adl=wire("inverse","adl-alert","adlAlert","inverse",cat::StreamData::event);
        auto alert=bj::parse(R"({"topic":"adlAlert.USDT","type":"snapshot","ts":1757736794000,
            "data":[{"c":"USDT","s":"FWOGUSDT","b":-5421.29889888,"mb":-5421.29889888,
            "i_pr":-0.3,"pr":0,"adl_tt":10000,"adl_sr":-0.25}]})").as_object();
        check(cat::classify_stream_frame(adl,alert)==F::event,"Bybit ADL numeric example");
        alert["data"]=bj::parse(R"([{"c":"USDT","s":"FWOGUSDT","b":"-5421.29889888","mb":"",
            "i_pr":"-0.3","pr":"0","adl_tt":"10000","adl_sr":"-0.25"}])");
        check(cat::classify_stream_frame(adl,alert)==F::event,"Bybit ADL decimal table form");
        alert.at("data").as_array().front().as_object()["s"]="HYPEUSDT-01JAN27";
        check(cat::classify_stream_frame(adl,alert)==F::event,"Bybit ADL delivery symbol");
        alert.at("data").as_array().front().as_object()["pr"]="--0.25";
        check(cat::classify_stream_frame(adl,alert)==F::malformed,"Bybit ADL invalid signed ratio");
        alert["topic"]="adlAlert.inverse";
        alert["data"]=bj::parse(R"([{"c":"BTC","s":"BTCUSD","b":"10.2","mb":"",
            "i_pr":"-0.3","pr":"0","adl_tt":"10000","adl_sr":"-0.25"}])");
        check(cat::classify_stream_frame(inverse_adl,alert)==F::event,"Bybit inverse ADL coin");
        alert["type"]="delta";
        check(cat::classify_stream_frame(inverse_adl,alert)==F::event,"Bybit inverse ADL update");
        alert.at("data").as_array().front().as_object().erase("adl_sr");
        check(cat::classify_stream_frame(inverse_adl,alert)==F::malformed,"Bybit ADL requires stop ratio");
        const auto rpi=wire("spot","orderbook-rpi","orderbook.rpi","BTCUSDT",cat::StreamData::delta);
        auto rpi_frame=bj::parse(R"({"topic":"orderbook.rpi.BTCUSDT","ts":1752472188075,"type":"delta",
            "data":{"s":"BTCUSDT","b":[["121975.1","0.114259","0"],["121969.9","0","0"],
            ["121960.5","0","0.163986"]],"a":[["121990.8","0.441585","0.78821"]],
            "u":2258980,"seq":79683241099},"cts":1752472188067})").as_object();
        check(cat::classify_stream_frame(rpi,rpi_frame)==F::delta,"Bybit RPI deletion and separate sizes");
        rpi_frame["type"]="snapshot";
        auto& bids=rpi_frame.at("data").as_object().at("b").as_array();
        check(cat::classify_stream_frame(rpi,rpi_frame)==F::malformed,"Bybit RPI snapshot cannot delete");
        bids.erase(bids.begin()+1);
        check(cat::classify_stream_frame(rpi,rpi_frame)==F::snapshot,"Bybit RPI-only price is valid");
        bids.front().as_array().pop_back();
        check(cat::classify_stream_frame(rpi,rpi_frame)==F::malformed,"Bybit RPI requires three columns");
        bids.clear();
        for(int i=51;i>1;--i)bids.push_back(bj::array{std::to_string(i),"0","1"});
        check(cat::classify_stream_frame(rpi,rpi_frame)==F::snapshot,"Bybit RPI depth 50");
        bids.push_back(bj::array{"1","1","0"});
        check(cat::classify_stream_frame(rpi,rpi_frame)==F::malformed,"Bybit RPI depth 51 rejected");
        const auto full=wire("spot","orderbook-full","orderbook.full","MNTUSDT",cat::StreamData::delta);
        auto full_frame=bj::parse(R"({"topic":"orderbook.full.MNTUSDT","ts":1784103477732,"type":"delta",
            "data":{"s":"MNTUSDT","b":[["0.4758","2342.47"],["0.4757","1735.35"]],"a":[],
            "u":278547,"seq":1501100579},"cts":1784103477730})").as_object();
        check(cat::classify_stream_frame(full,full_frame)==F::delta,"Bybit full book delta only");
        auto reversed=full_frame;
        reversed.at("data").as_object()["a"]=bj::parse(R"([["1.2","1"],["1.1","0"]])");
        check(cat::classify_stream_frame(full,reversed)==F::malformed,"Bybit full asks ordered even for deletes");
        full_frame["type"]="snapshot";
        check(cat::classify_stream_frame(full,full_frame)==F::malformed,"Bybit full book has no WS snapshot");
        full_frame["type"]="delta";
        auto& full_data=full_frame.at("data").as_object();
        full_data["u"]=1;
        full_data["b"]=bj::array{};
        check(cat::classify_stream_frame(full,full_frame)==F::delta,"Bybit full reset is not a WS baseline");
        const auto spot_kline=cat::prepare_stream(bybit_ws,"bybit.spot.ws.kline",bj::object{{"symbol","BTCUSDT"},{"interval","5"}},C::subscribe,{17,1700000000});
        check(spot_kline && spot_kline->topic=="kline.5.BTCUSDT","Bybit spot kline topic");
        check(!cat::prepare_stream(bybit_ws,"bybit.spot.ws.kline",bj::object{{"symbol","BTCUSDT"},{"interval","1m"}},C::subscribe,{17,1700000000}),"Bybit kline rejects foreign interval format");
        const auto kline_msg=bj::parse(R"({"topic":"kline.5.BTCUSDT","type":"snapshot","ts":1672324988882,"data":[{"start":1672324800000,"end":1672325099999,"interval":"5","open":"16649.5","close":"16677","high":"16677","low":"16608","volume":"2.081","turnover":"34666.4005","confirm":false}]})");
        check(cat::classify_stream_frame(*spot_kline,kline_msg)==F::event,"Bybit kline frame event");
        const auto lin_ticker=cat::prepare_stream(bybit_ws,"bybit.linear.ws.ticker",spot,C::subscribe,{17,1700000000});
        const auto lin_unsub=cat::prepare_stream(bybit_ws,"bybit.linear.ws.ticker",spot,C::unsubscribe,{18,1700000000});
        check(lin_ticker && lin_unsub && lin_ticker->profile.endpoint=="wss://stream.bybit.com/v5/public/linear","Bybit linear endpoint");
        check(cat::classify_stream_frame(*lin_ticker,bj::parse(R"({"topic":"tickers.BTCUSDT","type":"snapshot","cs":10,"data":{"symbol":"BTCUSDT","lastPrice":"66666.60"}})"))==F::snapshot,"Bybit linear ticker snapshot");
        check(cat::classify_stream_frame(*lin_ticker,bj::parse(R"({"topic":"tickers.BTCUSDT","type":"delta","cs":14,"data":{"symbol":"BTCUSDT","markPrice":"66667.00"}})"))==F::delta,"Bybit linear ticker delta without lastPrice");
        check(cat::classify_stream_frame(*lin_unsub,bj::parse(R"({"topic":"tickers.BTCUSDT","type":"delta","data":{"symbol":"BTCUSDT","markPrice":"66667.00"}})"))==F::ignored,"Bybit unsubscribe ignores ticker push");
        const auto inv_book=cat::prepare_stream(bybit_ws,"bybit.inverse.ws.orderbook-1",bj::object{{"symbol","BTCUSD"}},C::subscribe,{17,1700000000});
        const auto inv_liq=cat::prepare_stream(bybit_ws,"bybit.inverse.ws.all-liquidation",bj::object{{"symbol","BTCUSD"}},C::subscribe,{17,1700000000});
        check(inv_book && inv_liq && inv_book->profile.endpoint=="wss://stream.bybit.com/v5/public/inverse","Bybit inverse endpoint");
        check(cat::classify_stream_frame(*inv_liq,bj::parse(R"({"topic":"allLiquidation.BTCUSD","type":"snapshot","ts":1739502303204,"data":[{"T":1739502302929,"s":"BTCUSD","S":"Sell","v":"20000","p":"50000.5"}]})"))==F::event,"Bybit liquidation event");
        check(cat::classify_stream_frame(*inv_liq,bj::parse(R"({"topic":"allLiquidation.BTCUSD","type":"snapshot","ts":1739502303204,"data":[{"T":1739502302929,"s":"BTCUSD","S":"Long","v":"20000","p":"50000.5"}]})"))==F::malformed,"Bybit liquidation side check");
        const auto opt_ticker=cat::prepare_stream(bybit_ws,"bybit.option.ws.ticker",bj::object{{"symbol","BTC-6JAN23-17500-C"}},C::subscribe,{17,1700000000});
        check(opt_ticker && opt_ticker->profile.endpoint=="wss://stream.bybit.com/v5/public/option","Bybit option symbol and endpoint");
        check(!cat::prepare_stream(bybit_ws,"bybit.option.ws.ticker",bj::object{{"symbol","BTC--6JAN23"}},C::subscribe,{17,1700000000}),"Bybit option rejects double dash");
        check(cat::classify_stream_frame(*opt_ticker,bj::parse(R"({"topic":"tickers.BTC-6JAN23-17500-C","ts":1672917511074,"data":{"symbol":"BTC-6JAN23-17500-C","lastPrice":"10"}})"))==F::snapshot,"Bybit option snapshot without type");
        check(cat::classify_stream_frame(*opt_ticker,bj::parse(R"({"topic":"tickers.BTC-6JAN23-17500-C","type":"snapshot","ts":1672917511074,"data":{"symbol":"BTC-6JAN23-17500-C","lastPrice":"10"}})"))==F::snapshot,"Bybit option snapshot with type");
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
