#include "exchanges/bitget/sbe.hpp"
#include "exchanges/registry.hpp"
#include <quaxis/gateway/websocket.hpp>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
namespace g=quaxis::gateway;
namespace cat=g::catalog;
namespace ex=g::execution;
namespace bg=g::bitget;
namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
    void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
    template<class P> void until(P p,const char* why){const auto end=ex::Clock::now()+8s;
        do{if(p())return;std::this_thread::sleep_for(5ms);}while(ex::Clock::now()<end);throw std::runtime_error(why);}
    // Независимые синтетические fixtures по XML v5. Не сериализуем
    // результат декодера обратно тем же кодом, который проверяем.
    void put(std::string& b,std::size_t pos,std::uint64_t v,unsigned n){
        for(unsigned i=0;i<n;++i)b.at(pos+i)=static_cast<char>((v>>(8*i))&255U);}
    std::string header(std::uint16_t size,std::uint16_t id){std::string b(8U+size,'\0');put(b,0,size,2);put(b,2,id,2);put(b,4,1,2);put(b,6,5,2);return b;}
    void symbol(std::string& b,std::string_view name="BTCUSDT"){b.push_back(static_cast<char>(name.size()));b+=name;}
    std::string depth(std::uint64_t seq,std::uint64_t prev=0,unsigned category=0,std::string_view name="BTCUSDT",
        unsigned asks=1,unsigned bids=1){
        auto b=header(40,1001);put(b,8,1234567,8);put(b,16,seq,8);put(b,24,254,1);put(b,25,252,1);put(b,26,1234568,8);
        put(b,34,category,1);put(b,35,prev,8);put(b,43,prev?1U:0U,1);
        for(unsigned g=0;g<2;++g){const std::size_t at=b.size();const unsigned count=g?bids:asks;b.resize(at+4+16ULL*count);put(b,at,16,2);put(b,at+2,count,2);
            for(unsigned i=0;i<count;++i){put(b,at+4+16ULL*i,9007199254740993ULL-i,8);put(b,at+12+16ULL*i,prev?0U:123U+i,8);}}
        symbol(b,name);return b;
    }
    std::string bbo(std::uint64_t seq){auto b=header(64,1002);put(b,8,123,8);put(b,16,100,8);put(b,24,1,8);put(b,32,101,8);put(b,40,2,8);put(b,48,254,1);put(b,49,253,1);put(b,50,seq,8);put(b,58,124,8);symbol(b);return b;}
    std::string trades(){auto b=header(16,1003);put(b,8,254,1);put(b,9,253,1);put(b,10,124,8);b.resize(68);put(b,24,40,2);put(b,26,1,2);put(b,28,123,8);put(b,36,9007199254740993ULL,8);put(b,44,100,8);put(b,52,2,8);put(b,60,1,1);put(b,61,1,1);symbol(b);return b;}
    auto decode(const cat::ProtocolProfile& p,const std::string& b){return bg::decode_sbe(p,std::as_bytes(std::span(b.data(),b.size())));}
    class Fake final:public ex::WsTransport {
        std::mutex m;std::condition_variable cv;bool dirty=false;std::uint64_t sid=0;std::vector<ex::WsTransportEvent> events;
        void push(ex::WsTransportEvent e){events.push_back(std::move(e));dirty=true;cv.notify_one();}
    public:
        bool connect(std::uint64_t id,const cat::ProtocolProfile& profile) override {std::lock_guard l(m);check(profile.id=="uta-sbe","SBE profile");sid=id;push({ex::WsEventKind::opened,id,1});return true;}
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point) override {std::lock_guard l(m);if(id!=sid)return false;push({ex::WsEventKind::sent,id,token});
            if(bytes=="ping"){push({ex::WsEventKind::message,id,1,"pong"});return true;}
            const auto v=bj::parse(bytes);const auto& o=v.as_object();push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"event",o.at("op")},{"arg",o.at("args").as_array().at(0)}})});return true;}
        void abort(std::uint64_t id) noexcept override {std::lock_guard l(m);if(id==sid){sid=0;push({ex::WsEventKind::stopped,id,1});}}
        ex::WsTransportBatch drain() override {std::lock_guard l(m);ex::WsTransportBatch b;b.events.swap(events);dirty=false;return b;}
        void notify() noexcept override {std::lock_guard l(m);dirty=true;cv.notify_one();}
        void wait_for(std::chrono::milliseconds t) override {std::unique_lock l(m);cv.wait_for(l,t,[&]{return dirty;});}
        void shutdown() noexcept override {std::lock_guard l(m);sid=0;}
        void frame(std::string bytes){std::lock_guard l(m);check(sid!=0,"socket exists");push({ex::WsEventKind::message,sid,1,std::move(bytes),false,true});}
    };
    void run(const std::filesystem::path& root){auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        const std::string op="bitget.uta.sbe.books50",bo="bitget.uta.sbe.books1",tr="bitget.uta.sbe.public-trade",params=R"({"symbol":"BTCUSDT","instrument_type":"spot"})";
        auto resolved=(*snapshot)->resolve_stream(op);check(resolved.has_value(),"Depth50 descriptor");const auto& pc=resolved->revision->protocols();const auto* p=pc.profile("uta-sbe");check(p!=nullptr,"profile");
        auto d=decode(*p,depth(10));check(d&&d->routing.kind==cat::BinaryData::snapshot&&d->routing.sequence==10&&d->price_exponent==-2&&d->size_exponent==-4,"depth root");
        check(std::get<bg::SbeDepth50>(d->data).asks.at(0).price==9007199254740993LL,"exact mantissa");
        d=decode(*p,depth(11,10,1));check(d&&d->routing.kind==cat::BinaryData::delta&&d->routing.previous==10&&d->routing.instrument_type=="usdt-futures"&&std::get<bg::SbeDepth50>(d->data).asks.at(0).size==0,"depth delta deletion");
        const auto wide_delta=depth(11,10,0,"BTCUSDT",51,70);
        const auto wide=decode(*p,wide_delta);
        check(wide&&wide->routing.kind==cat::BinaryData::delta&&wide->routing.previous==10,"wide delta routing");
        const auto& levels=std::get<bg::SbeDepth50>(wide->data);
        check(levels.asks.size()==51&&levels.bids.size()==70&&levels.asks.at(50).price==9007199254740993LL-50&&
            levels.bids.at(69).size==0,"Depth50 delta preserves all changed levels");
        const auto coin_wire=depth(12,0,2,"BTCUSD_CM");
        const auto coin_frame=decode(*p,coin_wire);
        check(coin_frame&&coin_frame->routing.symbol=="BTCUSD_CM"&&coin_frame->routing.instrument_type=="coin-futures","coin-margined symbol in binary frame");
        check(!decode(*p,depth(12,0,0,"BTCUSD_CM")),"coin-margined suffix is not a spot symbol");
        check(cat::bitget_ws_symbol("BTCCMH27","coin-futures"),"dated coin-futures symbol without suffix");
        check(!cat::bitget_ws_symbol("BTCUSD_CM","usdt-futures"),"coin-margined suffix rejected for usdt-futures");
        auto b=decode(*p,bbo(10));check(b&&std::get<bg::SbeBbo>(b->data).ask.price==101,"BBO");auto t=decode(*p,trades());check(t&&std::get<bg::SbeTrades>(t->data).trades.at(0).execution_id==9007199254740993ULL&&std::get<bg::SbeTrades>(t->data).trades.at(0).rpi,"trade");
        for(auto raw:{depth(10),bbo(10),trades()}){for(std::size_t n=0;n<raw.size();++n)check(!decode(*p,raw.substr(0,n)),"all truncated prefixes rejected");auto bad=raw;bad[6]=4;check(!decode(*p,bad),"old version");bad=raw;bad.back()='!';check(!decode(*p,bad),"symbol validation");}
        check(!decode(*p,depth(10,0,4)),"unknown category");auto bad=trades();bad[61]=2;check(!decode(*p,bad),"bad boolean");bad=depth(10);bad[50]=51;check(!decode(*p,bad),"group bounds");
        auto prep=cat::prepare_stream(pc,op,bj::parse(params),cat::StreamCommand::subscribe,{1,123});check(prep&&bj::parse(prep->message)==bj::parse(R"({"op":"subscribe","args":[{"instType":"spot","topic":"books50","symbol":"BTCUSDT"}]})"),"control subscription");
        check(!cat::prepare_stream(pc,op,bj::parse(R"({"symbol":"BTCUSDT","instrument_type":"invalid"})"),cat::StreamCommand::subscribe,{1,123}),"bad category");
        const auto coin_params=R"({"symbol":"BTCUSD_CM","instrument_type":"coin-futures"})";
        const auto coin_sub=cat::prepare_stream(pc,op,bj::parse(coin_params),cat::StreamCommand::subscribe,{2,123});
        check(coin_sub&&bj::parse(coin_sub->message)==bj::parse(R"({"op":"subscribe","args":[{"instType":"coin-futures","topic":"books50","symbol":"BTCUSD_CM"}]})"),"exact coin-margined subscribe");
        check(!cat::prepare_stream(pc,op,bj::parse(R"({"symbol":"BTCUSD_CM","instrument_type":"spot"})"),cat::StreamCommand::subscribe,{2,123}),"coin-margined suffix rejected for spot");
        ex::WsOptions o;o.enabled_operations={op,bo,tr};o.unsubscribe_grace=0ms;o.idle_timeout=100ms;o.reconnect_min=30ms;o.reconnect_max=100ms;
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();auto made=ex::WsEngine::create(*snapshot,o,std::make_shared<ex::RateLimiter>(),std::move(fake));check(made.has_value(),"engine");auto& e=**made;
        auto a=e.subscribe("a",op,params),c=e.subscribe("c",op,params),f=e.subscribe("f",op,R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})"),bb=e.subscribe("b",bo,params),tt=e.subscribe("t",tr,params);check(a&&c&&f&&bb&&tt,"admission");
        const auto syncing=[&](std::string_view who,std::uint64_t id){return e.state(who,id)->state==g::StreamState::syncing;};
        until([&]{return syncing("a",*a)&&syncing("f",*f)&&syncing("b",*bb)&&syncing("t",*tt);},"ACKs");check(e.statistics().connects==1&&e.statistics().subscribes==4,"shared socket and category isolation");
        const auto raw=depth(10);wire->frame(raw);wire->frame(bbo(10));wire->frame(trades());
        until([&]{return e.state("a",*a)->queued&&e.state("c",*c)->queued&&e.state("b",*bb)->queued&&e.state("t",*tt)->queued;},"binary fanout");
        auto pa=e.next("a",*a),pb=e.next("c",*c);check(pa&&pb&&pa->binary&&pa->raw==pb->raw&&*pa->raw==raw&&!e.next("f",*f),"exact shared RAW category route");check(e.next("b",*bb)->binary&&e.next("t",*tt)->binary,"other templates");
        wire->frame(wide_delta);
        until([&]{return e.state("a",*a)->queued!=0&&e.state("c",*c)->queued!=0;},"wide continuous delta");
        auto delta=e.next("a",*a),shared_delta=e.next("c",*c);
        check(delta&&shared_delta&&delta->sequence==2&&delta->binary&&delta->raw==shared_delta->raw&&
            *delta->raw==wide_delta,"wide delta preserves sequence and exact shared RAW");
        const auto epoch=e.state("a",*a)->epoch;wire->frame(depth(15,13));until([&]{return e.state("a",*a)->epoch>epoch&&syncing("a",*a);},"gap requires fresh subscribe");check(!e.next("a",*a)&&e.statistics().connects==1,"gap not forwarded, reuse socket");
        wire->frame(depth(16));until([&]{return e.state("a",*a)->queued!=0;},"recovered snapshot");check(e.next("a",*a)->sequence==1,"fresh epoch");(void)e.next("c",*c);
        const auto ep=e.state("a",*a)->epoch;auto late=e.subscribe("late",op,params);check(late.has_value(),"late join");until([&]{return e.state("a",*a)->epoch>ep&&syncing("late",*late);},"late join snapshot");wire->frame(depth(17));until([&]{return e.state("late",*late)->queued!=0;},"late snapshot delivered");check(e.next("late",*late)->sequence==1,"late baseline");
        check(e.unsubscribe("a",*a)&&e.unsubscribe("c",*c)&&e.unsubscribe("f",*f)&&e.unsubscribe("b",*bb)&&e.unsubscribe("t",*tt)&&e.unsubscribe("late",*late),"release");until([&]{return e.statistics().sessions==0;},"natural drain");e.shutdown();
    }
}
int main(int argc,char** argv){try{check(argc==2,"exchange root");run(argv[1]);std::cout<<"Bitget SBE v5 tests passed\n";return EXIT_SUCCESS;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
