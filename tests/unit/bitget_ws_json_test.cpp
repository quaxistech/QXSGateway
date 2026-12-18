#include "catalog/protocol_contract.hpp"
#include <fstream>
#include <iterator>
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
namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
    void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
    template<class P> void until(P p,const char* why){const auto end=ex::Clock::now()+8s;
        do{if(p())return;std::this_thread::sleep_for(5ms);}while(ex::Clock::now()<end);throw std::runtime_error(why);}
    class Fake final:public ex::WsTransport {
        std::mutex m;std::condition_variable cv;bool dirty=false;std::uint64_t sid=0;std::vector<ex::WsTransportEvent> events;
        bool signed_endpoint=false,logged_in=false;
        void push(ex::WsTransportEvent e){events.push_back(std::move(e));dirty=true;cv.notify_one();}
    public:
        bool connect(std::uint64_t id,const cat::ProtocolProfile& profile) override {std::lock_guard l(m);check(profile.id=="uta-ws-public","JSON profile");sid=id;push({ex::WsEventKind::opened,id,1});return true;}
        bool connect_authenticated(std::uint64_t id,const cat::ProtocolProfile& profile,const ex::WsUpgradeGrant* grant) override {
            std::lock_guard l(m);check(!grant&&profile.id=="uta-ws-reality"&&profile.endpoint=="wss://ws.bitget.com/v3/ws/public","signed Reality profile");
            sid=id;signed_endpoint=true;logged_in=false;push({ex::WsEventKind::opened,id,1});return true;
        }
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point) override {std::lock_guard l(m);if(id!=sid)return false;push({ex::WsEventKind::sent,id,token});
            if(bytes=="ping"){push({ex::WsEventKind::message,id,1,"pong"});return true;}
             const auto v=bj::parse(bytes);const auto& o=v.as_object();
             if(o.at("op")=="login"){check(signed_endpoint&&!logged_in,"separate login");logged_in=true;push({ex::WsEventKind::message,id,1,R"({"event":"login","code":0})"});return true;}
             if(signed_endpoint)check(logged_in,"subscription after login");
            if(o.at("op")=="unsubscribe")push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"action","update"},{"arg",o.at("args").as_array().at(0)},{"data",bj::array{bj::object{}}}}),true,true});
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"event",o.at("op")},{"arg",o.at("args").as_array().at(0)}})});return true;}
        void abort(std::uint64_t id) noexcept override {std::lock_guard l(m);if(id==sid){sid=0;push({ex::WsEventKind::stopped,id,1});}}
        ex::WsTransportBatch drain() override {std::lock_guard l(m);ex::WsTransportBatch b;b.events.swap(events);dirty=false;return b;}
        void notify() noexcept override {std::lock_guard l(m);dirty=true;cv.notify_one();}
        void wait_for(std::chrono::milliseconds t) override {std::unique_lock l(m);cv.wait_for(l,t,[&]{return dirty;});}
        void shutdown() noexcept override {std::lock_guard l(m);sid=0;}
        void frame(std::string bytes){std::lock_guard l(m);check(sid!=0,"socket exists");push({ex::WsEventKind::message,sid,1,std::move(bytes),true,true});}
    };
    bj::value read(const std::filesystem::path& path){std::ifstream f(path);check(f.good(),"official corpus");return bj::parse(std::string(std::istreambuf_iterator<char>(f),{}));}
    std::string depth(std::uint64_t seq,std::uint64_t prev=0){return bj::serialize(bj::object{{"action",prev?"update":"snapshot"},{"arg",bj::object{{"instType","usdt-futures"},{"symbol","BTCUSDT"},{"topic","books"}}},{"data",bj::array{bj::object{{"seq",seq},{"pseq",prev},{"a",bj::array{bj::array{"100","1"}}},{"b",bj::array{bj::array{"99","2"}}}}}}});}
    void run(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        const auto corpus=read(root/"bitget/research/contracts/protocols.json");
        struct Case{const char* topic;std::size_t source;cat::FrameKind kind;};
        const std::array<Case,20> cases{{{"books",12,cat::FrameKind::snapshot},{"books1",12,cat::FrameKind::snapshot},{"books5",12,cat::FrameKind::snapshot},{"books50",12,cat::FrameKind::snapshot},
            {"rpi-books",14,cat::FrameKind::snapshot},{"rpi-books1",14,cat::FrameKind::snapshot},{"rpi-books5",14,cat::FrameKind::snapshot},{"rpi-books50",14,cat::FrameKind::snapshot},
            {"kline",4,cat::FrameKind::event},{"publicTrade",10,cat::FrameKind::event},{"funding-rate",5,cat::FrameKind::event},{"instruments",6,cat::FrameKind::event},{"liquidation",7,cat::FrameKind::event},
            {"margin-coins",8,cat::FrameKind::event},{"margin-loan",9,cat::FrameKind::event},{"open-interest-limit",11,cat::FrameKind::event},{"position-tier",13,cat::FrameKind::snapshot},{"reality-fills",15,cat::FrameKind::event},{"reality-orderbook",22,cat::FrameKind::snapshot},{"reality-orderbook-segmented",23,cat::FrameKind::snapshot}}};
        for(const auto& c:cases){const std::string topic=c.topic,op="bitget.uta.ws."+(topic=="publicTrade"?std::string("public-trade"):topic);
            auto resolved=(*snapshot)->resolve_stream(op);check(resolved.has_value(),op.c_str());const auto& pc=resolved->revision->protocols();
            bj::value data,sub,ack;
            for(const auto& example:corpus.as_array().at(c.source).as_object().at("examples").as_array()){
                const auto* v=example.as_object().if_contains("parsed_json");if(!v||!v->is_object())continue;
                if(v->as_object().if_contains("data"))data=*v;
                else if(v->as_object().if_contains("event"))ack=*v;
                else if(v->as_object().if_contains("op"))sub=*v;
            }
            check(data.is_object()&&sub.is_object()&&ack.is_object(),"source examples");
            // Варианты глубины: исходный пример адаптируется только по topic и числу уровней.
            auto& arg=sub.as_object().at("args").as_array().at(0).as_object();arg["topic"]=topic;
            if(topic=="liquidation")arg.erase("symbol"); // официальный ACK не возвращает symbol
            ack.as_object()["arg"]=arg;data.as_object()["arg"]=arg;
            if(topic.ends_with("1")){auto& row=data.as_object().at("data").as_array().at(0).as_object();for(auto k:{"a","b"})while(row.at(k).as_array().size()>1)row.at(k).as_array().pop_back();}
            bj::object params;
            if(auto* x=arg.if_contains("symbol"))params["symbol"]=*x;
            if(auto* x=arg.if_contains("coin"))params["coin"]=*x;else params["instrument_type"]=arg.at("instType");
            if(auto* x=arg.if_contains("interval"))params["interval"]=*x;
            auto p=cat::prepare_stream(pc,op,params,cat::StreamCommand::subscribe,{1,123});check(p&&bj::parse(p->message)==sub,op.c_str());
            check(cat::classify_stream_frame(*p,ack)==cat::FrameKind::ack,"ACK");check(cat::classify_stream_frame(*p,data)==c.kind,op.c_str());
            auto un=cat::prepare_stream(pc,op,params,cat::StreamCommand::unsubscribe,{2,123});sub.as_object()["op"]="unsubscribe";check(un&&bj::parse(un->message)==sub,"unsubscribe");
            // Данные после unsubscribe не доставляются, но ACK остаётся обязательным.
            auto late=data;late.as_object()["data"]=bj::array{bj::object{}};
            check(cat::classify_stream_frame(*un,late)==cat::FrameKind::ignored,"late data during unsubscribe");
            check(cat::classify_stream_frame(*p,late)==cat::FrameKind::malformed,"active malformed data remains rejected");
            check(cat::classify_stream_frame(*un,ack)==cat::FrameKind::unrelated,"subscribe ACK cannot finish unsubscribe");
            auto removed=ack;removed.as_object()["event"]="unsubscribe";
            check(cat::classify_stream_frame(*un,removed)==cat::FrameKind::ack,"exact unsubscribe ACK");
            auto wrong=data;wrong.as_object().at("arg").as_object()["instType"]="invalid";check(cat::classify_stream_frame(*p,wrong)==cat::FrameKind::unrelated,"wrong category");
            if(arg.if_contains("symbol")){wrong=data;wrong.as_object().at("arg").as_object()["symbol"]="ETHUSDT";check(cat::classify_stream_frame(*p,wrong)==cat::FrameKind::unrelated,"wrong symbol");}
            if(arg.if_contains("interval")){wrong=data;wrong.as_object().at("arg").as_object()["interval"]="3m";check(cat::classify_stream_frame(*p,wrong)==cat::FrameKind::unrelated,"wrong interval");}
            if(arg.if_contains("coin")){wrong=data;wrong.as_object().at("arg").as_object()["coin"]="ETH";check(cat::classify_stream_frame(*p,wrong)==cat::FrameKind::unrelated,"wrong coin");}
            wrong=data;wrong.as_object()["data"]=bj::array{bj::object{}};check(cat::classify_stream_frame(*p,wrong)==cat::FrameKind::malformed,"invalid payload");
            params["unexpected"]=true;check(!cat::prepare_stream(pc,op,params,cat::StreamCommand::subscribe,{1,123}),"extra param");
        }
        const auto tier=(*snapshot)->resolve_stream("bitget.uta.ws.position-tier");
        const auto& protocols=tier->revision->protocols();
        const auto tier_btc=cat::prepare_stream(protocols,"bitget.uta.ws.position-tier",
            bj::object{{"instrument_type","usdt-futures"},{"symbol","BTCUSDT"}},cat::StreamCommand::subscribe,{1,123});
        const auto tier_eth=cat::prepare_stream(protocols,"bitget.uta.ws.position-tier",
            bj::object{{"instrument_type","usdt-futures"},{"symbol","ETHUSDT"}},cat::StreamCommand::subscribe,{2,123});
        auto tier_frame=bj::parse(R"({"action":"snapshot","arg":{"instType":"usdt-futures","topic":"position-tier"},"data":{"list":[{"leverage":"150","maxTierValue":"300000","minTierValue":"0","mmr":"0.004","tier":"1"}],"symbol":"BTCUSDT"},"ts":1797560708669})");
        check(tier_btc&&tier_eth&&cat::classify_stream_frame(*tier_btc,tier_frame)==cat::FrameKind::snapshot&&
            cat::classify_stream_frame(*tier_eth,tier_frame)==cat::FrameKind::unrelated,"live position tier shape and symbol routing");
        tier_frame.as_object().at("data").as_object()["list"]=bj::array{bj::object{}};
        check(cat::classify_stream_frame(*tier_btc,tier_frame)==cat::FrameKind::malformed,"matched tier still requires a valid list");
        const auto liquidation=cat::prepare_stream(protocols,"bitget.uta.ws.liquidation",
            bj::object{{"instrument_type","usdt-futures"},{"symbol","ETHUSDT"}},cat::StreamCommand::subscribe,{1,123});
        const auto liquidation_ack=bj::parse(R"({"event":"subscribe","arg":{"instType":"usdt-futures","topic":"liquidation","symbol":"ETHUSDT"}})");
        check(liquidation&&cat::classify_stream_frame(*liquidation,liquidation_ack)==cat::FrameKind::ack,"symbol-specific liquidation subscription");
        // Live UTA: margin push указывает монету в строке, а не в arg.
        // Проверяем две подписки на одном канале и сохранение корреляции ACK.
        for(const auto& [topic,raw]:std::array<std::pair<std::string_view,std::string_view>,2>{{
            {"margin-coins",R"({"action":"snapshot","arg":{"instType":"uta","topic":"margin-coins"},"data":[{"marginCoin":"BTC","status":"enabled","discountRateList":[{"tierStartValue":"0","discountRate":"0.98"}]}]})"},
            {"margin-loan",R"({"action":"snapshot","arg":{"instType":"uta","topic":"margin-loan"},"data":[{"annualInterest":"0.073","coin":"BTC","dailyInterest":"0.0002","limit":"1500","status":"enabled"}]})"},
        }}){
            const auto operation="bitget.uta.ws."+std::string(topic);
            const auto stream=(*snapshot)->resolve_stream(operation);check(stream.has_value(),"margin stream");
            const auto& margin_protocols=stream->revision->protocols();
            const auto btc=cat::prepare_stream(margin_protocols,operation,bj::object{{"coin","BTC"}},cat::StreamCommand::subscribe,{1,123});
            const auto eth=cat::prepare_stream(margin_protocols,operation,bj::object{{"coin","ETH"}},cat::StreamCommand::subscribe,{2,123});
            check(btc&&eth,"margin requests");
            auto frame=bj::parse(raw);
            check(cat::classify_stream_frame(*btc,frame)==cat::FrameKind::event,"live margin payload");
            check(cat::classify_stream_frame(*eth,frame)==cat::FrameKind::unrelated,"margin payload cannot route to another coin");
            auto& data=frame.as_object().at("data").as_array();
            auto other=data.front().as_object();other[topic=="margin-coins"?"marginCoin":"coin"]="ETH";
            data.emplace_back(std::move(other));
            check(cat::classify_stream_frame(*btc,frame)==cat::FrameKind::unrelated&&
                cat::classify_stream_frame(*eth,frame)==cat::FrameKind::unrelated,"mixed coin payload is never fanned out");
            const bj::object ack{{"event","subscribe"},{"arg",bj::object{{"instType","uta"},{"topic",topic}}}};
            check(cat::classify_stream_frame(*btc,ack)==cat::FrameKind::unrelated,"missing coin in ACK is not accepted");
        }
        const auto oi=(*snapshot)->resolve_stream("bitget.uta.ws.open-interest-limit");check(oi.has_value(),"OI stream");
        const auto oi_sub=cat::prepare_stream(oi->revision->protocols(),"bitget.uta.ws.open-interest-limit",
            bj::parse(R"({"instrument_type":"usdt-futures","symbol":"BTCUSDT"})"),cat::StreamCommand::subscribe,{3,123});
        auto oi_data=bj::parse(R"({"action":"snapshot","arg":{"instType":"usdt-futures","topic":"open-interest-limit","symbol":"BTCUSDT"},"data":[{"singleNotionalValue":"300000000","singlePositionRatio":"0.2","symbol":"BTCUSDT","totalNotionalValue":"1000000000","totalPositionRatio":"0.4"}],"ts":1797445903818})");
        check(oi_sub&&cat::classify_stream_frame(*oi_sub,oi_data)==cat::FrameKind::event,"live OI uses singleNotionalValue");
        oi_data.as_object().at("data").as_array().front().as_object()["singleNotionalValue"]=300000000;
        check(cat::classify_stream_frame(*oi_sub,oi_data)==cat::FrameKind::malformed,"OI exact decimal string required");
        const std::string op="bitget.uta.ws.books",kl="bitget.uta.ws.kline",params=R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})";
        auto resolved=(*snapshot)->resolve_stream(op);const auto& pc=resolved->revision->protocols();auto p=cat::prepare_stream(pc,op,bj::parse(params),cat::StreamCommand::subscribe,{1,123});check(p.has_value(),"depth prepare");
        auto d=bj::parse(depth(9007199254740993ULL));check(cat::bitget_depth_sequence(d)->first==9007199254740993ULL,"exact seq");
        d.as_object().at("data").as_array().at(0).as_object()["seq"]="18446744073709551616";check(cat::classify_stream_frame(*p,d)==cat::FrameKind::malformed,"overflow seq");
        ex::WsOptions o;o.enabled_operations={op,kl};o.unsubscribe_grace=0ms;o.idle_timeout=100ms;o.reconnect_min=30ms;o.reconnect_max=100ms;
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();auto made=ex::WsEngine::create(*snapshot,o,std::make_shared<ex::RateLimiter>(),std::move(fake));check(made.has_value(),"engine");auto& e=**made;
        auto a=e.subscribe("a",op,params),b=e.subscribe("b",op,params),k=e.subscribe("k",kl,R"({"symbol":"BTCUSDT","interval":"1m"})"),k2=e.subscribe("k2",kl,R"({"symbol":"BTCUSDT","interval":"5m"})");check(a&&b&&k&&k2,"admission");
        auto syncing=[&](std::string_view who,std::uint64_t id){return e.state(who,id)->state==g::StreamState::syncing;};
        until([&]{return syncing("a",*a)&&syncing("k",*k)&&syncing("k2",*k2);},"ACKs");check(e.statistics().connects==1&&e.statistics().subscribes==3,"one socket, independent interval");
        const auto raw=depth(10);wire->frame(raw);until([&]{return e.state("a",*a)->queued&&e.state("b",*b)->queued;},"depth fanout");auto pa=e.next("a",*a),pb=e.next("b",*b);check(pa&&pb&&!pa->binary&&pa->raw==pb->raw&&*pa->raw==raw,"shared raw");
        wire->frame(depth(11,9));until([&]{return e.state("a",*a)->queued!=0;},"delta");check(e.next("a",*a)->sequence==2,"delta seq");(void)e.next("b",*b);
        const auto ep=e.state("a",*a)->epoch;wire->frame(depth(15,13));until([&]{return e.state("a",*a)->epoch>ep&&syncing("a",*a);},"gap resync");check(!e.next("a",*a)&&e.statistics().connects==1,"gap not forwarded");wire->frame(depth(16));until([&]{return e.state("a",*a)->queued!=0;},"recovered snapshot");check(e.next("a",*a)->sequence==1,"fresh epoch");(void)e.next("b",*b);
        const auto old=e.state("a",*a)->epoch;auto late=e.subscribe("late",op,params);check(late.has_value(),"late join");until([&]{return e.state("a",*a)->epoch>old&&syncing("late",*late);},"late resync");wire->frame(depth(17));until([&]{return e.state("late",*late)->queued!=0;},"late snapshot");check(e.next("late",*late)->sequence==1,"late baseline");
        wire->frame(R"({"action":"update","arg":{"instType":"spot","topic":"kline","symbol":"BTCUSDT","interval":"1m"},"data":[{"start":"1710518400000","open":"100","close":"101","high":"102","low":"99","volume":"1","turnover":"100"}]})");until([&]{return e.state("k",*k)->queued!=0;},"update-only event");check(e.next("k",*k).has_value()&&!e.next("k2",*k2),"interval isolation");
         check(e.unsubscribe("a",*a)&&e.unsubscribe("b",*b)&&e.unsubscribe("late",*late)&&e.unsubscribe("k",*k)&&e.unsubscribe("k2",*k2),"release");until([&]{return e.statistics().sessions==0;},"drain");check(e.statistics().connects==1&&e.statistics().unsubscribes==e.statistics().unsubscribe_acks,"late data does not destroy ACKs or shared session");e.shutdown();
         const std::string reality="bitget.uta.ws.reality-orderbook",reality_params=R"({"symbol":"RAAPLUSDT"})";
         auto reality_stream=(*snapshot)->resolve_stream(reality);check(reality_stream.has_value(),"Reality descriptor");
         auto binding=std::make_shared<ex::WsBinding>();
         binding->operation=reality_stream->descriptor->identity;binding->revision=reality_stream->revision;
         binding->principal="reader";binding->account_ref="ref";binding->generation=1;
         binding->quota={"bitget","live","egress","uid","account","credential",{},"master"};
         binding->auth_identity=std::make_shared<int>(0);
         binding->authorized=[]{return true;};binding->gate=[](const auto& dispatch){return dispatch();};
         binding->login=[](std::uint64_t token,ex::Clock::time_point)->std::expected<std::optional<ex::WsLoginRequest>,g::Status>{
             return ex::WsLoginRequest{token,R"({"op":"login"})","login",1min};};
         binding->login_result=[](const auto&,std::string_view frame,bool text){
             return text&&frame==R"({"event":"login","code":0})"?ex::WsFrameClass::ack:ex::WsFrameClass::unrelated;};
         o.enabled_operations={reality};auto reality_fake=std::make_unique<Fake>();auto* reality_wire=reality_fake.get();
         auto signed_engine=ex::WsEngine::create(*snapshot,o,std::make_shared<ex::RateLimiter>(),std::move(reality_fake));
         check(signed_engine.has_value(),"signed engine");
         const auto unsigned_result=(*signed_engine)->subscribe("reader",reality,reality_params);
         check(!unsigned_result&&unsigned_result.error()==g::Status::access_denied,"anonymous Reality denied before connection");
         auto sub=(*signed_engine)->subscribe("reader",reality,reality_params,binding);
         check(sub.has_value(),"bound Reality admitted");
         until([&]{return (*signed_engine)->state("reader",*sub)->state==g::StreamState::syncing;},"signed subscription ACK");
         const std::string book=R"({"arg":{"instType":"UTA","topic":"reality-orderbook","symbol":"RAAPLUSDT"},"action":"snapshot","ts":1740000000000,"data":{"a":[["227.55","80"]],"b":[["227.50","100"]]}})";
         reality_wire->frame(book);
         until([&]{return (*signed_engine)->state("reader",*sub)->queued!=0;},"signed snapshot");
         check(*(*signed_engine)->next("reader",*sub)->raw==book,"exact Reality payload");
         reality_wire->frame(R"({"event":"error","code":30035})");
         until([&]{return (*signed_engine)->state("reader",*sub)->terminal;},"whitelist refusal is terminal");
         check((*signed_engine)->state("reader",*sub)->status==g::Status::access_denied,"whitelist refusal classified");
         check((*signed_engine)->unsubscribe("reader",*sub),"release refused subscription");
         until([&]{return (*signed_engine)->statistics().sessions==0;},"signed session drains");
         check((*signed_engine)->statistics().reconnects==0,"whitelist refusal does not retry");
    }
}
int main(int argc,char** argv){try{check(argc==2,"exchange root");run(argv[1]);std::cout<<"Bitget JSON WS 20 channel contracts and scheduler tests passed\n";return EXIT_SUCCESS;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
