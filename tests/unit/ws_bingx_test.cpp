#include <quaxis/gateway/websocket.hpp>
#include "exchanges/registry.hpp"
#include "execution/bingx_probe_capture.hpp"
#include <zlib.h>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace g=quaxis::gateway;
namespace ex=g::execution;
namespace cat=g::catalog;
namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
    void check(bool result,const char* why){if(!result)throw std::runtime_error(why);}
    template<class Predicate> void until(Predicate predicate,const char* why){
        const auto deadline=ex::Clock::now()+8s;
        do{if(predicate())return;std::this_thread::sleep_for(5ms);}while(ex::Clock::now()<deadline);
        throw std::runtime_error(why);
    }
    std::string gzip(std::string_view input){
        z_stream stream{};
        check(deflateInit2(&stream,9,Z_DEFLATED,MAX_WBITS+16,8,Z_DEFAULT_STRATEGY)==Z_OK,"gzip init");
        struct End{z_stream* p;~End(){deflateEnd(p);}} end{&stream};
        stream.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
        stream.avail_in=static_cast<uInt>(input.size());
        std::string out;std::array<char,4096> buffer{};
        int result;
        do{
            stream.next_out=reinterpret_cast<Bytef*>(buffer.data());stream.avail_out=static_cast<uInt>(buffer.size());
            result=deflate(&stream,Z_FINISH);check(result==Z_OK||result==Z_STREAM_END,"gzip encode");
            out.append(buffer.data(),buffer.size()-stream.avail_out);
        }while(result!=Z_STREAM_END);
        return out;
    }
    // Управляемый test transport. Имитирует контракт QXSLib, но не заявляет
    // реального DNS/TLS. stop намеренно задерживается до команды теста:
    // проверяем, что engine не освобождает session/lease преждевременно.
    class Controlled final:public ex::WsTransport {
        struct Session {std::string profile;bool aborted=false;};
        std::mutex mutex_;std::condition_variable cv_;bool dirty_=false;
        std::map<std::uint64_t,Session> sessions_;
        std::vector<std::pair<std::uint64_t,std::string>> writes_;
        std::vector<ex::WsTransportEvent> events_;
        void push(ex::WsTransportEvent event){events_.push_back(std::move(event));dirty_=true;cv_.notify_one();}
    public:
        bool connect(std::uint64_t id,const cat::ProtocolProfile& profile)override{
            std::lock_guard lock(mutex_);
            sessions_.emplace(id,Session{profile.id,false});
            push({ex::WsEventKind::connecting,id,1,{},true,true,0,ex::WsTransportStage::dns});
            if(profile.id=="spot-ws-json")push({ex::WsEventKind::opened,id,1,{},true,true,101});
            return true;
        }
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point)override{
            std::lock_guard lock(mutex_);
            if(!sessions_.contains(id)||sessions_.at(id).aborted)return false;
            if(sessions_.at(id).profile=="spot-ws-json"){
                const auto cmd=bj::parse(bytes);
                push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",cmd.as_object().at("id")},{"result",nullptr}})});
            }
            writes_.emplace_back(id,std::move(bytes));push({ex::WsEventKind::sent,id,token});return true;
        }
        void abort(std::uint64_t id)noexcept override{
            std::lock_guard lock(mutex_);auto it=sessions_.find(id);if(it==sessions_.end())return;
            if(it->second.profile=="spot-ws-json"){sessions_.erase(it);push({ex::WsEventKind::stopped,id,1});}
            else it->second.aborted=true;
        }
        ex::WsTransportBatch drain()override{std::lock_guard lock(mutex_);ex::WsTransportBatch out;out.events.swap(events_);dirty_=false;return out;}
        void notify()noexcept override{std::lock_guard lock(mutex_);dirty_=true;cv_.notify_one();}
        void wait_for(std::chrono::milliseconds timeout)override{std::unique_lock lock(mutex_);cv_.wait_for(lock,timeout,[this]{return dirty_;});}
        void shutdown()noexcept override{std::lock_guard lock(mutex_);sessions_.clear();}
        std::uint64_t session(std::string_view profile){std::lock_guard lock(mutex_);
            for(const auto& [id,s]:sessions_)if(s.profile==profile)return id;
            return 0;
        }
        bool aborted(std::uint64_t id){std::lock_guard lock(mutex_);return sessions_.contains(id)&&sessions_.at(id).aborted;}
        void fail_tls(std::uint64_t id){std::lock_guard lock(mutex_);
            push({ex::WsEventKind::disconnected,id,1,{},true,false,0,ex::WsTransportStage::tls,
                std::make_error_code(std::errc::permission_denied)});
        }
        void stop(std::uint64_t id){std::lock_guard lock(mutex_);check(sessions_.contains(id)&&sessions_.at(id).aborted,"stop only after abort");
            sessions_.erase(id);push({ex::WsEventKind::stopped,id,1});}
        void open(std::uint64_t id){std::lock_guard lock(mutex_);push({ex::WsEventKind::opened,id,1,{},true,true,101});}
        void frame(std::uint64_t id,std::string bytes,bool text,std::uint64_t generation=1){std::lock_guard lock(mutex_);
            push({ex::WsEventKind::message,id,generation,std::move(bytes),text});}
        void compressed(std::uint64_t id,std::string_view raw,std::uint64_t generation=1){frame(id,gzip(raw),false,generation);}
        std::optional<bj::object> command(std::uint64_t id,std::string_view verb){std::lock_guard lock(mutex_);
            for(const auto& [sid,raw]:writes_)if(sid==id&&raw!="Pong"){
                const auto v=bj::parse(raw);const auto* type=v.as_object().if_contains("reqType");
                if(type&&type->as_string()==verb)return v.as_object();
            }
            return {};
        }
        bool pong(std::uint64_t id){std::lock_guard lock(mutex_);return std::ranges::any_of(writes_,[id](const auto& w){return w.first==id&&w.second=="Pong";});}
    };
    constexpr std::string_view bingx="bingx.swap.ws.depth5",trade="bingx.swap.ws.trade",binance="binance.spot.ws.book-ticker";
    constexpr std::string_view depth=R"({"code":0,"dataType":"BTC-USDT@depth5@500ms","ts":1791849600123,"data":{"bids":[["1.00000000000000000001","2"]],"asks":[["1.2","3"]]}})";
    constexpr std::string_view ticker=R"({"stream":"btcusdt@bookTicker","data":{"u":9007199254740993,"s":"BTCUSDT","b":"1.1","B":"2","a":"1.2","A":"3"}})";
    // Повторяем envelope фактического subscribe ACK, подставляя ID
    // текущей команды. Для unsubscribe/NACK это синтетические fixtures.
    std::string ack(const bj::object& cmd,int code=0){
        return bj::serialize(bj::object{{"id",cmd.at("id")},{"code",code},
            {"msg",""},{"dataType",""},{"data",nullptr}});
    }
    void capture_test(const cat::ProtocolProfile& profile){
        ex::BingxProbeLog log;
        auto fake=std::make_unique<Controlled>();auto* wire=fake.get();
        ex::BingxProbeCapture capture(std::move(fake),log);
        auto denied=profile;denied.auth=cat::SessionAuth::listen_key;
        check(!capture.connect(7,denied),"private capture forbidden");
        denied=profile;denied.endpoint="wss://example.com/";
        check(!capture.connect(7,denied),"foreign origin capture forbidden");
        check(capture.connect(7,profile),"public capture connect");
        const std::string request=R"({"id":"17","reqType":"sub","dataType":"BTC-USDT@depth5@500ms"})";
        check(capture.send(7,17,request,ex::Clock::now()+2s),"capture send forwarded");
        const std::string response=R"({"id":"17","code":0,"msg":"","dataType":"","data":null})";
        auto compressed=gzip(response);wire->frame(7,compressed,false);
        auto batch=capture.drain();
        check(std::ranges::any_of(batch.events,[&](const auto& event){return event.kind==ex::WsEventKind::message&&event.bytes==compressed;}),"capture does not mutate wire bytes");
        check(log.frames.size()==2&&!log.frames[0].received&&log.frames[0].bytes==request&&
            log.frames[1].received&&!log.frames[1].text&&log.frames[1].bytes==compressed,"capture exact TX/RX bytes");
        wire->frame(7,std::string(ex::BingxProbeLog::max_bytes+1,'x'),true);
        for(std::size_t i=0;i<ex::BingxProbeLog::max_frames+1;++i)wire->frame(7,"Ping",true);
        batch=capture.drain();
        check(batch.events.size()==ex::BingxProbeLog::max_frames+2,"capture limit does not drop transport events");
        check(log.frames.size()==ex::BingxProbeLog::max_frames&&!log.frames[2].bytes&&
            log.frames[2].wire_bytes==ex::BingxProbeLog::max_bytes+1&&!log.allocation_failed,"capture bounded");
        capture.shutdown();
    }
    void run(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        const auto* public_profile=(*snapshot)->exchange("bingx")->protocols().profile("swap-ws-public");
        check(public_profile!=nullptr,"public profile");capture_test(*public_profile);
        ex::WsOptions options;options.enabled_operations={std::string(bingx),std::string(trade),std::string(binance)};
        options.max_sessions=2;options.ack_timeout=2s;options.unsubscribe_grace=120ms;options.idle_timeout=50ms;
        options.reconnect_min=30ms;options.reconnect_max=100ms;
        auto fake=std::make_unique<Controlled>();auto* wire=fake.get();auto limiter=std::make_shared<ex::RateLimiter>();
        auto engine=ex::WsEngine::create(*snapshot,options,limiter,std::move(fake));check(engine.has_value(),"engine");auto& e=**engine;
        auto a=e.subscribe("a",bingx,R"({"symbol":"BTC-USDT"})"),b=e.subscribe("b",bingx,R"({"symbol":"BTC-USDT"})");
        auto c=e.subscribe("c",binance,R"({"symbol":"BTCUSDT"})");check(a&&b&&c,"admissions");
        until([&]{return wire->session("swap-ws-public")!=0&&e.state("c",*c)->state==g::StreamState::syncing;},"parallel connection and Binance ACK");
        auto sid=wire->session("swap-ws-public");const auto other=wire->session("spot-ws-json");
        wire->frame(other,std::string(ticker),true);
        until([&]{return e.state("c",*c)->state==g::StreamState::live;},"Binance LIVE independent of BingX");
        check(e.next("c",*c).has_value(),"Binance data");
        wire->fail_tls(sid);
        until([&]{return wire->aborted(sid)&&e.state("a",*a)->state==g::StreamState::reconnecting;},"TLS failure classified");
        check(e.state("a",*a)->status==g::Status::tls_error&&e.statistics().sessions==2,"TLS status and held lease");
        const auto diagnostics=e.diagnostics();
        check(std::ranges::any_of(diagnostics,[sid](const auto& d){return d.session==sid&&d.generation==1&&d.exchange=="bingx"&&
            d.profile=="swap-ws-public"&&d.reason=="disconnected"&&d.stage==ex::WsTransportStage::tls&&
            d.error==std::errc::permission_denied;}),"transport metadata preserved");
        check(wire->session("swap-ws-public")==sid&&e.statistics().connects==2,"no reconnect before stop");
        wire->stop(sid);
        until([&]{const auto n=wire->session("swap-ws-public");return n&&n!=sid&&e.state("a",*a)->state==g::StreamState::connecting;},"reconnect admitted after stop");
        const auto next=wire->session("swap-ws-public");
        check(e.state("a",*a)->status==g::Status::tls_error,"CONNECTING must not reset previous failure");
        wire->open(next);
        until([&]{return wire->command(next,"sub").has_value();},"BingX subscribe");
        const auto sub=*wire->command(next,"sub");
        check(sub.at("dataType").as_string()=="BTC-USDT@depth5@500ms"&&sub.at("id").is_string(),"exact documented request");
        wire->compressed(next,ack(sub),2); // wrong generation must not establish ACK
        wire->compressed(next,depth);      // valid data before ACK is not LIVE
        wire->compressed(next,R"({"id":"wrong","code":0,"msg":""})");
        wire->compressed(next,"Ping");
        until([&]{return wire->pong(next);},"gzip Ping -> text Pong");
        check(e.state("a",*a)->state==g::StreamState::subscribing&&!e.next("a",*a),"no LIVE before matching ACK");
        wire->compressed(next,ack(sub));
        until([&]{return e.state("a",*a)->state==g::StreamState::syncing;},"matching compressed ACK with empty dataType");
        check(e.operation_statistics().at(std::string(bingx)).subscribe_acks==1 &&
            e.state("b",*b)->state==g::StreamState::syncing && !e.next("a",*a) &&
            !e.next("b",*b) && !wire->aborted(next),"ACK alone cannot establish LIVE or abort session");
        wire->compressed(next,R"({"code":0,"dataType":"BTC-USDT@depth5","ts":1,"data":{"bids":[],"asks":[]}})");
        wire->compressed(next,"Ping");
        until([&]{return e.statistics().heartbeat_received>=2;},"legacy frame processed");
        check(e.state("a",*a)->state==g::StreamState::syncing&&!e.next("a",*a),"legacy topic does not establish LIVE");
        wire->compressed(next,depth);
        until([&]{return e.state("a",*a)->queued==1&&e.state("b",*b)->queued==1;},"gzip snapshot fan-out");
        auto pa=e.next("a",*a),pb=e.next("b",*b);
        check(pa&&pb&&pa->raw==pb->raw&&*pa->raw==depth&&pa->epoch==2&&pa->sequence==1,"shared exact decoded RAW");
        check(e.state("c",*c)->state==g::StreamState::live,"unrelated exchange not reset");
        check(e.unsubscribe("a",*a)&&e.unsubscribe("b",*b),"remove BingX consumers");
        until([&]{return wire->command(next,"unsub").has_value();},"unsubscribe sent");
        const auto unsub=*wire->command(next,"unsub");
        check(unsub.at("dataType")==sub.at("dataType")&&unsub.at("id")!=sub.at("id"),"matching topic, unique unsubscribe id");
        wire->compressed(next,ack(sub));wire->compressed(next,"Ping");
        until([&]{return e.statistics().heartbeat_received>=3;},"wrong ACK processed");
        check(e.operation_statistics().at(std::string(bingx)).unsubscribe_acks==0&&!wire->aborted(next),"wrong ACK cannot release lease");
        wire->compressed(next,ack(unsub));
        until([&]{return wire->aborted(next);},"matching unsubscribe ACK, then idle abort");
        wire->stop(next);
        check(e.unsubscribe("c",*c),"remove Binance consumer");
        until([&]{return e.statistics().sessions==0&&e.statistics().channels==0;},"both sessions naturally drained");
        const auto counts=e.operation_statistics().at(std::string(bingx));
        check(counts.subscribe_acks==1&&counts.unsubscribe_acks==1&&counts.snapshots==1&&counts.reconnects==1&&counts.nacks==0,"operation-specific accounting");
        // Повторная подписка после drain проверяет, что quota/lease не утекли.
        auto d=e.subscribe("a",bingx,R"({"symbol":"BTC-USDT"})");check(d.has_value(),"readmission");
        until([&]{return wire->session("swap-ws-public")!=0;},"slot reused");
        const auto rejected=wire->session("swap-ws-public");wire->open(rejected);
        until([&]{return wire->command(rejected,"sub").has_value();},"new subscription");
        wire->compressed(rejected,ack(*wire->command(rejected,"sub"),100400));
        until([&]{return e.state("a",*d)->terminal&&wire->aborted(rejected);},"NACK terminal");
        check(e.state("a",*d)->status==g::Status::exchange_rejected&&e.operation_statistics().at(std::string(bingx)).nacks==1,"NACK not success");
        wire->stop(rejected);check(e.unsubscribe("a",*d),"remove rejected consumer");
        until([&]{return e.statistics().sessions==0;},"rejected session drained");
        auto f=e.subscribe("a",bingx,R"({"symbol":"BTC-USDT"})");check(f.has_value(),"admit malformed frame scenario");
        until([&]{return wire->session("swap-ws-public")!=0;},"malformed scenario session");
        const auto malformed=wire->session("swap-ws-public");wire->open(malformed);
        until([&]{return wire->command(malformed,"sub").has_value();},"malformed scenario subscribe");
        wire->frame(malformed,"not gzip",false);
        until([&]{return wire->aborted(malformed);},"bad gzip closes transport");
        check(e.state("a",*f)->status==g::Status::protocol_error&&!e.next("a",*f),"bad gzip not delivered");
        check(e.unsubscribe("a",*f),"remove malformed consumer");wire->stop(malformed);
        until([&]{return e.statistics().sessions==0&&e.statistics().channels==0;},"all leases released");
        auto trades=e.subscribe("a",trade,R"({"symbol":"BTC-USDT"})");check(trades.has_value(),"event stream admitted");
        until([&]{return wire->session("swap-ws-public")!=0;},"trade session");
        const auto trade_session=wire->session("swap-ws-public");wire->open(trade_session);
        until([&]{return wire->command(trade_session,"sub").has_value();},"trade subscribe");
        const auto trade_sub=*wire->command(trade_session,"sub");
        check(trade_sub.at("dataType")=="BTC-USDT@trade","trade wire topic");
        wire->compressed(trade_session,ack(trade_sub));
        until([&]{return e.state("a",*trades)->state==g::StreamState::syncing;},"trade ACK");
        constexpr std::string_view first=R"({"code":0,"dataType":"BTC-USDT@trade","data":[{"t":"1800000000000000001","s":"BTC-USDT","m":false,"T":1797410000000,"q":"2","p":"0.1234567890123456789"}]})";
        constexpr std::string_view second=R"({"code":0,"dataType":"BTC-USDT@trade","data":[{"t":"1800000000000000002","s":"BTC-USDT","m":true,"T":1797410000001,"q":"1","p":"0.1234567890123456788"}]})";
        wire->compressed(trade_session,first);wire->compressed(trade_session,second);
        until([&]{return e.state("a",*trades)->queued==2;},"trade events are not coalesced");
        const auto first_packet=e.next("a",*trades),second_packet=e.next("a",*trades);
        check(first_packet&&second_packet&&*first_packet->raw==first&&*second_packet->raw==second&&
            second_packet->sequence==first_packet->sequence+1,"trade RAW and sequence");
        check(e.unsubscribe("a",*trades),"remove trade consumer");
        until([&]{
            if(wire->command(trade_session,"unsub"))return true;
            wire->compressed(trade_session,second);
            return false;
        },"continued trade pushes cannot postpone unsubscribe");
        wire->compressed(trade_session,ack(*wire->command(trade_session,"unsub")));
        until([&]{return wire->aborted(trade_session);},"trade session idle");
        wire->stop(trade_session);
        until([&]{return e.statistics().sessions==0&&e.statistics().channels==0;},"trade session drained");
        e.shutdown();check(e.statistics().queued_bytes==0&&e.statistics().overflow==0&&e.statistics().diagnostics_dropped==0,"bounded diagnostic and queue drain");
    }
}
int main(int argc,char** argv){try{check(argc==2,"exchanges directory");run(argv[1]);std::cout<<"BingX WS engine regression passed\n";return EXIT_SUCCESS;}
catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
