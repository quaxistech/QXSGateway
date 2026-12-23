#include <quaxis/gateway/http.hpp>
#include "execution/http_response.hpp"
#include "exchanges/registry.hpp"
#include "exchanges/http_policy.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace g=quaxis::gateway;
namespace ex=g::execution;
namespace cat=g::catalog;
using namespace std::chrono_literals;
namespace {
    void check(bool condition,const char* message){if(!condition){std::cerr<<message<<'\n';std::exit(1);}}
    struct Pending {
        std::string target;
        std::vector<std::pair<std::string,std::string>> headers;
        std::stop_token token;
        std::mutex mutex;
        ex::Transport::Completion callback;
        struct Cancel {std::weak_ptr<Pending> pending;void operator()() const noexcept {
            if(auto p=pending.lock())p->finish(std::unexpected(ex::WireFailure{g::Status::unavailable,g::DeliveryState::possibly_sent,{},false}));
        }};
        std::unique_ptr<std::stop_callback<Cancel>> cancellation;
        void finish(ex::WireOutcome result){
            ex::Transport::Completion done;
            {std::lock_guard lock(mutex);done=std::move(callback);}
            if(done)done(std::move(result));
        }
    };
    struct Shared {
        std::mutex mutex;std::condition_variable cv;std::deque<std::shared_ptr<Pending>> requests;
        std::size_t count=0;
        std::shared_ptr<Pending> take(){
            std::unique_lock lock(mutex);
            check(cv.wait_for(lock,5s,[&]{return !requests.empty();}),"fake request missing");
            auto p=std::move(requests.front());requests.pop_front();return p;
        }
        std::size_t calls(){std::lock_guard lock(mutex);return count;}
    };
    class Fake final:public ex::Transport {
    public:
        explicit Fake(std::shared_ptr<Shared> s):shared_(std::move(s)){}
        std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,
            std::stop_token token,Completion callback) override {
            auto pending=std::make_shared<Pending>();pending->target=p.target();pending->headers=p.headers;pending->token=token;
            pending->callback=std::move(callback);
            pending->cancellation=std::make_unique<std::stop_callback<Pending::Cancel>>(token,Pending::Cancel{pending});
            {std::lock_guard lock(shared_->mutex);shared_->requests.push_back(std::move(pending));++shared_->count;}
            shared_->cv.notify_all();return {};
        }
        void request_stop() noexcept override {}
    private:std::shared_ptr<Shared> shared_;
    };
    ex::HttpResult get(std::expected<std::future<ex::HttpResult>,g::Status>& submitted){
        check(submitted.has_value(),"admission failed");check(submitted->wait_for(6s)==std::future_status::ready,"future timeout");return submitted->get();
    }
    ex::WireResponse response(unsigned code,std::string body){return {code,{{"Content-Type","application/json"},{"Set-Cookie","sensitive"}},std::move(body),1L};}
    constexpr std::string_view binance="binance.spot.market.time",bitget="bitget.uta.market.time",
        bybit="bybit.v5.market.time",gate="gate.v4.spot.time",bingx="bingx.swap.market.time",
        demo_clock="bitget.uta.demo.market.instruments";
    const std::string binance_raw=" { \"serverTime\" : 1700000000000, \"unknown\":9007199254740993 } \n";
    const std::string bitget_raw=R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":{"serverTime":"1700000000000","serverTimeMicros":"1700000000000000"}})";
}
int main(int argc,char** argv){
    check(argc==2,"exchanges root required");
    auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
    cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(argv[1]);check(snapshot.has_value(),"catalog");
    ex::HttpOptions options;options.max_pending=8;options.max_per_principal=4;options.max_active=2;options.max_per_origin=2;
    constexpr std::string_view bybit_orderbook="bybit.v5.market.orderbook";
    for(auto id:{binance,bitget,bybit,gate,bingx,demo_clock,bybit_orderbook})options.enabled_operations.emplace(id);
    options.enabled_operations.emplace("bitget.uta.market.futures-account-long-short");
    options.enabled_operations.emplace("bitget.uta.market.futures-active-buy-sell");
    options.enabled_operations.emplace("bitget.uta.market.futures-long-short");
    options.enabled_operations.emplace("bitget.uta.market.futures-position-long-short");
    options.enabled_operations.emplace("bitget.uta.market.margin-isolated-borrow");
    options.enabled_operations.emplace("bitget.uta.market.margin-loan-growth");
    options.enabled_operations.emplace("bitget.uta.market.margin-long-short");
    options.enabled_operations.emplace("bitget.uta.market.spot-fund-flow");
    options.enabled_operations.emplace("bitget.uta.market.spot-net-flow");
    options.enabled_operations.emplace("bitget.uta.market.spot-whale-flow");
    options.enabled_operations.emplace("bitget.uta.market.current-fund-rate");
    options.enabled_operations.emplace("bitget.uta.market.history-fund-rate");
    options.enabled_operations.emplace("bitget.uta.market.index-components");
    options.enabled_operations.emplace("bitget.uta.market.liquidations");
    options.enabled_operations.emplace("bitget.uta.market.open-interest");
    options.enabled_operations.emplace("bitget.uta.market.open-interest-history");
    options.enabled_operations.emplace("bitget.uta.market.candles");
    options.enabled_operations.emplace("bitget.uta.market.coins");
    options.enabled_operations.emplace("bitget.uta.market.fills");
    options.enabled_operations.emplace("bitget.uta.market.history-candles");
    options.enabled_operations.emplace("bitget.uta.market.orderbook");
    options.enabled_operations.emplace("bitget.uta.market.rpi-orderbook");
    options.enabled_operations.emplace("bitget.uta.market.cash-dividend-records");
    options.enabled_operations.emplace("bitget.uta.market.fee-group");
    options.enabled_operations.emplace("bitget.uta.market.proof-of-reserves");
    options.enabled_operations.emplace("bitget.uta.market.score-weights");
    options.enabled_operations.emplace("bitget.uta.market.split-records");
    options.enabled_operations.emplace("bitget.uta.public.annoucements");
    options.enabled_operations.emplace("bitget.uta.market.discount-rate");
    options.enabled_operations.emplace("bitget.uta.market.margin-loans");
    options.enabled_operations.emplace("bitget.uta.market.margin-loans-all");
    options.enabled_operations.emplace("bitget.uta.market.oi-limit");
    options.enabled_operations.emplace("bitget.uta.market.position-tier");
    options.enabled_operations.emplace("bitget.uta.market.risk-reserve");
    options.enabled_operations.emplace("bitget.uta.market.risk-reserve-all");
    options.enabled_operations.emplace("bitget.uta.market.risk-reserve-hour");
    options.enabled_operations.emplace("bitget.uta.reality.company-overview");
    options.enabled_operations.emplace("bitget.uta.reality.dividends");
    options.enabled_operations.emplace("bitget.uta.reality.earnings-forecast");
    options.enabled_operations.emplace("bitget.uta.reality.executive-shareholdings");
    options.enabled_operations.emplace("bitget.uta.reality.inner-trades");
    options.enabled_operations.emplace("bitget.uta.reality.share-capital-change");
    options.enabled_operations.emplace("bitget.uta.reality.sharehold-detail");
    options.enabled_operations.emplace("bitget.uta.reality.suspension-resumption-info");
    options.enabled_operations.emplace("bitget.uta.reality.valuation-indicators");
    options.enabled_operations.emplace("bitget.uta.reality.calendar");
    options.enabled_operations.emplace("bitget.uta.reality.states");
    options.enabled_operations.emplace("bitget.uta.reality.stock-info");
    auto shared=std::make_shared<Shared>();auto limiter=std::make_shared<ex::RateLimiter>();
    auto created=ex::HttpEngine::create(*snapshot,options,limiter,std::make_unique<Fake>(shared));check(created.has_value(),"engine");
    auto& engine=**created;
    const auto deadline=[](){return ex::Clock::now()+5s;};
    check(!engine.submit("unknown", "{}", {"one",deadline()}),"unknown operation denied");
    check(!engine.submit(binance,R"({"url":"https://invalid.example"})",{"one",deadline()}),"invalid params denied");
    const auto end=deadline();auto one=engine.submit(binance,"{}",{"one",end});
    check(one.has_value(),"first admission");auto p=shared->take();check(p->target=="/api/v3/time","exact request target");
    auto two=engine.submit(binance," { } ",{"two",end});check(two.has_value(),"coalesced admission");
    p->finish(response(200,binance_raw));auto r1=get(one),r2=get(two);
    check(r1.status==g::Status::ok&&r2.status==g::Status::ok&&r1.payload==r2.payload,"shared result");
    check(r1.payload->raw==binance_raw&&r1.payload->allowed_headers.empty(),"RAW and header filter");
    check(r1.payload->server_time&&r1.payload->server_time->server_ms==1700000000000LL,"time sample");
    check(shared->calls()==1&&engine.statistics().coalesced==1,"single-flight");
    // Время сервера не кешируется даже при explicit max_age.
    std::stop_source stop;const auto cancel_end=deadline();
    auto a=engine.submit(binance,"{}",{"one",cancel_end,stop.get_token(),1s});
    check(a.has_value(),"cancel admission");p=shared->take();
    auto b=engine.submit(binance,"{}",{"two",cancel_end});check(b.has_value(),"second consumer");
    stop.request_stop();auto canceled=get(a);check(canceled.cause==std::errc::operation_canceled&&!p->token.stop_requested(),"independent consumer cancel");
    p->finish(response(200,binance_raw));check(get(b).status==g::Status::ok,"surviving consumer");
    auto retry=engine.submit(bitget,"{}",{"one",deadline()});check(retry.has_value(),"retry admission");
    shared->take()->finish(response(503,"{}"));shared->take()->finish(response(200,bitget_raw));
    auto retried=get(retry);check(retried.status==g::Status::ok&&retried.attempts==2,"safe read retry");
    check(retried.payload&&retried.payload->exchange_message=="success","separate Bitget message");
    auto unknown=engine.submit(bitget,"{}",{"one",deadline()});
    const std::string rejected=R"({"code":"99999","msg":"unknown"})";
    shared->take()->finish(response(503,rejected));
    auto denied=get(unknown);
    check(denied.attempts==1&&denied.payload&&denied.payload->raw==rejected&&
          denied.payload->exchange_message=="unknown","unknown exchange error never retried");
    {
        const auto params=g::exchanges::server_time_parameters(demo_clock);
        const std::string raw=R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":[]})";
        for(bool duplicate:{false,true}){
            auto demo=engine.submit(demo_clock,params,{"one",deadline()});check(demo.has_value(),"Demo clock admission");
            auto wire=shared->take();
            check(wire->target=="/api/v3/market/instruments?category=SPOT&symbol=BTCUSDT"&&
                std::ranges::find(wire->headers,std::pair<std::string,std::string>{"paptrading","1"})!=wire->headers.end(),
                "Demo clock route and environment header");
            auto upstream=response(200,raw);
            upstream.headers.emplace_back("X-BG-Request-Accept-Time","1700000000000");
            upstream.headers.emplace_back("x-bg-response-complete-time","1700000000002");
            if(duplicate)upstream.headers.emplace_back("x-bg-request-accept-time","1700000000000");
            wire->finish(std::move(upstream));const auto result=get(demo);
            check(result.status==g::Status::ok&&result.payload&&result.payload->raw==raw,"Demo clock response RAW");
            const auto& sample=result.payload->server_time;
            check(duplicate?!sample:(sample&&sample->server_ms==1700000000001LL),"Demo clock validates timing headers");
        }
    }
    auto invalid=engine.submit(gate,"{}",{"one",deadline()});check(invalid.has_value(),"schema test admission");
    shared->take()->finish(response(200,"{}"));check(get(invalid).status==g::Status::schema_mismatch,"schema mismatch");
    auto rate=engine.submit(binance,"{}",{"one",deadline()});check(rate.has_value(),"429 admission");
    auto limited=response(429,R"({"code":-1003,"msg":"limit"})");limited.headers.emplace_back("Retry-After","120");
    shared->take()->finish(std::move(limited));auto limit_result=get(rate);
    check(limit_result.status==g::Status::rate_limited&&limit_result.payload->retry_after==120s,"Retry-After");
    const auto count=shared->calls();auto blocked=engine.submit(binance,"{}",{"two",deadline()});
    check(get(blocked).status==g::Status::rate_limited&&shared->calls()==count,"cooldown across principals");
    const auto book_params=R"({"category":"spot","symbol":"BTCUSDT","limit":1})";
    auto depth=engine.submit(bybit_orderbook,book_params,{"two",deadline()});
    check(depth.has_value(),"Bybit orderbook admission");
    auto depth_wire=shared->take();
    check(depth_wire->target=="/v5/market/orderbook?category=spot&symbol=BTCUSDT&limit=1"&&depth_wire->headers.empty(),
          "Bybit orderbook public GET");
    const std::string depth_raw=R"({"retCode":0,"retMsg":"OK","result":{"s":"BTCUSDT","a":[["1.130000000000000000001","8.00"]],"b":[],"u":9007199254740993,"ts":1700000000000,"seq":1},"retExtInfo":{},"time":1700000000000,"future":999999999999999999999999999})";
    depth_wire->finish(response(200,depth_raw));
    const auto delivered_depth=get(depth);
    check(delivered_depth.status==g::Status::ok&&delivered_depth.payload&&delivered_depth.payload->raw==depth_raw,
          "Bybit exact orderbook RAW");
    auto separate=engine.submit(bybit,"{}",{"two",deadline()});check(separate.has_value(),"other exchange admission");
    auto separate_wire=shared->take();
    const auto bybit_calls=shared->calls();
    separate_wire->finish(response(200,R"({"retCode":10006,"retMsg":"Too many visits!"})"));
    const auto bybit_uid=get(separate);
    check(bybit_uid.status==g::Status::rate_limited&&bybit_uid.attempts==1&&shared->calls()==bybit_calls,"Bybit 10006 does not retry");
    // Public read has no UID bucket; a subsequent public Bybit read must not be blocked by 10006.
    auto after_uid=engine.submit(bybit,"{}",{"two",deadline()});
    check(after_uid.has_value(),"Bybit public after 10006 admission");
    shared->take()->finish(response(200,R"({"retCode":0,"retMsg":"OK","result":{"timeSecond":"1700000000","timeNano":"1700000000000000000"},"retExtInfo":{},"time":1700000000000})"));
    check(get(after_uid).status==g::Status::ok,"Bybit public read not blocked by UID-only 10006");
    // inspect_response must reject malformed full-ob payload without throwing.
    {
        auto full_op=(*snapshot)->resolve("bybit.v5.market.full-ob");
        check(full_op.has_value(),"resolve full-ob");
        const auto now_m=ex::Clock::now();
        const auto now_w=std::chrono::system_clock::now();
        for(const auto* bad:{
            R"({"retCode":0,"retMsg":"OK","result":{},"retExtInfo":{},"time":1700000000000})",
            R"({"retCode":0,"retMsg":"OK","result":{"s":"","u":1,"seq":1,"b":[["1","1"]],"a":[]},"retExtInfo":{},"time":1700000000000})",
            R"({"retCode":0,"retMsg":"OK","result":{"s":"BTCUSDT","u":1,"b":[["1","1"]],"a":[]},"retExtInfo":{},"time":1700000000000})"}){
            auto insp=ex::inspect_response(*full_op,ex::WireResponse{200,{},bad,{}},65536,now_m,now_m,now_w,now_w);
            check(insp.result.status==g::Status::schema_mismatch,"malformed full-ob yields schema_mismatch without throw");
        }
        // Oversized/response_limit on Bybit quarantines without retry.
        ex::WireFailure lim_fail{g::Status::overloaded,g::DeliveryState::possibly_sent,{},true,true};
        auto lim_insp=ex::inspect_response(*full_op,std::unexpected(lim_fail),65536,now_m,now_m,now_w,now_w);
        check(!lim_insp.retry&&lim_insp.banned&&lim_insp.cooldown==10min,"Bybit response_limit triggers 10m ban without retry");
        // Oversized HTTP 429 preserves http_status=429 even when payload is dropped.
        auto ov429=ex::inspect_response(*full_op,ex::WireResponse{429,{},std::string(128,'x'),{}},32,now_m,now_m,now_w,now_w);
        check(ov429.result.status==g::Status::overloaded&&ov429.result.http_status==429&&!ov429.result.payload,
              "oversized 429 retains http_status without payload");
    }
    // Demo Bybit hard ban propagates to Transport::quarantine_exchange.
    {
        struct QFake final:ex::Transport {
            std::atomic<int> quarantined{0};
            std::expected<void,ex::WireFailure> send(const cat::PreparedHttp&,ex::Clock::time_point,std::stop_token,Completion done)override{
                done(ex::WireResponse{200,{},"{}",{}});return {};
            }
            void quarantine_exchange(std::string_view exchange,ex::Clock::time_point)noexcept override{
                if(exchange=="bybit")++quarantined;
            }
            void request_stop()noexcept override{}
        };
        auto q_lim=std::make_shared<ex::RateLimiter>();
        auto q_fake=std::make_unique<QFake>();auto* q_ptr=q_fake.get();
        ex::HttpOptions q_opts;q_opts.enabled_operations.emplace(bybit);
        auto q_eng=ex::HttpEngine::create(*snapshot,q_opts,q_lim,std::move(q_fake));
        check(q_eng.has_value(),"demo ban engine");
        check(q_lim->ban_live(ex::QuotaContext{"bybit","demo",q_opts.egress,{},{},{},{}},ex::Clock::now()+5s).has_value(),"demo ban set");
        const auto end_q=ex::Clock::now()+2s;
        while(q_ptr->quarantined.load()==0&&ex::Clock::now()<end_q)std::this_thread::sleep_for(10ms);
        check(q_ptr->quarantined.load()>=1,"demo Bybit ban propagated to quarantine_exchange");
        (*q_eng)->shutdown();
    }
    // HTTP 403 on Bybit triggers hard IP ban in RateLimiter.
    {
        auto ban_limiter=std::make_shared<ex::RateLimiter>();
        auto ban_shared=std::make_shared<Shared>();
        ex::HttpOptions ban_opts;ban_opts.enabled_operations.emplace(bybit);ban_opts.retries=2;
        auto ban_engine=ex::HttpEngine::create(*snapshot,ban_opts,ban_limiter,std::make_unique<Fake>(ban_shared));
        check(ban_engine.has_value(),"ban test engine");
        auto req403=(*ban_engine)->submit(bybit,"{}",{"one",deadline()});check(req403.has_value(),"403 admission");
        auto wire403=ban_shared->take();
        const auto c403=ban_shared->calls();
        wire403->finish(response(403,R"({"retCode":10006,"retMsg":"forbidden"})"));
        const auto res403=get(req403);
        check(res403.status==g::Status::upstream_error&&res403.attempts==1&&ban_shared->calls()==c403,"403 does not retry");
        const auto banned=ban_limiter->banned_until_live(ex::QuotaContext{"bybit","live",ban_opts.egress,{},{},{},{}});
        check(banned&&*banned,"Bybit 403 records hard ban");
        (*ban_engine)->shutdown();
    }
    auto tls=engine.submit(gate,"{}",{"one",deadline()});check(tls.has_value(),"TLS admission");
    shared->take()->finish(std::unexpected(ex::WireFailure{g::Status::tls_error,g::DeliveryState::not_sent,{},false}));
    check(get(tls).status==g::Status::tls_error,"no TLS retry");
    auto deadline_test=engine.submit(gate,"{}",{"one",ex::Clock::now()+100ms});check(deadline_test.has_value(),"deadline admission");
    p=shared->take(); // keep cancellation callback alive until consumer expires
    auto expired=get(deadline_test);check(expired.status==g::Status::timeout,"deadline completion");
    // Реальные runtime descriptors проходят общий dispatcher с fake upstream.
    struct StatsCase {const char* id;const char* file;const char* params;const char* target;};
    const StatsCase stats_cases[]{
        {"bitget.uta.market.futures-account-long-short","futures-account-long-short.success.json",R"({"symbol":"BTCUSDT","period":"5m"})","/api/v3/market/futures-account-long-short?symbol=BTCUSDT&period=5m"},
        {"bitget.uta.market.futures-active-buy-sell","futures-active-buy-sell.success.json",R"({"symbol":"BTCUSDT","period":"1d"})","/api/v3/market/futures-active-buy-sell?symbol=BTCUSDT&period=1d"},
        {"bitget.uta.market.futures-long-short","futures-long-short.success.json",R"({"symbol":"BTCUSDT","period":"1Dutc"})","/api/v3/market/futures-long-short?symbol=BTCUSDT&period=1Dutc"},
        {"bitget.uta.market.futures-position-long-short","futures-position-long-short.success.json",R"({"symbol":"BTCUSDT","period":"5m"})","/api/v3/market/futures-position-long-short?symbol=BTCUSDT&period=5m"},
        {"bitget.uta.market.margin-isolated-borrow","margin-isolated-borrow.success.json",R"({"symbol":"BTCUSDT","period":"30d"})","/api/v3/market/margin-isolated-borrow?symbol=BTCUSDT&period=30d"},
        {"bitget.uta.market.margin-loan-growth","margin-loan-growth.success.json",R"({"symbol":"BTCUSDT","period":"30d","coin":"BTC"})","/api/v3/market/margin-loan-growth?symbol=BTCUSDT&period=30d&coin=BTC"},
        {"bitget.uta.market.margin-long-short","margin-long-short.success.json",R"({"symbol":"BTCUSDT","period":"30d","coin":"BTC"})","/api/v3/market/margin-long-short?symbol=BTCUSDT&period=30d&coin=BTC"},
        {"bitget.uta.market.spot-fund-flow","spot-fund-flow.success.json",R"({"symbol":"BTCUSDT","period":"1d"})","/api/v3/market/spot-fund-flow?symbol=BTCUSDT&period=1d"},
        {"bitget.uta.market.spot-net-flow","spot-net-flow.success.json",R"({"symbol":"BTCUSDT"})","/api/v3/market/spot-net-flow?symbol=BTCUSDT"},
        {"bitget.uta.market.spot-whale-flow","spot-whale-flow.success.json",R"({"symbol":"BTCUSDT"})","/api/v3/market/spot-whale-flow?symbol=BTCUSDT"},
    };
    for(const auto& c:stats_cases){
        const auto file=std::filesystem::path(argv[1])/"bitget"/"examples"/c.file;
        std::ifstream input(file,std::ios::binary);check(input.is_open(),"statistics fixture open");
        const std::string raw((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        check(!input.bad()&&!raw.empty(),"statistics fixture read");
        auto call=engine.submit(c.id,c.params,{"one",deadline()});check(call.has_value(),"statistics admission");
        auto wire=shared->take();check(wire->target==c.target,"statistics target");
        wire->finish(response(200,raw));auto received=get(call);
        check(received.status==g::Status::ok&&received.payload&&received.payload->raw==raw,"statistics RAW roundtrip");
    }
    constexpr auto stats_id="bitget.uta.market.futures-long-short";
    check(!engine.submit(stats_id,R"({"symbol":"BTCUSDT","period":"1d"})",{"one",deadline()}),"invalid statistics period denied");
    auto wrong_stats=engine.submit(stats_id,R"({"symbol":"ETHUSDT"})",{"one",deadline()});
    check(wrong_stats.has_value(),"statistics malformed admission");
    shared->take()->finish(response(200,R"({"code":"00000","msg":"success","requestTime":1,"data":{}})"));
    check(get(wrong_stats).status==g::Status::schema_mismatch,"statistics malformed data rejected");

    // Полные официальные success fixtures новых public GET. Сохраняем
    // исходные байты, включая numeric tokens стаканов, без пересериализации.
    struct PublicCase {const char* id;const char* file;const char* params;const char* target;};
    const PublicCase public_cases[]{
        {"bitget.uta.market.current-fund-rate","current-fund-rate.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/current-fund-rate?category=USDT-FUTURES&symbol=BTCUSDT"},
        {"bitget.uta.market.history-fund-rate","history-fund-rate.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"1","limit":"2"})","/api/v3/market/history-fund-rate?category=USDT-FUTURES&symbol=BTCUSDT&cursor=1&limit=2"},
        {"bitget.uta.market.index-components","index-components.success.json",R"({"symbol":"BTCUSDT"})","/api/v3/market/index-components?symbol=BTCUSDT"},
        {"bitget.uta.market.liquidations","liquidations.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","limit":"2"})","/api/v3/market/liquidations?category=USDT-FUTURES&symbol=BTCUSDT&limit=2"},
        {"bitget.uta.market.open-interest","open-interest.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/open-interest?category=USDT-FUTURES&symbol=BTCUSDT"},
        {"bitget.uta.market.open-interest-history","open-interest-history.success.json",R"({"symbol":"BTCUSDT","period":"5m"})","/api/v3/market/open-interest-history?symbol=BTCUSDT&period=5m"},
        {"bitget.uta.market.candles","candles.success.json",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5"})","/api/v3/market/candles?category=SPOT&symbol=BTCUSDT&interval=1m&limit=5"},
        {"bitget.uta.market.coins","coins.success.json",R"({"coin":"BTC"})","/api/v3/market/coins?coin=BTC"},
        {"bitget.uta.market.fills","fills.success.json",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})","/api/v3/market/fills?category=SPOT&symbol=BTCUSDT&limit=5"},
        {"bitget.uta.market.history-candles","history-candles.success.json",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})","/api/v3/market/history-candles?category=SPOT&symbol=BTCUSDT&interval=1D&startTime=1687708800000&endTime=1688313600000&limit=5"},
        {"bitget.uta.market.orderbook","orderbook.success.json",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})","/api/v3/market/orderbook?category=SPOT&symbol=BTCUSDT&limit=5"},
        {"bitget.uta.market.rpi-orderbook","rpi-orderbook.success.json",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})","/api/v3/market/rpi-orderbook?category=SPOT&symbol=BTCUSDT&limit=5"},
        {"bitget.uta.market.cash-dividend-records","cash-dividend-records.success.json",R"({"symbol":"AAPLUSDT","type":"paid","cursor":"1","limit":"2"})","/api/v3/market/cash-dividend-records?symbol=AAPLUSDT&type=paid&cursor=1&limit=2"},
        {"bitget.uta.market.fee-group","fee-group.success.json",R"({"category":"SPOT","group":"GROUP_A"})","/api/v3/market/fee-group?category=SPOT&group=GROUP_A"},
        {"bitget.uta.market.proof-of-reserves","proof-of-reserves.success.json",R"({})","/api/v3/market/proof-of-reserves"},
        {"bitget.uta.market.score-weights","score-weights.success.json",R"({"category":"SPOT"})","/api/v3/market/score-weights?category=SPOT"},
        {"bitget.uta.market.split-records","split-records.success.json",R"({})","/api/v3/market/split-records"},
        {"bitget.uta.public.annoucements","annoucements.success.json",R"({"annType":"api_trading","limit":"2","language":"en_US"})","/api/v3/public/annoucements?annType=api_trading&limit=2&language=en_US"},
        {"bitget.uta.market.discount-rate","discount-rate.success.json",R"({})","/api/v3/market/discount-rate"},
        {"bitget.uta.market.margin-loans","margin-loans.success.json",R"({"coin":"BTC","level":"vip0"})","/api/v3/market/margin-loans?coin=BTC&level=vip0"},
        {"bitget.uta.market.margin-loans-all","margin-loans-all.success.json",R"({"coin":"BTC","level":"vip0"})","/api/v3/market/margin-loans-all?coin=BTC&level=vip0"},
        {"bitget.uta.market.oi-limit","oi-limit.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/oi-limit?symbol=BTCUSDT&category=USDT-FUTURES"},
        {"bitget.uta.market.position-tier","position-tier.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/position-tier?category=USDT-FUTURES&symbol=BTCUSDT"},
        {"bitget.uta.market.risk-reserve","risk-reserve.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/risk-reserve?category=USDT-FUTURES&symbol=BTCUSDT"},
        {"bitget.uta.market.risk-reserve-all","risk-reserve-all.success.json",R"({"category":"USDT-FUTURES"})","/api/v3/market/risk-reserve-all?category=USDT-FUTURES"},
        {"bitget.uta.market.risk-reserve-hour","risk-reserve-hour.success.json",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})","/api/v3/market/risk-reserve-hour?category=USDT-FUTURES&symbol=BTCUSDT"},
    };
    for(const auto& c:public_cases){
        const auto file=std::filesystem::path(argv[1])/"bitget"/"examples"/c.file;
        std::ifstream input(file,std::ios::binary);check(input.is_open(),"public market fixture open");
        const std::string raw((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        check(!input.bad()&&!raw.empty(),"public market fixture read");
        auto call=engine.submit(c.id,c.params,{"one",deadline()});check(call.has_value(),"public market admission");
        auto wire=shared->take();check(wire->target==c.target,"public market target");
        wire->finish(response(200,raw));auto received=get(call);
        check(received.status==g::Status::ok&&received.payload&&received.payload->raw==raw,"public market RAW roundtrip");
    }
    // Отказ upstream не превращается в успех или автоматический retry.
    auto stats_error=engine.submit("bitget.uta.market.futures-account-long-short",R"({"symbol":"BTCUSDT","period":"5m"})",{"one",deadline()});
    check(stats_error.has_value(),"statistics error admission");
    auto stats_error_wire=shared->take();
    const auto calls_before_error=shared->calls();
    const std::string stats_error_raw=R"({"code":"40034","msg":"Parameter period does not exist","requestTime":1,"data":null})";
    stats_error_wire->finish(response(400,stats_error_raw));
    auto rejected_stats=get(stats_error);
    check(rejected_stats.status==g::Status::upstream_error && rejected_stats.attempts==1 && rejected_stats.payload && rejected_stats.payload->raw==stats_error_raw && rejected_stats.payload->exchange_code=="40034","40034 classified without retry and RAW preserved");
    check(shared->calls()==calls_before_error,"no automatic retry for 40034");

    {
        struct RealityCase {const char* id;const char* file;const char* params;const char* target;};
        const RealityCase cases[]{
            {"bitget.uta.reality.company-overview","reality-company-overview.success.json",R"({"code":"MU"})","/api/v3/reality/market/company-overview?code=MU"},
            {"bitget.uta.reality.dividends","reality-dividends.success.json",R"({"code":"MU","limit":"2"})","/api/v3/reality/market/dividends?code=MU&limit=2"},
            {"bitget.uta.reality.earnings-forecast","reality-earnings-forecast.success.json",R"({"code":"MU"})","/api/v3/reality/market/earnings-forecast?code=MU"},
            {"bitget.uta.reality.executive-shareholdings","reality-executive-shareholdings.success.json",R"({"code":"MU","limit":"2"})","/api/v3/reality/market/executive-shareholdings?code=MU&limit=2"},
            {"bitget.uta.reality.inner-trades","reality-inner-trades.success.json",R"({"code":"MU","limit":"2"})","/api/v3/reality/market/inner-trades?code=MU&limit=2"},
            {"bitget.uta.reality.share-capital-change","reality-share-capital-change.success.json",R"({"code":"MU"})","/api/v3/reality/market/share-capital-change?code=MU"},
            {"bitget.uta.reality.sharehold-detail","reality-sharehold-detail.success.json",R"({"code":"MU","limit":"2"})","/api/v3/reality/market/sharehold-detail?code=MU&limit=2"},
            {"bitget.uta.reality.suspension-resumption-info","reality-suspension-resumption-info.success.json",R"({"code":"MU"})","/api/v3/reality/market/suspension-resumption-info?code=MU"},
            {"bitget.uta.reality.valuation-indicators","reality-valuation-indicators.success.json",R"({"code":"MU"})","/api/v3/reality/market/valuation-indicators?code=MU"},
            {"bitget.uta.reality.calendar","reality-calendar.success.json",R"({})","/api/v3/reality/market/calendar"},
            {"bitget.uta.reality.states","reality-states.success.json",R"({})","/api/v3/reality/market/states"},
            {"bitget.uta.reality.stock-info","reality-stock-info.success.json",R"({"symbol":"RAAPLUSDT"})","/api/v3/reality/market/stock-info?symbol=RAAPLUSDT"},
        };
        for(const auto& c:cases){
            std::ifstream input(std::filesystem::path(argv[1])/"bitget"/"examples"/c.file,std::ios::binary);
            check(input.is_open(),"Reality fixture open");
            const std::string raw((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
            auto call=engine.submit(c.id,c.params,{"one",deadline()});check(call.has_value(),"Reality admission");
            auto wire=shared->take();check(wire->target==c.target,"Reality wire target");
            wire->finish(response(200,raw));auto result=get(call);
            check(result.status==g::Status::ok&&result.payload&&result.payload->raw==raw,"Reality RAW roundtrip");
        }
    }
    // Cancel/stop callbacks terminate transport, not just consumers.
    engine.shutdown();auto stats=engine.statistics();check(stats.pending==0&&stats.active==0&&stats.completed==stats.accepted,"shutdown drain");
    check(ex::retry_after("15",std::chrono::system_clock::now())==15s,"delta retry-after");
    check(!ex::retry_after("1.5",std::chrono::system_clock::now()),"invalid retry-after");
    check(ex::retry_after("Sun, 06 Nov 1994 08:49:37 GMT",std::chrono::system_clock::now())==0ms,"past HTTP date");
    std::cout<<"HTTP dispatcher tests passed\n";
}
