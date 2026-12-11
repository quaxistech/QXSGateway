#include <quaxis/gateway/http.hpp>
#include "exchanges/registry.hpp"
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iostream>

namespace g=quaxis::gateway;
namespace ex=g::execution;
namespace cat=g::catalog;
using namespace std::chrono_literals;
namespace {
    void check(bool condition,const char* message){if(!condition){std::cerr<<message<<'\n';std::exit(1);}}
    struct Pending {
        std::string target;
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
            auto pending=std::make_shared<Pending>();pending->target=p.target();pending->token=token;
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
        bybit="bybit.v5.market.time",gate="gate.v4.spot.time",bingx="bingx.swap.market.time";
    const std::string binance_raw=" { \"serverTime\" : 1700000000000, \"unknown\":9007199254740993 } \n";
    const std::string bitget_raw=R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":{"serverTime":"1700000000000","serverTimeMicros":"1700000000000000"}})";
}
int main(int argc,char** argv){
    check(argc==2,"exchanges root required");
    auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
    cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(argv[1]);check(snapshot.has_value(),"catalog");
    ex::HttpOptions options;options.max_pending=8;options.max_per_principal=4;options.max_active=2;options.max_per_origin=2;
    for(auto id:{binance,bitget,bybit,gate,bingx})options.enabled_operations.emplace(id);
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
    auto invalid=engine.submit(gate,"{}",{"one",deadline()});check(invalid.has_value(),"schema test admission");
    shared->take()->finish(response(200,"{}"));check(get(invalid).status==g::Status::schema_mismatch,"schema mismatch");
    auto rate=engine.submit(binance,"{}",{"one",deadline()});check(rate.has_value(),"429 admission");
    auto limited=response(429,R"({"code":-1003,"msg":"limit"})");limited.headers.emplace_back("Retry-After","120");
    shared->take()->finish(std::move(limited));auto limit_result=get(rate);
    check(limit_result.status==g::Status::rate_limited&&limit_result.payload->retry_after==120s,"Retry-After");
    const auto count=shared->calls();auto blocked=engine.submit(binance,"{}",{"two",deadline()});
    check(get(blocked).status==g::Status::rate_limited&&shared->calls()==count,"cooldown across principals");
    auto separate=engine.submit(bybit,"{}",{"two",deadline()});check(separate.has_value(),"other exchange admission");
    shared->take()->finish(response(200,R"({"retCode":10006,"retMsg":"Too many visits!"})"));
    check(get(separate).status==g::Status::rate_limited,"Bybit business limit");
    auto tls=engine.submit(gate,"{}",{"one",deadline()});check(tls.has_value(),"TLS admission");
    shared->take()->finish(std::unexpected(ex::WireFailure{g::Status::tls_error,g::DeliveryState::not_sent,{},false}));
    check(get(tls).status==g::Status::tls_error,"no TLS retry");
    auto deadline_test=engine.submit(gate,"{}",{"one",ex::Clock::now()+100ms});check(deadline_test.has_value(),"deadline admission");
    p=shared->take(); // keep cancellation callback alive until consumer expires
    auto expired=get(deadline_test);check(expired.status==g::Status::timeout,"deadline completion");
    // Cancel/stop callbacks terminate transport, not just consumers.
    engine.shutdown();auto stats=engine.statistics();check(stats.pending==0&&stats.active==0&&stats.completed==stats.accepted,"shutdown drain");
    check(ex::retry_after("15",std::chrono::system_clock::now())==15s,"delta retry-after");
    check(!ex::retry_after("1.5",std::chrono::system_clock::now()),"invalid retry-after");
    check(ex::retry_after("Sun, 06 Nov 1994 08:49:37 GMT",std::chrono::system_clock::now())==0ms,"past HTTP date");
    std::cout<<"HTTP dispatcher tests passed\n";
}
