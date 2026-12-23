#include "client/stream_worker.hpp"
#include "core/stream_wire.hpp"
#include <boost/json.hpp>
#include <atomic>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
using namespace std::chrono_literals;
namespace c=quaxis::gateway::client;
namespace d=c::detail;
namespace bj=boost::json;
namespace {
    struct Shared {
        std::atomic<unsigned> connections{0},subscribes{0},unsubscribes{0};
        std::atomic<bool> disconnect{false},deny{false},silent{false};
        std::atomic<bool> terminal{false},dropped{false};
        std::mutex mutex;std::string exact_params;
    };
    class Wire final:public d::StreamWire {
        Shared& shared_;unsigned connection_;unsigned next_id_=0;
        std::deque<c::StreamFrame> frames_;
        void push(bj::object obj){frames_.push_back({bj::serialize(obj),{},false});}
    public:
        Wire(Shared& shared,unsigned connection):shared_(shared),connection_(connection){}
        std::expected<void,c::Failure> send(std::string_view message,std::chrono::milliseconds,std::stop_token)override{
            auto o=bj::parse(message).as_object();const auto req=o.at("request_id").as_string();const auto type=o.at("type").as_string();
            if(type=="subscribe"){
                ++shared_.subscribes;
                {std::lock_guard lock(shared_.mutex);shared_.exact_params=std::string(message);}
                if(shared_.silent)return {};
                if(shared_.deny){push({{"type","error"},{"request_id",req},{"status","ACCESS_DENIED"}});return {};}
                auto id=std::to_string(connection_)+"-"+std::to_string(++next_id_);
                push({{"type","status"},{"subscription_id",id},{"state","CONNECTING"}});
                push({{"type","subscribed"},{"request_id",req},{"subscription_id",id},{"state","LIVE"}});
                push({{"type","data"},{"subscription_id",id},{"epoch",1},{"sequence",1},{"format","json"},{"payload","{\"n\":9007199254740993}"}});
                frames_.push_back({bj::serialize(bj::object{{"type","data"},{"subscription_id",id},{"format","binary"}}),std::string("\0\xff",2),true});
                return {};
            }
            if(type=="unsubscribe"){
                ++shared_.unsubscribes;auto id=o.at("subscription_id").as_string();
                // Уже queued data может опередить unsubscribe ACK.
                push({{"type","data"},{"subscription_id",id},{"format","json"},{"payload","{}"}});
                push({{"type","unsubscribed"},{"request_id",req},{"subscription_id",id}});return {};
            }
            return std::unexpected(c::Failure{c::FailureKind::invalid_request});
        }
        std::expected<c::StreamFrame,c::Failure> next(std::chrono::milliseconds timeout,std::stop_token stop)override{
            if(stop.stop_requested())return std::unexpected(c::Failure{c::FailureKind::canceled});
            if(shared_.terminal.exchange(false)){
                shared_.disconnect=true;
                return c::StreamFrame{R"({"type":"error","subscription_id":"1-1","status":"ACCESS_DENIED"})",{},false};
            }
            if(shared_.disconnect.exchange(false)){shared_.dropped=true;return std::unexpected(c::Failure{c::FailureKind::transport});}
            if(!frames_.empty()){auto f=std::move(frames_.front());frames_.pop_front();return f;}
            std::this_thread::sleep_for(std::min(timeout,5ms));return std::unexpected(c::Failure{c::FailureKind::timeout});
        }
    };
    c::StreamOutcome result(c::StreamFuture f){
        if(!f)return std::unexpected(f.error());
        if(f->wait_for(4s)!=std::future_status::ready)throw std::runtime_error("SDK future did not complete");
        return f->get();
    }
    c::AsyncStreamOptions options(){c::AsyncStreamOptions o;o.reconnect_min=10ms;o.reconnect_max=50ms;o.restore_timeout=500ms;return o;}
    d::WireFactory factory(Shared& s){return [&s](std::chrono::milliseconds,std::stop_token)->std::expected<std::unique_ptr<d::StreamWire>,c::Failure>{return std::make_unique<Wire>(s,++s.connections);};}
}
int main(){
    int failures=0;auto check=[&](bool ok,const char* message){if(!ok){std::cerr<<message<<'\n';++failures;}};
    try{
        // Binary framing and exact payload incl. NUL, high bytes, no base64.
        const std::string raw("\0\xff",2);const std::string meta=R"({"type":"data","format":"binary"})";
        auto encoded=quaxis::gateway::stream_wire::encode(meta,raw,64);if(!encoded)return 1;auto frame=*encoded;
        auto split=d::split_frame(frame,true,64);check(split&&split->json==meta&&split->payload==raw&&split->binary,"binary framing");
        check(!d::split_frame(std::string("\0\0\0\2{}",6)+raw,true,64),"invalid binary metadata");
        check(!d::split_frame(frame,true,4)&&!d::split_frame(std::string("\0\0\0\x7f{}",6),true,64)&&!d::split_frame(std::string(4,'\0'),true,64),"binary bounds");
        {
            Shared pair;auto opts=options();opts.events=4;
            d::StreamWorker stream(opts,factory(pair));
            auto first=result(stream.subscribe("first","{}",2s,{}));
            auto second=result(stream.subscribe("second","{}",2s,{}));
            if(!first||!second)return 1;
            pair.terminal=true;
            for(int i=0;i<200&&!pair.dropped;++i)std::this_thread::sleep_for(5ms);
            check(pair.dropped,"disconnect before consuming error");
            // Both notices must wake the idle worker before its 25 ms poll.
            auto error=result(stream.next(15ms,{}));
            check(error&&error->kind==c::StreamEventKind::error&&error->subscription==first->subscription&&
                  error->frame.json.contains("ACCESS_DENIED"),"sticky logical terminal");
            auto gap=result(stream.next(15ms,{}));
            auto restored=result(stream.next(1s,{}));
            check(gap&&gap->kind==c::StreamEventKind::disconnected&&restored&&
                  restored->subscription==second->subscription&&pair.subscribes==3,"restore only surviving subscription");
        }
        Shared state;d::StreamWorker worker(options(),factory(state));
        const std::string params=R"({ "symbol":"BTCUSDT", "amount":0.00000000000000000001 })";
        auto sub=result(worker.subscribe_private("binance.spot.ws.book-ticker","account-a",params,2s,{}));
        check(sub&&sub->kind==c::StreamEventKind::subscribed&&sub->subscription!=0,"subscribe ACK");if(!sub)return 1;const auto id=sub->subscription;const auto epoch=sub->connection_epoch;
        {std::lock_guard lock(state.mutex);check(state.exact_params.find(params)!=std::string::npos,"exact params bytes");check(bj::parse(state.exact_params).as_object().at("account_ref").as_string()=="account-a","private alias retained");}
        auto data=result(worker.next(2s,{}));check(data&&data->kind==c::StreamEventKind::data&&data->subscription==id&&data->frame.json.find("9007199254740993")!=std::string::npos,"text data");
        auto binary=result(worker.next(2s,{}));check(binary&&binary->frame.binary&&binary->frame.payload==raw&&binary->subscription==id,"binary data");
        state.disconnect=true;auto gap=result(worker.next(2s,{}));check(gap&&gap->kind==c::StreamEventKind::disconnected&&gap->connection_epoch==epoch,"explicit discontinuity");
        auto restored=result(worker.next(2s,{}));check(restored&&restored->kind==c::StreamEventKind::subscribed&&restored->subscription==id&&restored->connection_epoch>epoch,"stable ID on restore");
        check(state.connections==2&&state.subscribes==2,"one restored subscription");
        {std::lock_guard lock(state.mutex);check(bj::parse(state.exact_params).as_object().at("account_ref").as_string()=="account-a","private restore retains alias");}
        auto unsub=result(worker.unsubscribe(id,2s,{}));check(unsub&&unsub->kind==c::StreamEventKind::unsubscribed&&state.unsubscribes==1,"unsubscribe ACK despite in-flight data");
        // После отписки не выдаём старые queued packets.
        auto after=result(worker.next(100ms,{}));check(!after&&after.error().kind==c::FailureKind::timeout,"no queued data after unsubscribe");
        state.disconnect=true;(void)result(worker.next(2s,{}));std::this_thread::sleep_for(80ms);check(state.connections==2&&state.subscribes==2,"no restore after unsubscribe");
        auto invalid=result(worker.subscribe("operation","{},\"injected\":true",1s,{}));check(!invalid&&invalid.error().kind==c::FailureKind::invalid_request,"no request injection");
        state.deny=true;auto refused=result(worker.subscribe("operation","{}",2s,{}));check(refused&&refused->kind==c::StreamEventKind::error,"ACL rejection not replayed");
        state.deny=false;state.silent=true;auto timed=result(worker.subscribe("operation","{}",150ms,{}));check(!timed&&timed.error().kind==c::FailureKind::timeout,"unconfirmed subscribe timeout");
        auto gap2=result(worker.next(2s,{}));check(gap2&&gap2->kind==c::StreamEventKind::disconnected,"timeout tears down connection");auto sends=state.subscribes.load();std::this_thread::sleep_for(80ms);check(state.subscribes==sends,"unconfirmed subscribe not replayed");
        auto empty=result(worker.next(15ms,{}));
        check(!empty&&empty.error().kind==c::FailureKind::timeout,"consumed gap is not replayed");
        auto waiting=worker.next(5s,{});worker.stop();auto canceled=result(std::move(waiting));check(!canceled&&canceled.error().kind==c::FailureKind::canceled,"stop fulfills waiter");
        // Overflow cannot appear as a continuous stream. Recovery waits
        // for the client to observe the gap, preventing reconnect spin.
        Shared pressure;auto small=options();small.events=1;d::StreamWorker slow(small,factory(pressure));
        auto first=result(slow.subscribe("operation","{}",1s,{}));check(first.has_value(),"pressure subscription");
        std::this_thread::sleep_for(100ms);check(pressure.connections==1,"no reconnect spin while slow consumer");auto overflow=result(slow.next(1s,{}));check(overflow&&overflow->kind==c::StreamEventKind::disconnected,"overflow explicit gap");slow.stop();
        Shared queued;auto cap=options();cap.endpoint.queue_limit=1;d::StreamWorker limited(cap,factory(queued));
        {
            Shared delayed;delayed.silent=true;
            d::StreamWorker stalled(options(),[&](auto timeout,auto stop){
                std::this_thread::sleep_for(350ms);return factory(delayed)(timeout,stop);
            });
            auto active=stalled.subscribe("active","{}",2s,{});
            for(int phase=0;phase<2;++phase){
                std::stop_source cancel;
                auto short_job=stalled.subscribe("queued","{}",60ms,{});
                auto reader=stalled.next(2s,cancel.get_token());cancel.request_stop();
                check(short_job&&short_job->wait_for(200ms)==std::future_status::ready&&
                      reader&&reader->wait_for(50ms)==std::future_status::ready,"queued deadlines independent of wire");
                auto timed_out=result(std::move(short_job)),stopped=result(std::move(reader));
                check(!timed_out&&timed_out.error().kind==c::FailureKind::timeout&&!stopped&&
                      stopped.error().kind==c::FailureKind::canceled,"independent queue cancellation");
                if(!phase)std::this_thread::sleep_for(400ms);
            }
            stalled.stop();(void)result(std::move(active));check(delayed.subscribes==1,"expired requests never sent");
        }
        auto wait=limited.next(2s,{});auto full=limited.next(2s,{});check(wait&&!full&&full.error().kind==c::FailureKind::overloaded,"bounded pending next");limited.stop();(void)result(std::move(wait));
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
    return failures?1:0;
}
