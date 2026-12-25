#include "catalog/http_contract.hpp"
#include "exchanges/registry.hpp"
#include <qxs/json.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace
{
    namespace cat=quaxis::gateway::catalog;
    namespace ex=quaxis::gateway::exchanges;
    namespace bj=boost::json;
    namespace fs=std::filesystem;
    using namespace std::chrono_literals;
    using E=cat::PrepareIssue;
    void check(bool result,const char* label) {if (!result) throw std::runtime_error(label);}
    struct Temp {
        fs::path path;
        Temp() {auto s=(fs::temp_directory_path()/"qxs-http-contract-XXXXXX").string();
            const auto* p=::mkdtemp(s.data());check(p!=nullptr,"mkdtemp");path=p;}
        ~Temp(){std::error_code ec;fs::remove_all(path,ec);}
        Temp(const Temp&)=delete;
        Temp& operator=(const Temp&)=delete;
    };
    bj::value read(const fs::path& path) {
        auto value=qxs::load_json(path);check(value.has_value(),"read fixture");return std::move(*value);
    }
    void write(const fs::path& path,const bj::value& value) {
        std::ofstream out(path,std::ios::binary|std::ios::trunc);out<<bj::serialize(value)<<'\n';
        out.close();check(static_cast<bool>(out),"write fixture");
    }
    cat::PreparedHttp prepare(const cat::MultiRevision& snapshot,std::string_view id,std::string_view raw) {
        auto resolved=snapshot.resolve(id);check(resolved.has_value(),"resolve descriptor");
        auto result=cat::prepare_public_http(*resolved->revision,id,raw);
        if (!result) throw std::runtime_error("prepare failed: "+std::string(id)+" issue="+std::to_string(static_cast<int>(result.error())));
        return std::move(*result);
    }
    void reject(const cat::MultiRevision& snapshot,std::string_view id,std::string_view raw,E issue=E::invalid_parameters) {
        auto resolved=snapshot.resolve(id);check(resolved.has_value(),"resolve for rejection");
        auto result=cat::prepare_public_http(*resolved->revision,id,raw);
        check(!result && result.error()==issue,"request must be rejected");
    }
    void weight(const cat::PreparedHttp& req,std::uint64_t expected) {
        unsigned windows=0;
        for (const auto& charge:req.charges) if (charge.group=="local.binance.spot.request-weight") {
            check(charge.weight==expected,"calculated weight");
            check((charge.window==1s && charge.maximum==100) || (charge.window==60s && charge.maximum==1200),"quota window");
            ++windows;
        }
        check(windows==2,"both quota windows");
    }
    void fixtures(const fs::path& root,const cat::MultiRevision& snapshot) {
        // Все объявленные runtime descriptors, а не только отдельные
        // примеры: проверяем запрос и success fixture для каждой новой операции.
        for (const char* exchange:{"bitget","binance","bingx","bybit","gate"}) {
            const auto dir=root/exchange;
            const auto manifest=read(dir/"manifest.json");
            for (const auto& name:manifest.as_object().at("operations").as_array()) {
                const auto operations=read(dir/std::string(name.as_string().data(),name.as_string().size()));
                for (const auto& descriptor:operations.as_array()) {
                    const auto& d=descriptor.as_object();
                    if(d.at("auth").as_string()!="none")continue;
                    const auto id=std::string(d.at("id").as_string().c_str());
                    const auto last=id.substr(id.rfind('.')+1);
                    const auto request=dir/"examples"/(last+".request.json");
                    const auto success=dir/"examples"/(last+".success.json");
                    if (!fs::exists(request)) continue; // прежние time/UTA fixtures проверяются отдельно
                    const auto params=read(request);
                    (void)prepare(snapshot,id,bj::serialize(params));
                    const auto resolved=snapshot.resolve(id);check(resolved.has_value(),"fixture resolve");
                    check(resolved->revision->validate_response(id,"success",read(success))==cat::Verdict::valid,"new success fixture");
                }
            }
        }
    }
    void synthetic(const fs::path& source,const cat::Registry& registry) {
        // Проверяем общий serializer и deny-by-default header policy без
        // выдуманного внешнего API. Только временный локальный fixture.
        Temp tmp;
        const auto dir=tmp.path/"binance";fs::create_directories(dir);
        for (const char* file:{"manifest.json","profiles.json","coverage.json","errors.json","protocols.json"})
            fs::copy_file(source/"binance"/file,dir/file);
        for (const char* sub:{"schemas","rest"}) fs::copy(source/"binance"/sub,dir/sub,fs::copy_options::recursive);
        const auto file=dir/"rest/spot-v3/market.json";
        auto operations=read(file);
        auto& op=operations.as_array()[0].as_object();
        op["method"]="POST";op["retry"]="none";op["body_format"]="form";
        op["parameters"]=bj::parse(R"([{"name":"values","in":"query","serialization":"repeated"},{"name":"list","in":"query","serialization":"comma_separated"},{"name":"memo","in":"body"},{"name":"x-example","in":"header"}])");
        write(dir/"schemas/empty-request.json",bj::parse(R"({"type":"object","properties":{"values":{"type":"array","items":{"type":"string"}},"list":{"type":"array","items":{"type":"string"}},"memo":{"type":"string"},"x-example":{"type":"string"}},"required":["values","list","memo","x-example"],"additionalProperties":false})"));
        write(file,operations);
        const auto* adapter=registry.find("binance");check(adapter!=nullptr,"test adapter");
        auto trust=adapter->trust;
        check(!cat::Revision::load(dir,trust),"untrusted custom header");
        trust.rest_profiles.at("spot-v3").parameter_headers.insert("x-example");
        auto loaded=cat::Revision::load(dir,trust);check(loaded.has_value(),"synthetic form descriptor");
        constexpr auto id="binance.spot.market.time";
        auto form=cat::prepare_public_http(**loaded,id,R"({"memo":"a + b&c","x-example":"test","values":["a+b","x&y"],"list":["a","b"]})");
        check(form && form->query=="values=a%2Bb&values=x%26y&list=a%2Cb" &&
            form->body=="memo=a+%2B+b%26c" && form->content_type=="application/x-www-form-urlencoded" &&
            form->headers.size()==1 && form->headers[0].first=="x-example" && form->headers[0].second=="test","form/repeat/CSV/header wire bytes");
        auto injection=cat::prepare_public_http(**loaded,id,R"({"memo":"ok","x-example":"bad\r\nHost: evil","values":["a"],"list":["b"]})");
        check(!injection,"header CRLF injection");
        auto comma=cat::prepare_public_http(**loaded,id,R"({"memo":"ok","x-example":"ok","values":["a"],"list":["a,b"]})");
        check(!comma,"ambiguous CSV");
        // Один и тот же schema/request в JSON body: никаких form bytes.
        op["body_format"]="json";
        write(file,operations);loaded=cat::Revision::load(dir,trust);check(loaded.has_value(),"synthetic JSON descriptor");
        auto body=cat::prepare_public_http(**loaded,id,R"({"memo":"0.000000000000000000123","x-example":"ok","values":["a"],"list":["b"]})");
        check(body && body->body==R"({"memo":"0.000000000000000000123"})" && body->content_type=="application/json","exact decimal string body");
        // Policy не имеет права разрешить транспортный Host даже явно.
        trust.rest_profiles.at("spot-v3").parameter_headers.insert("host");
        check(!cat::Revision::load(dir,trust),"transport header forbidden");
    }
    void test(const fs::path& root) {
        auto registry=ex::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(*registry);auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog set");
        const auto& s=**snapshot;
        constexpr auto price="binance.spot.market.price-ticker",rules="binance.spot.market.execution-rules";
        auto one=prepare(s,price,R"({"symbol":"BTCUSDT"})");
        check(one.target()=="/api/v3/ticker/price?symbol=BTCUSDT" && one.origin=="https://api.binance.com" && one.body.empty(),"single ticker wire");weight(one,2);
        auto several=prepare(s,price,R"({"symbols":["BTCUSDT","ETHUSDT"]})");
        check(several.query=="symbols=%5B%22BTCUSDT%22%2C%22ETHUSDT%22%5D","JSON array in query");weight(several,4);
        weight(prepare(s,price,"{}"),4);
        weight(prepare(s,rules,R"({"symbols":["BTCUSDT","ETHUSDT","SOLUSDT"]})"),6);
        weight(prepare(s,rules,"{}"),40);
        reject(s,price,R"({"symbol":"BTCUSDT","symbols":["ETHUSDT"]})");
        reject(s,price,R"({"symbol":"BTCUSDT","symbol":"ETHUSDT"})");
        reject(s,price,R"({"symbol":1.25})",E::indeterminate_precision);
        reject(s,price,R"({"url":"https://evil.example"})");
        auto limited=cat::prepare_public_http(*s.exchange("binance"),price,R"({"symbol":"BTCUSDT"})",4);
        check(!limited && limited.error()==E::resource_limit,"bounded request input");
        constexpr auto pair="gate.v4.spot.currency-pair";
        auto path=prepare(s,pair,R"({"currency_pair":"BTC_USDT"})");
        check(path.path=="/api/v4/spot/currency_pairs/BTC_USDT" && path.query.empty(),"path substitution");
        for (auto raw:{R"({"currency_pair":".."})",R"({"currency_pair":"BTC/USDT"})",R"({"currency_pair":"%2F"})",R"({"currency_pair":"https://evil"})",R"({})"}) reject(s,pair,raw);
        auto bingx=prepare(s,"bingx.swap.market.ticker",R"({"symbol":"BTC-USDT"})");
        check(bingx.target()=="/openApi/swap/v2/quote/ticker?symbol=BTC-USDT","BingX query");
        auto contracts=prepare(s,"bingx.swap.market.contracts",R"({"symbol":"BTC-USDT"})");
        check(contracts.target()=="/openApi/swap/v2/quote/contracts?symbol=BTC-USDT","BingX symbol filter");
        constexpr auto klines="bingx.swap.market.klines",book="bingx.swap.market.book-ticker";
        const auto bars=prepare(s,klines,R"({"symbol":"BTC-USDT","interval":"1m","timeZone":0,"limit":1440})");
        const auto bbo=prepare(s,book,R"({"symbol":"BTC-USDT"})");
        check(bars.target()=="/openApi/swap/v3/quote/klines?symbol=BTC-USDT&interval=1m&timeZone=0&limit=1440" &&
              bbo.target()=="/openApi/swap/v2/quote/bookTicker?symbol=BTC-USDT" && bars.origin==bbo.origin,"BingX REST version and exact query");
        for(const auto* request:{&bars,&bbo}){
            check(std::ranges::any_of(request->charges,[](const auto& charge){
                return charge.group=="bingx.market-data-ip"&&charge.maximum==500&&charge.weight==1&&charge.window==std::chrono::seconds(10);
            }),"shared BingX market-data quota across versions");
        }
        reject(s,klines,R"({"symbol":"BTC-USDT","interval":"1d","limit":1001})");
        reject(s,klines,R"({"symbol":"BTC-USDT","interval":"1m","limit":1441})");
        reject(s,klines,R"({"symbol":"BTC-USDT","interval":"1d","startTime":1700000000001,"endTime":1700000000000})");
        reject(s,klines,R"({"symbol":"BTC-USDT","interval":"1d","timeZone":"UTC"})");
        const auto demo_bars=prepare(s,"bingx.vst.market.klines",R"({"symbol":"BTC-USDT","interval":"1m","timeZone":"8","limit":1000})");
        check(demo_bars.origin=="https://open-api-vst.bingx.com"&&demo_bars.query.ends_with("timeZone=8&limit=1000"),"BingX VST isolated bars");
        reject(s,"bingx.vst.market.klines",R"({"symbol":"BTC-USDT","interval":"1m","limit":1001})");
        reject(s,book,R"({"symbol":"BTCUSDT"})");
        const auto bx=s.exchange("bingx");
        for(const auto* id:{klines,book}){
            const auto leaf=std::string_view(id).substr(std::string_view(id).rfind('.')+1);
            const auto fixture=qxs::load_json(root/"bingx"/"examples"/(std::string(leaf)+".success.json"));
            check(fixture&&bx->validate_response(id,"success",*fixture)==cat::Verdict::valid,"BingX official response fixture");
        }
        check(bx->validate_response(book,"success",bj::parse(R"({"code":0,"msg":"","data":{"book_ticker":[]}})"))==cat::Verdict::invalid,"BingX BBO shape");
        for(const auto* leaf:{"depth","trades","funding-rate","premium-index","open-interest","mark-price-klines","trading-rules","trading-schedule"}){
            const auto stem="swap-market-"+std::string(leaf), id="bingx.swap.market."+std::string(leaf);
            const auto arguments=qxs::load_json(root/"bingx"/"examples"/(stem+".request.json"));
            const auto fixture=qxs::load_json(root/"bingx"/"examples"/(stem+".success.json"));
            check(arguments&&fixture&&bx->validate_response(id,"success",*fixture)==cat::Verdict::valid,"BingX current market response fixture");
            const auto call=prepare(s,id,bj::serialize(*arguments));
            check(call.headers.empty()&&call.body.empty()&&call.origin==bars.origin,"BingX market public GET");
        }
        check(prepare(s,"bingx.swap.market.open-interest","{}").path=="/openApi/swap/v3/quote/openInterest","use newest open interest");
        reject(s,"bingx.swap.market.depth",R"({"symbol":"BTC-USDT","limit":30})");
        reject(s,"bingx.swap.market.trading-rules",R"({"symbol":"BTC-USDT"})");
        reject(s,"bingx.swap.market.trading-schedule",R"({"startTime":1700000000000})");
        auto bitget=prepare(s,"bitget.uta.market.instruments",R"({"symbol":"BTCUSDT","category":"SPOT"})");
        check(bitget.query=="category=SPOT&symbol=BTCUSDT","descriptor order, not JSON input order");
        constexpr auto instruments="bybit.v5.market.instruments";
        auto page=prepare(s,instruments,R"({"category":"linear","limit":200,"cursor":"next+page="})");
        check(page.query=="category=linear&limit=200&cursor=next%2Bpage%3D" && page.cursor.has_value(),"cursor query");
        auto token=cat::read_next_cursor(page,bj::parse(R"({"result":{"nextPageCursor":"next+page="}})"));
        check(token && *token && **token=="next+page=","opaque next page");
        auto last=cat::read_next_cursor(page,bj::parse(R"({"result":{"nextPageCursor":""}})"));
        check(last && !*last,"terminal page");
        check(!cat::read_next_cursor(page,bj::object{}),"missing cursor not terminal");
        check(!cat::read_next_cursor(page,bj::parse(R"({"result":{"nextPageCursor":"abc"}})"),2),"cursor bound");
        auto spot=prepare(s,instruments,R"({"category":"spot"})");
        check(!spot.cursor && !cat::read_next_cursor(spot,bj::object{}),"spot has no cursor pagination");
        reject(s,instruments,R"({"category":"spot","cursor":"abc"})");
        reject(s,instruments,R"({"category":"spot","limit":100})");
        constexpr auto by_kline="bybit.v5.market.kline",by_book="bybit.v5.market.orderbook",by_trades="bybit.v5.market.recent-trade";
        const auto by_candle=prepare(s,by_kline,R"({"end":1670608800000,"interval":"60","symbol":"BTCUSD","start":1670601600000})");
        check(by_candle.origin=="https://api.bybit.com"&&by_candle.headers.empty()&&by_candle.body.empty()&&
              by_candle.target()=="/v5/market/kline?symbol=BTCUSD&interval=60&start=1670601600000&end=1670608800000",
              "Bybit public GET, exact query and server-side category default");
        const auto ob=prepare(s,by_book,R"({"category":"option","symbol":"BTC-25DEC26-90000-C-USDT","limit":25})");
        const auto trades=prepare(s,by_trades,R"({"category":"option","baseCoin":"BTC","optionType":"Call","limit":1000})");
        for(const auto* req:{&by_candle,&ob,&trades}){
            check(std::ranges::any_of(req->charges,[](const auto& charge){
                return charge.group=="bybit.common-ip"&&charge.maximum==600&&charge.window==5s;
            }),"Bybit shared IP budget");
            check(std::ranges::any_of(req->charges,[](const auto& charge){
                return charge.group.starts_with("local.bybit.v5.market.")&&charge.maximum==10&&charge.window==1s;
            }),"Bybit local endpoint ceiling");
        }
        reject(s,by_book,R"({"category":"option","symbol":"BTC-25DEC26-90000-C-USDT","limit":26})");
        reject(s,by_trades,R"({"category":"spot","symbol":"BTCUSDT","limit":61})");
        reject(s,by_trades,R"({"category":"linear","baseCoin":"BTC"})");
        reject(s,by_trades,R"({"category":"spot"})");
        reject(s,by_trades,R"({"category":"spot","symbol":"BTCUSDT","cursor":"x"})");
        reject(s,by_trades,R"({"category":"spot","symbol":"btcusdt"})");
        reject(s,by_kline,R"({"symbol":"BTCUSDT","interval":"1","start":9007199254740993,"end":9007199254740992})");
        const auto by=s.exchange("bybit");
        check(!s.resolve("bybit.v5.order.create")&&!s.resolve("bybit.v5.asset.balance.all-balance"),
              "Bybit writes and unresolved shared routes are absent");
        const auto invalid_money=bj::parse(R"({"retCode":0,"retMsg":"OK","retExtInfo":{},"time":1,"result":{"category":"spot","symbol":"BTCUSDT","list":[["1","0.1","0.2","0.1",0.15,"0.003","0.04"]]}})");
        check(by->validate_response(by_kline,"success",invalid_money)==cat::Verdict::invalid,"numeric price is not a decimal string");
        // Все десять рассмотренных контрактов — проверка wire и общих квот.
        struct StatsCase {const char* id; const char* raw; const char* query; std::uint64_t maximum;};
        const StatsCase stats_cases[]{
            {"bitget.uta.market.futures-account-long-short",R"({"symbol":"BTCUSDT","period":"5m"})","symbol=BTCUSDT&period=5m",10U},
            {"bitget.uta.market.futures-active-buy-sell",R"({"symbol":"BTCUSDT","period":"1d"})","symbol=BTCUSDT&period=1d",1U},
            {"bitget.uta.market.futures-long-short",R"({"symbol":"BTCUSDT","period":"1Dutc"})","symbol=BTCUSDT&period=1Dutc",10U},
            {"bitget.uta.market.futures-position-long-short",R"({"symbol":"BTCUSDT","period":"5m"})","symbol=BTCUSDT&period=5m",10U},
            {"bitget.uta.market.margin-isolated-borrow",R"({"symbol":"BTCUSDT","period":"30d"})","symbol=BTCUSDT&period=30d",1U},
            {"bitget.uta.market.margin-loan-growth",R"({"symbol":"BTCUSDT","period":"30d","coin":"BTC"})","symbol=BTCUSDT&period=30d&coin=BTC",1U},
            {"bitget.uta.market.margin-long-short",R"({"symbol":"BTCUSDT","period":"30d","coin":"BTC"})","symbol=BTCUSDT&period=30d&coin=BTC",1U},
            {"bitget.uta.market.spot-fund-flow",R"({"symbol":"BTCUSDT","period":"1d"})","symbol=BTCUSDT&period=1d",1U},
            {"bitget.uta.market.spot-net-flow",R"({"symbol":"BTCUSDT"})","symbol=BTCUSDT",1U},
            {"bitget.uta.market.spot-whale-flow",R"({"symbol":"BTCUSDT"})","symbol=BTCUSDT",1U},
        };
        for (const auto& c:stats_cases) {
            const auto req=prepare(s,c.id,c.raw);
            check(req.query==c.query && req.body.empty(),"Bitget statistics exact wire");
            bool endpoint=false, aggregate=false;
            for (const auto& charge:req.charges) {
                if(charge.group==c.id){check(charge.maximum==c.maximum && charge.weight==1 && charge.window==1s,"statistics endpoint quota");endpoint=true;}
                if(charge.group=="bitget.common-ip"){check(charge.maximum==8000 && charge.weight==1 && charge.window==60s,"statistics shared quota");aggregate=true;}
            }
            check(endpoint && aggregate,"both quota windows");
            check(prepare(s,c.id,R"({"symbol":"BTCUSDT"})").query=="symbol=BTCUSDT","server defaults omitted");
            reject(s,c.id,"{}");
            reject(s,c.id,R"({"symbol":"BTCUSDT","unknown":"x"})");
            reject(s,c.id,R"({"symbol":true})");
        }
        reject(s,"bitget.uta.market.futures-long-short",R"({"symbol":"BTCUSDT","period":"1d"})");
        reject(s,"bitget.uta.market.futures-account-long-short",R"({"symbol":"BTCUSDT","period":"1Dutc"})");
        reject(s,"bitget.uta.market.futures-position-long-short",R"({"symbol":"BTCUSDT","period":"1Dutc"})");
        reject(s,"bitget.uta.market.margin-loan-growth",R"({"symbol":"BTCUSDT","period":"5m"})");
        reject(s,"bitget.uta.market.spot-fund-flow",R"({"symbol":"BTCUSDT","period":"5m"})");
        const auto stats_revision=s.exchange("bitget");
        const auto empty_stats=bj::parse(R"({"code":"00000","msg":"success","requestTime":1,"data":[]})");
        check(stats_revision->validate_response("bitget.uta.market.futures-long-short","success",empty_stats)==cat::Verdict::valid,"empty statistics valid");
        check(stats_revision->validate_response("bitget.uta.market.spot-fund-flow","success",empty_stats)==cat::Verdict::invalid,"spot-fund-flow object not array");
        const auto wrong_numeric=bj::parse(R"({"code":"00000","msg":"success","requestTime":1,"data":[{"longRatio":0.01}]})");
        check(stats_revision->validate_response("bitget.uta.market.futures-long-short","success",wrong_numeric)==cat::Verdict::invalid,"ratio must remain string");

        // Весь оставшийся публичный контур Bitget: точные target bytes,
        // числовые ограничения строк и независимые quota windows.
        struct PublicCase {const char* id;const char* raw;const char* target;std::uint64_t maximum;};
        const PublicCase public_cases[]{
            {"bitget.uta.market.current-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/current-fund-rate?category=USDT-FUTURES&symbol=BTCUSDT",20U},
            {"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"1","limit":"2"})","/api/v3/market/history-fund-rate?category=USDT-FUTURES&symbol=BTCUSDT&cursor=1&limit=2",20U},
            {"bitget.uta.market.index-components",R"({"symbol":"BTCUSDT"})","/api/v3/market/index-components?symbol=BTCUSDT",10U},
            {"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","limit":"2"})","/api/v3/market/liquidations?category=USDT-FUTURES&symbol=BTCUSDT&limit=2",5U},
            {"bitget.uta.market.open-interest",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/open-interest?category=USDT-FUTURES&symbol=BTCUSDT",20U},
            {"bitget.uta.market.open-interest-history",R"({"symbol":"BTCUSDT","period":"5m"})","/api/v3/market/open-interest-history?symbol=BTCUSDT&period=5m",10U},
            {"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5"})","/api/v3/market/candles?category=SPOT&symbol=BTCUSDT&interval=1m&limit=5",20U},
            {"bitget.uta.market.coins",R"({"coin":"BTC"})","/api/v3/market/coins?coin=BTC",20U},
            {"bitget.uta.market.fills",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})","/api/v3/market/fills?category=SPOT&symbol=BTCUSDT&limit=5",20U},
            {"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})","/api/v3/market/history-candles?category=SPOT&symbol=BTCUSDT&interval=1D&startTime=1687708800000&endTime=1688313600000&limit=5",20U},
            {"bitget.uta.market.orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})","/api/v3/market/orderbook?category=SPOT&symbol=BTCUSDT&limit=5",20U},
            {"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})","/api/v3/market/rpi-orderbook?category=SPOT&symbol=BTCUSDT&limit=5",10U},
            {"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLUSDT","type":"paid","cursor":"1","limit":"2"})","/api/v3/market/cash-dividend-records?symbol=AAPLUSDT&type=paid&cursor=1&limit=2",10U},
            {"bitget.uta.market.fee-group",R"({"category":"SPOT","group":"GROUP_A"})","/api/v3/market/fee-group?category=SPOT&group=GROUP_A",5U},
            {"bitget.uta.market.proof-of-reserves",R"({})","/api/v3/market/proof-of-reserves",20U},
            {"bitget.uta.market.score-weights",R"({"category":"SPOT"})","/api/v3/market/score-weights?category=SPOT",5U},
            {"bitget.uta.market.split-records",R"({})","/api/v3/market/split-records",5U},
            {"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":"en_US"})","/api/v3/public/annoucements?annType=api_trading&limit=2&language=en_US",20U},
            {"bitget.uta.market.discount-rate",R"({})","/api/v3/market/discount-rate",20U},
            {"bitget.uta.market.margin-loans",R"({"coin":"BTC","level":"vip0"})","/api/v3/market/margin-loans?coin=BTC&level=vip0",20U},
            {"bitget.uta.market.margin-loans-all",R"({"coin":"BTC","level":"vip0"})","/api/v3/market/margin-loans-all?coin=BTC&level=vip0",20U},
            {"bitget.uta.market.oi-limit",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/oi-limit?symbol=BTCUSDT&category=USDT-FUTURES",10U},
            {"bitget.uta.market.position-tier",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/position-tier?category=USDT-FUTURES&symbol=BTCUSDT",20U},
            {"bitget.uta.market.risk-reserve",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/risk-reserve?category=USDT-FUTURES&symbol=BTCUSDT",20U},
            {"bitget.uta.market.risk-reserve-all",R"({"category":"USDT-FUTURES"})","/api/v3/market/risk-reserve-all?category=USDT-FUTURES",3U},
            {"bitget.uta.market.risk-reserve-hour",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/risk-reserve-hour?category=USDT-FUTURES&symbol=BTCUSDT",20U},
        };
        for(const auto& c:public_cases){
            const auto req=prepare(s,c.id,c.raw);
            check(req.target()==c.target && req.body.empty(),"Bitget public exact wire");
            bool endpoint=false,aggregate=false;
            for(const auto& charge:req.charges){
                if(charge.group==c.id){check(charge.maximum==c.maximum && charge.weight==1 && charge.window==1s,"Bitget public endpoint quota");endpoint=true;}
                if(charge.group=="bitget.common-ip"){check(charge.maximum==8000 && charge.weight==1 && charge.window==60s,"Bitget public common quota");aggregate=true;}
            }
            check(endpoint && aggregate,"Bitget public both windows");
        }
        reject(s,"bitget.uta.market.current-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.current-fund-rate",R"({"category":true,"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.current-fund-rate",R"({"category":"USDT-FUTURES","symbol":true})");
        reject(s,"bitget.uta.market.current-fund-rate",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"1","limit":"2","unknown":"x"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"symbol":"BTCUSDT","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":true,"symbol":"BTCUSDT","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":true,"cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":true,"limit":"2"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"1","limit":true})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.index-components",R"({"symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.index-components",R"({})");
        reject(s,"bitget.uta.market.index-components",R"({"symbol":true})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","limit":"2","unknown":"x"})");
        reject(s,"bitget.uta.market.liquidations",R"({"symbol":"BTCUSDT","limit":"2"})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":true,"symbol":"BTCUSDT","limit":"2"})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","symbol":true,"limit":"2"})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","limit":true})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","limit":"2","cursor":true})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","limit":"2"})");
        reject(s,"bitget.uta.market.open-interest",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.open-interest",R"({"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.open-interest",R"({"category":true,"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.open-interest",R"({"category":"USDT-FUTURES","symbol":true})");
        reject(s,"bitget.uta.market.open-interest",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.open-interest-history",R"({"symbol":"BTCUSDT","period":"5m","unknown":"x"})");
        reject(s,"bitget.uta.market.open-interest-history",R"({"period":"5m"})");
        reject(s,"bitget.uta.market.open-interest-history",R"({"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.open-interest-history",R"({"symbol":true,"period":"5m"})");
        reject(s,"bitget.uta.market.open-interest-history",R"({"symbol":"BTCUSDT","period":true})");
        reject(s,"bitget.uta.market.open-interest-history",R"({"symbol":"BTCUSDT","period":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5","unknown":"x"})");
        reject(s,"bitget.uta.market.candles",R"({"symbol":"BTCUSDT","interval":"1m","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","interval":"1m","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":true,"symbol":"BTCUSDT","interval":"1m","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":true,"interval":"1m","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":true,"limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5","startTime":true})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5","endTime":true})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5","type":true})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":true})");
        reject(s,"bitget.uta.market.candles",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","interval":"1m","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"INVALID_ENUM","limit":"5"})");
        reject(s,"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5","type":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.coins",R"({"coin":"BTC","unknown":"x"})");
        reject(s,"bitget.uta.market.coins",R"({"coin":true})");
        reject(s,"bitget.uta.market.fills",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5","unknown":"x"})");
        reject(s,"bitget.uta.market.fills",R"({"symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.fills",R"({"category":"SPOT","limit":"5"})");
        reject(s,"bitget.uta.market.fills",R"({"category":true,"symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.fills",R"({"category":"SPOT","symbol":true,"limit":"5"})");
        reject(s,"bitget.uta.market.fills",R"({"category":"SPOT","symbol":"BTCUSDT","limit":true})");
        reject(s,"bitget.uta.market.fills",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5","unknown":"x"})");
        reject(s,"bitget.uta.market.history-candles",R"({"symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":true,"symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":true,"interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":true,"startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":true,"endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":true,"limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5","type":true})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":true})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"INVALID_ENUM","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})");
        reject(s,"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5","type":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5","unknown":"x"})");
        reject(s,"bitget.uta.market.orderbook",R"({"symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":"SPOT","limit":"5"})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":true,"symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":"SPOT","symbol":true,"limit":"5"})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":true})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5","unknown":"x"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","limit":"5"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":true,"symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","symbol":true,"limit":"5"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":true})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT","limit":"5"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":"paid","cursor":"1","limit":"2","unknown":"x"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"type":"paid","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":true,"type":"paid","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":true,"cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":"paid","cursor":true,"limit":"2"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":"paid","cursor":"1","limit":true})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":"INVALID_ENUM","cursor":"1","limit":"2"})");
        reject(s,"bitget.uta.market.fee-group",R"({"category":"SPOT","group":"GROUP_A","unknown":"x"})");
        reject(s,"bitget.uta.market.fee-group",R"({"group":"GROUP_A"})");
        reject(s,"bitget.uta.market.fee-group",R"({"category":true,"group":"GROUP_A"})");
        reject(s,"bitget.uta.market.fee-group",R"({"category":"SPOT","group":true})");
        reject(s,"bitget.uta.market.fee-group",R"({"category":"INVALID_ENUM","group":"GROUP_A"})");
        reject(s,"bitget.uta.market.fee-group",R"({"category":"SPOT","group":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.proof-of-reserves",R"({"unknown":"x"})");
        reject(s,"bitget.uta.market.score-weights",R"({"category":"SPOT","unknown":"x"})");
        reject(s,"bitget.uta.market.score-weights",R"({"category":true})");
        reject(s,"bitget.uta.market.score-weights",R"({"category":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.split-records",R"({"unknown":"x"})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":"en_US","unknown":"x"})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2"})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":true,"limit":"2","language":"en_US"})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":"en_US","startTime":true})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":"en_US","endTime":true})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":"en_US","cursor":true})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":true,"language":"en_US"})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":true})");
        reject(s,"bitget.uta.public.annoucements",R"({"annType":"INVALID_ENUM","limit":"2","language":"en_US"})");
        reject(s,"bitget.uta.market.discount-rate",R"({"unknown":"x"})");
        reject(s,"bitget.uta.market.margin-loans",R"({"coin":"BTC","level":"vip0","unknown":"x"})");
        reject(s,"bitget.uta.market.margin-loans",R"({"level":"vip0"})");
        reject(s,"bitget.uta.market.margin-loans",R"({"coin":true,"level":"vip0"})");
        reject(s,"bitget.uta.market.margin-loans",R"({"coin":"BTC","level":true})");
        reject(s,"bitget.uta.market.margin-loans",R"({"coin":"BTC","level":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.margin-loans-all",R"({"coin":"BTC","level":"vip0","unknown":"x"})");
        reject(s,"bitget.uta.market.margin-loans-all",R"({"coin":true,"level":"vip0"})");
        reject(s,"bitget.uta.market.margin-loans-all",R"({"coin":"BTC","level":true})");
        reject(s,"bitget.uta.market.margin-loans-all",R"({"coin":"BTC","level":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.oi-limit",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.oi-limit",R"({"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.oi-limit",R"({"category":"USDT-FUTURES","symbol":true})");
        reject(s,"bitget.uta.market.oi-limit",R"({"category":true,"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.oi-limit",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.position-tier",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.position-tier",R"({"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.position-tier",R"({"category":true,"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.position-tier",R"({"category":"USDT-FUTURES","symbol":true})");
        reject(s,"bitget.uta.market.position-tier",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","coin":true})");
        reject(s,"bitget.uta.market.position-tier",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"category":"USDT-FUTURES"})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"category":true,"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"category":"USDT-FUTURES","symbol":true})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","marginCoin":true})");
        reject(s,"bitget.uta.market.risk-reserve",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.risk-reserve-all",R"({"category":"USDT-FUTURES","unknown":"x"})");
        reject(s,"bitget.uta.market.risk-reserve-all",R"({})");
        reject(s,"bitget.uta.market.risk-reserve-all",R"({"category":true})");
        reject(s,"bitget.uta.market.risk-reserve-all",R"({"category":"INVALID_ENUM"})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","unknown":"x"})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":"USDT-FUTURES"})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":true,"symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":"USDT-FUTURES","symbol":true})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","marginCoin":true})");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":"INVALID_ENUM","symbol":"BTCUSDT"})");
        reject(s,"bitget.uta.account.custom-collateral-coins","{}",E::unsupported);
        constexpr auto funding="bitget.uta.market.current-fund-rate";
        reject(s,funding,"{}");
        check(prepare(s,funding,R"({"symbol":"BTCUSDT"})").query=="symbol=BTCUSDT","funding symbol only");
        check(prepare(s,funding,R"({"category":"USDT-FUTURES"})").query=="category=USDT-FUTURES","funding category only");
        constexpr auto reserve="bitget.uta.market.risk-reserve";
        reject(s,reserve,R"({"category":"COIN-FUTURES","symbol":"BTCUSD"})");
        check(prepare(s,reserve,R"({"category":"COIN-FUTURES","symbol":"BTCUSD","marginCoin":"BTC"})").query=="category=COIN-FUTURES&symbol=BTCUSD&marginCoin=BTC","coin futures conditional marginCoin");
        reject(s,"bitget.uta.market.risk-reserve-hour",R"({"category":"COIN-FUTURES","symbol":"BTCUSD"})");
        reject(s,"bitget.uta.market.fee-group",R"({"category":"SPOT","group":"GROUP_C"})");
        (void)prepare(s,"bitget.uta.market.fee-group",R"({"category":"FUTURES","group":"GROUP_C"})");
        constexpr auto candle="bitget.uta.market.candles",history="bitget.uta.market.history-candles";
        for(const char* limit:{"0","1001","-1","+1","1.0","1e2","18446744073709551616"," 1","1 ","abc"}){
            auto params=bj::object{{"category","SPOT"},{"symbol","BTCUSDT"},{"interval","1m"},{"limit",limit}};
            reject(s,candle,bj::serialize(params));
        }
        check(prepare(s,candle,R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"1000"})").pagination_mode==cat::PaginationMode::time_range,"candles time range mode");
        reject(s,history,R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","limit":"101"})");
        reject(s,history,R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"0","endTime":"7776000001"})");
        (void)prepare(s,history,R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"0","endTime":"7776000000"})");
        reject(s,candle,R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","startTime":"2","endTime":"1"})");
        reject(s,candle,R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","startTime":"-1"})");
        reject(s,"bitget.uta.market.orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"1001"})");
        reject(s,"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"1001"})");
        reject(s,"bitget.uta.market.fills",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"101"})");
        reject(s,"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","limit":"101"})");
        reject(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"101"})");
        reject(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":"paid","cursor":"0"})");
        check(prepare(s,"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"100","limit":"100"})").pagination_mode==cat::PaginationMode::page,"numbered funding page");
        check(prepare(s,"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLXRPUSDT","type":"paid","cursor":"100"})").pagination_mode==cat::PaginationMode::page,"numbered dividend page");
        constexpr auto announcements="bitget.uta.public.annoucements";
        for(const auto* type:{"trading_competitions_promotions","institutional_services","fiat"}){
            bj::object query{{"annType",type},{"language","en_US"}};
            check(prepare(s,announcements,bj::serialize(query)).query==
                std::string("annType=")+type+"&language=en_US","current announcement type exact query");
        }
        reject(s,announcements,R"({"language":"en_US","limit":"11"})");
        reject(s,announcements,R"({"language":"en_US","startTime":"9","endTime":"8"})");
        auto announcement_page=prepare(s,announcements,R"({"language":"en_US","cursor":"abc+="})");
        check(announcement_page.pagination_mode==cat::PaginationMode::last_item_cursor && announcement_page.cursor && announcement_page.query=="cursor=abc%2B%3D&language=en_US","announcement last ID cursor query");
        auto ann_next=cat::read_next_cursor(announcement_page,bj::parse(R"({"data":[{"annId":"first"},{"annId":"abc+="}]})"));
        check(ann_next && *ann_next && **ann_next=="abc+=","last announcement ID exact");
        auto ann_end=cat::read_next_cursor(announcement_page,bj::parse(R"({"data":[]})"));
        check(ann_end && !*ann_end,"empty announcement page terminal");
        check(!cat::read_next_cursor(announcement_page,bj::parse(R"({"data":[{"annId":""}]})")),"empty ID malformed");
        check(!cat::read_next_cursor(announcement_page,bj::parse(R"({"data":[{}]})")),"missing last ID malformed");
        check(!cat::read_next_cursor(announcement_page,bj::parse(R"({"data":{}})")),"wrong array type malformed");
        check(!cat::read_next_cursor(announcement_page,bj::parse(R"({"data":[{"annId":"123"}]})"),2),"last ID bounds");
        auto liquidation_page=prepare(s,"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","cursor":"abc+="})");
        check(liquidation_page.pagination_mode==cat::PaginationMode::cursor && liquidation_page.query=="category=USDT-FUTURES&cursor=abc%2B%3D","liquidation opaque cursor query");
        auto liquidation_next=cat::read_next_cursor(liquidation_page,bj::parse(R"({"data":{"cursor":"next+="}})"));
        check(liquidation_next && *liquidation_next && **liquidation_next=="next+=","liquidation opaque cursor");
        check(!cat::read_next_cursor(liquidation_page,bj::parse(R"({"data":{"list":[]}})")),"missing liquidation cursor not terminal");
        auto liquidation_end=cat::read_next_cursor(liquidation_page,bj::parse(R"({"data":{"cursor":""}})"));
        check(liquidation_end && !*liquidation_end,"explicit empty liquidation cursor terminal");
        const auto public_revision=s.exchange("bitget");
        const auto wrong_book=bj::parse(R"({"code":"00000","msg":"success","requestTime":1,"data":{"a":[[1,2,3]],"b":[],"ts":"1"}})");
        check(public_revision->validate_response("bitget.uta.market.orderbook","success",wrong_book)==cat::Verdict::invalid,"ordinary orderbook pair width");
        check(public_revision->validate_response("bitget.uta.market.rpi-orderbook","success",wrong_book)==cat::Verdict::valid,"RPI triple width");
        const auto wrong_candle=bj::parse(R"({"code":"00000","msg":"success","requestTime":1,"data":[["1","2"]]})");
        check(public_revision->validate_response(candle,"success",wrong_candle)==cat::Verdict::invalid,"candle tuple width");
        check(s.resolve("bitget.uta.market.interest-rate-history").has_value(),"UID endpoint registered only as private");
        reject(s,"bitget.uta.market.interest-rate-history",R"({"coin":"USDT"})",E::unsupported);

        reject(s,"bitget.uta.market.futures-account-long-short",R"({"symbol":"BTCUSDT","period":"1d"})");
        reject(s,"bitget.uta.market.futures-position-long-short",R"({"symbol":"BTCUSDT","period":"1d"})");
        // Live-shape schema regressions (anonymized responses observed from production VDS):
        // 1. Bybit V5 returns category:"" when a filtered instruments query yields an empty list.
        check(by->validate_response(instruments,"success",bj::parse(
            R"({"retCode":0,"retMsg":"OK","result":{"category":"","list":[],"nextPageCursor":""},"retExtInfo":{},"time":1700000000000})"))==cat::Verdict::valid,
            "Bybit empty instruments category string");
        check(by->validate_response(instruments,"success",bj::parse(
            R"({"retCode":10001,"retMsg":"ERR","result":{"category":"linear","list":[]},"retExtInfo":{},"time":1700000000000})"))==cat::Verdict::invalid,
            "Bybit nonzero retCode rejected");
        check(by->validate_response(instruments,"success",bj::parse(
            R"({"retCode":0,"retMsg":"OK","result":{"category":"linear","list":[{"status":"Trading"}]},"retExtInfo":{},"time":1700000000000})"))==cat::Verdict::invalid,
            "Bybit missing symbol rejected");
        check(by->validate_response(instruments,"success",bj::parse(
            R"({"retCode":0,"retMsg":"OK","result":{"category":"bogus","list":[]},"retExtInfo":{},"time":1700000000000})"))==cat::Verdict::invalid,
            "Bybit unknown category rejected");
        // 2. Bitget UTA MARGIN instruments return areaSymbol:null and nullable optional extra fields.
        check(public_revision->validate_response("bitget.uta.market.instruments","success",bj::parse(
            R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[{"category":"MARGIN","symbol":"BTCUSDT","areaSymbol":null,"isin":null,"marketRegion":null}]})"))==cat::Verdict::valid,
            "Bitget MARGIN null areaSymbol");
        check(public_revision->validate_response("bitget.uta.market.instruments","success",bj::parse(
            R"({"code":"40001","msg":"error","requestTime":1700000000000,"data":[]})"))==cat::Verdict::invalid,
            "Bitget nonzero code rejected");
        check(public_revision->validate_response("bitget.uta.market.instruments","success",bj::parse(
            R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[{"category":"MARGIN","areaSymbol":null}]})"))==cat::Verdict::invalid,
            "Bitget missing symbol rejected");
        // 3. Bitget UTA tickers return null BBO sizes on empty sides and deliveryStatus:"" on perpetuals.
        check(public_revision->validate_response("bitget.uta.market.tickers","success",bj::parse(
            R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[{"category":"SPOT","symbol":"EXAMPLEUSDT","lastPrice":"1.0","bid1Price":null,"ask1Price":null,"bid1Size":null,"ask1Size":null}]})"))==cat::Verdict::valid,
            "Bitget SPOT null BBO fields");
        check(public_revision->validate_response("bitget.uta.market.tickers","success",bj::parse(
            R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[{"category":"USDT-FUTURES","symbol":"BTCUSDT","lastPrice":"50000.0","deliveryStatus":""}]})"))==cat::Verdict::valid,
            "Bitget perpetual empty deliveryStatus");
        check(public_revision->validate_response("bitget.uta.market.tickers","success",bj::parse(
            R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[{"category":"USDT-FUTURES","symbol":"BTCUSDT","lastPrice":"50000.0","deliveryStatus":"bogus"}]})"))==cat::Verdict::invalid,
            "Bitget unknown deliveryStatus rejected");
        check(public_revision->validate_response("bitget.uta.market.tickers","success",bj::parse(
            R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[{"category":"USDT-FUTURES","symbol":"BTCUSDT","lastPrice":50000.0,"deliveryStatus":""}]})"))==cat::Verdict::invalid,
            "Bitget numeric lastPrice rejected");
        fixtures(root,s);synthetic(root,*registry);
    }
}
int main(int argc,char** argv) {
    try {check(argc==2,"exchange root required");test(argv[1]);std::cout<<"HTTP contract checks passed\n";return EXIT_SUCCESS;}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}
}
