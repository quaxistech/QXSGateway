#include <quaxis/gateway/websocket.hpp>
#include "exchanges/registry.hpp"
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
    template<class Predicate> void until(Predicate predicate,const char* why){const auto end=ex::Clock::now()+8s;
        do{if(predicate())return;std::this_thread::sleep_for(10ms);}while(ex::Clock::now()<end);throw std::runtime_error(why);}
    class Fake final:public ex::WsTransport {
        std::mutex mutex_;std::condition_variable cv_;bool dirty_=false;
        std::vector<ex::WsTransportEvent> events_;
        std::map<std::uint64_t,std::string> sessions_;
        std::vector<std::pair<std::uint64_t,std::string>> commands_;
        bool defer_rpc_=false;
        std::optional<ex::WsTransportEvent> rpc_reply_;
        void push(ex::WsTransportEvent e){events_.push_back(std::move(e));dirty_=true;cv_.notify_one();}
    public:
        bool connect(std::uint64_t id,const cat::ProtocolProfile& profile)override{
            std::lock_guard lock(mutex_);sessions_.emplace(id,profile.id);push({ex::WsEventKind::opened,id,1});return true;}
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point)override{
            std::lock_guard lock(mutex_);if(!sessions_.contains(id))return false;
            commands_.emplace_back(id,bytes);push({ex::WsEventKind::sent,id,token});
            const auto v=bj::parse(bytes);const auto& obj=v.as_object();
            if(auto* method=obj.if_contains("method");method&&method->as_string()=="time"){
                push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id","unrelated"},{"status",200},{"result",bj::object{{"serverTime",123456}}}})});
                ex::WsTransportEvent reply{ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",obj.at("id")},{"status",200},{"result",bj::object{{"serverTime",123456}}}})};
                if(defer_rpc_)rpc_reply_.emplace(std::move(reply));else push(std::move(reply));return true;}
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",obj.at("id")},{"result",nullptr}})});
            return true;
        }
        void abort(std::uint64_t id)noexcept override{std::lock_guard lock(mutex_);if(sessions_.erase(id))push({ex::WsEventKind::stopped,id,1});}
        ex::WsTransportBatch drain()override{std::lock_guard lock(mutex_);ex::WsTransportBatch b;b.events.swap(events_);dirty_=false;return b;}
        void notify()noexcept override{std::lock_guard lock(mutex_);dirty_=true;cv_.notify_one();}
        void wait_for(std::chrono::milliseconds time)override{std::unique_lock lock(mutex_);cv_.wait_for(lock,time,[this]{return dirty_;});}
        void shutdown()noexcept override{std::lock_guard lock(mutex_);sessions_.clear();}
        std::size_t command_count(std::string_view method){std::lock_guard lock(mutex_);std::size_t n=0;
            for(const auto& [id,bytes]:commands_){(void)id;const auto v=bj::parse(bytes);const auto* m=v.as_object().if_contains("method");if(m&&m->as_string()==method)++n;}return n;}
        std::uint64_t stream_session(){std::lock_guard lock(mutex_);for(const auto& [id,name]:sessions_)if(name=="spot-ws-json")return id;return 0;}
        void snapshot(std::uint64_t id,std::string_view symbol,std::string_view topic){std::lock_guard lock(mutex_);
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"stream",topic},{"data",bj::object{{"u",9007199254740993ULL},{"s",symbol},{"b","1.00000000000000000001"},{"B","2"},{"a","1.2"},{"A","3"}}}})});}
        void defer_rpc(){std::lock_guard lock(mutex_);defer_rpc_=true;}
        bool reply_pending(){std::lock_guard lock(mutex_);return rpc_reply_.has_value();}
        void release_rpc(bool disconnect_before_reply=false){
            std::lock_guard lock(mutex_);check(rpc_reply_.has_value(),"deferred RPC reply");
            if(disconnect_before_reply)push({ex::WsEventKind::disconnected,rpc_reply_->session,1,{},true,false});
            else push(std::move(*rpc_reply_));
            rpc_reply_.reset();defer_rpc_=false;
        }
        void disconnect(std::uint64_t id){std::lock_guard lock(mutex_);push({ex::WsEventKind::disconnected,id,1,{},true,false});}
    };
    void run(const std::filesystem::path& root){auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        ex::WsOptions options;options.enabled_operations={"binance.spot.ws.book-ticker","binance.spot.ws.time"};
        options.max_queue_messages=2;options.unsubscribe_grace=50ms;options.idle_timeout=100ms;options.reconnect_min=30ms;options.reconnect_max=100ms;
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();auto limiter=std::make_shared<ex::RateLimiter>();
        auto engine=ex::WsEngine::create(*snapshot,options,limiter,std::move(fake));check(engine.has_value(),"engine");auto& e=**engine;
        const std::string op="binance.spot.ws.book-ticker",params=R"({"symbol":"BTCUSDT"})";
        check(!e.subscribe("a",op,R"({"symbol":"BTCUSDT","url":"wss://evil.invalid"})"),"reject injected endpoint");
        auto a=e.subscribe("a",op,params),b=e.subscribe("b",op,params),c=e.subscribe("c",op,R"({"symbol":"ETHUSDT"})");
        check(a&&b&&c,"three consumers");check(!e.state("b",*a)&&!e.unsubscribe("b",*a)&&!e.next("b",*a),"principal isolation");
        until([&]{return e.state("a",*a)->state==g::StreamState::syncing&&e.state("c",*c)->state==g::StreamState::syncing;},"ACK without LIVE");
        check(e.statistics().connects==1&&e.statistics().subscribes==2,"one socket, two unique streams");
        auto sid=wire->stream_session();check(sid!=0,"stream session");wire->snapshot(sid,"BTCUSDT","btcusdt@bookTicker");wire->snapshot(sid,"ETHUSDT","ethusdt@bookTicker");
        until([&]{return e.state("a",*a)->queued==1&&e.state("b",*b)->queued==1&&e.state("c",*c)->queued==1;},"fan-out");
        auto pa=e.next("a",*a),pb=e.next("b",*b);check(pa&&pb&&pa->raw==pb->raw&&pa->sequence==pb->sequence&&pa->raw->find("9007199254740993")!=std::string::npos,"shared exact payload");
        check(e.next("c",*c).has_value(),"different topic");
        // Непрерывно читаем a, оставляем b без чтения. Только b overflow.
        for(int n=0;n<3;++n){wire->snapshot(sid,"BTCUSDT","btcusdt@bookTicker");until([&]{return e.state("a",*a)->queued>0;},"fast consumer");check(e.next("a",*a).has_value(),"consume");}
        until([&]{return e.state("b",*b)->terminal;},"slow consumer overflow");
        check(e.state("b",*b)->status==g::Status::resync_required&&!e.state("a",*a)->terminal,"isolated backpressure");
        check(e.unsubscribe("b",*b),"remove slow consumer");check(e.statistics().unsubscribes==0,"another subscriber remains");
        auto epoch=e.state("a",*a)->epoch;wire->disconnect(sid);
        until([&]{return e.state("a",*a)->epoch>epoch&&e.state("a",*a)->state==g::StreamState::syncing&&e.state("c",*c)->state==g::StreamState::syncing;},"reconnect and ACK");
        auto new_sid=wire->stream_session();check(new_sid&&new_sid!=sid,"new session");
        wire->snapshot(sid,"BTCUSDT","btcusdt@bookTicker");std::this_thread::sleep_for(50ms);check(!e.next("a",*a),"old session dropped");
        wire->snapshot(new_sid,"BTCUSDT","btcusdt@bookTicker");wire->snapshot(new_sid,"ETHUSDT","ethusdt@bookTicker");
        until([&]{return e.state("a",*a)->state==g::StreamState::live;},"new snapshot required");
        auto fresh=e.next("a",*a);check(fresh&&fresh->epoch>epoch&&fresh->sequence==1,"epoch and local sequence reset");
        // Детерминированная граница между pending и финальным ответом.
        wire->defer_rpc();
        auto rpc=e.rpc("a","binance.spot.ws.time","{}",ex::Clock::now()+5s);check(rpc.has_value(),"RPC admit");
        until([&]{return wire->reply_pending();},"RPC request sent");
        check(!e.poll_rpc("b",*rpc)&&!e.poll_rpc("a",*a),"RPC handle ownership and type");
        auto pending=e.poll_rpc("a",*rpc);
        check(pending&&!pending->state.terminal&&!pending->packet,"pending observation without packet");
        wire->release_rpc();
        std::optional<ex::WsRpcPoll> completed;
        until([&]{completed=e.poll_rpc("a",*rpc);return completed&&completed->state.terminal;},"atomic RPC response");
        check(completed->packet&&completed->packet->rpc&&completed->packet->status==g::Status::ok&&
            completed->packet->raw&&completed->packet->raw->find("unrelated")==std::string::npos&&completed->state.queued==0,"RPC terminal retains correlated packet");
        auto consumed=e.poll_rpc("a",*rpc);
        check(consumed&&consumed->state.terminal&&!consumed->packet,"RPC delivered exactly once");
        check(e.unsubscribe("a",*rpc)&&!e.poll_rpc("a",*rpc),"RPC handle removed");
        // Отключение до ответа не создаёт ложного успеха.
        wire->defer_rpc();
        auto lost=e.rpc("a","binance.spot.ws.time","{}",ex::Clock::now()+5s);check(lost.has_value(),"lost RPC admit");
        until([&]{return wire->reply_pending();},"lost RPC request sent");
        wire->release_rpc(true);
        std::optional<ex::WsRpcPoll> failed;
        until([&]{failed=e.poll_rpc("a",*lost);return failed&&failed->state.terminal;},"RPC disconnected");
        check(!failed->packet&&failed->state.status!=g::Status::ok,"no invented response after disconnect");
        check(e.unsubscribe("a",*lost)&&e.unsubscribe("a",*a)&&e.unsubscribe("c",*c),"remove consumers");
        until([&]{return e.statistics().sessions==0;},"unsubscribe ACK and idle close");
        check(e.statistics().unsubscribes==2&&wire->command_count("SUBSCRIBE")==4&&wire->command_count("UNSUBSCRIBE")==2,"wire accounting");
        e.shutdown();check(e.statistics().queued_bytes==0&&e.statistics().sessions==0,"drained");
    }
}
int main(int argc,char** argv){try{check(argc==2,"exchanges directory");run(argv[1]);std::cout<<"WS engine tests passed\n";return EXIT_SUCCESS;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
