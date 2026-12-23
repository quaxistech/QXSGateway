#include <quaxis/gateway/websocket.hpp>
#include <atomic>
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
        bool late_batch_=false;
        std::optional<ex::WsTransportEvent> inverse_ack_;
        bool defer_linear_trade_ack_=false;
        std::optional<ex::WsTransportEvent> linear_trade_ack_;
        bool defer_linear_book50_ack_=false;
        std::optional<ex::WsTransportEvent> linear_book50_ack_;
        bool defer_linear_book50_unsub_ack_=false;
        std::optional<ex::WsTransportEvent> linear_book50_unsub_ack_;
        bool defer_spot_unsub_ack_=false;
        std::optional<ex::WsTransportEvent> spot_unsub_ack_;
        std::uint64_t delayed_stop_=0;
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
            if(auto* op=obj.if_contains("op");op&&obj.contains("req_id")){
                if(sessions_.at(id)=="v5-ws-inverse"&&*op=="subscribe"){
                    push({ex::WsEventKind::message,id,1,R"({"topic":"tickers.BTCUSD","type":"snapshot","cs":42,"data":{"symbol":"BTCUSD","lastPrice":"1"}})"});
                    push({ex::WsEventKind::message,id,1,R"({"topic":"tickers.BTCUSD","type":"delta","cs":45,"data":{"symbol":"BTCUSD","lastPrice":"2"}})"});
                    inverse_ack_=ex::WsTransportEvent{ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"req_id",obj.at("req_id")},{"op",*op},{"success",true}})};
                    return true;
                }
                if(defer_linear_trade_ack_&&sessions_.at(id)=="v5-ws-linear"&&*op=="subscribe"){
                    const auto args=obj.if_contains("args");
                    if(args&&args->is_array()&&!args->as_array().empty()&&
                       args->as_array().front().is_string()&&
                       std::string_view(args->as_array().front().as_string()).starts_with("publicTrade.")){
                        linear_trade_ack_=ex::WsTransportEvent{ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"req_id",obj.at("req_id")},{"op",*op},{"success",true}})};
                        return true;
                    }
                }
                if(defer_linear_book50_ack_&&sessions_.at(id)=="v5-ws-linear"&&*op=="subscribe"){
                    const auto args=obj.if_contains("args");
                    if(args&&args->is_array()&&!args->as_array().empty()&&
                       args->as_array().front().is_string()&&
                       std::string_view(args->as_array().front().as_string()).starts_with("orderbook.50.")){
                        linear_book50_ack_=ex::WsTransportEvent{ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"req_id",obj.at("req_id")},{"op",*op},{"success",true}})};
                        return true;
                    }
                }
                if(defer_linear_book50_unsub_ack_&&sessions_.at(id)=="v5-ws-linear"&&*op=="unsubscribe"){
                    const auto args=obj.if_contains("args");
                    if(args&&args->is_array()&&!args->as_array().empty()&&
                       args->as_array().front().is_string()&&
                       std::string_view(args->as_array().front().as_string()).starts_with("orderbook.50.")){
                        linear_book50_unsub_ack_=ex::WsTransportEvent{ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"req_id",obj.at("req_id")},{"op",*op},{"success",true}})};
                        return true;
                    }
                }
                if(defer_spot_unsub_ack_&&sessions_.at(id)=="v5-ws-spot"&&*op=="unsubscribe"){
                    spot_unsub_ack_=ex::WsTransportEvent{ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"req_id",obj.at("req_id")},{"op",*op},{"success",true}})};
                    return true;
                }
                push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"req_id",obj.at("req_id")},{"op",*op},{"success",true}})});
                return true;}
            if(obj.contains("channel")&&obj.contains("event")&&obj.contains("id")){
                push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",obj.at("id")},{"channel",obj.at("channel")},{"event",obj.at("event")},{"error",nullptr},{"result",bj::object{{"status","success"}}}})});
                return true;}
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",obj.at("id")},{"result",nullptr}})});
            return true;
        }
        void abort(std::uint64_t id)noexcept override{std::lock_guard lock(mutex_);if(sessions_.erase(id)&&delayed_stop_!=id)push({ex::WsEventKind::stopped,id,1});}
        void delay_stop(std::uint64_t id){std::lock_guard lock(mutex_);delayed_stop_=id;}
        void finish_stop(){std::lock_guard lock(mutex_);push({ex::WsEventKind::stopped,delayed_stop_,1});delayed_stop_=0;}
        ex::WsTransportBatch drain()override{
            std::lock_guard lock(mutex_);
            if(late_batch_){late_batch_=false;std::this_thread::sleep_for(400ms);}
            ex::WsTransportBatch b;b.events.swap(events_);dirty_=false;return b;
        }
        void notify()noexcept override{std::lock_guard lock(mutex_);dirty_=true;cv_.notify_one();}
        void wait_for(std::chrono::milliseconds time)override{std::unique_lock lock(mutex_);cv_.wait_for(lock,time,[this]{return dirty_;});}
        void shutdown()noexcept override{std::lock_guard lock(mutex_);sessions_.clear();}
        std::size_t command_count(std::string_view method){std::lock_guard lock(mutex_);std::size_t n=0;
            for(const auto& [id,bytes]:commands_){(void)id;const auto v=bj::parse(bytes);const auto* m=v.as_object().if_contains("method");if(m&&m->as_string()==method)++n;}return n;}
        std::size_t session_count(std::string_view profile){std::lock_guard lock(mutex_);std::size_t n=0;
            for(const auto& [id,name]:sessions_){(void)id;if(name==profile)++n;}return n;}
        std::uint64_t stream_session(){std::lock_guard lock(mutex_);for(const auto& [id,name]:sessions_)if(name=="spot-ws-json")return id;return 0;}
        void snapshot(std::uint64_t id,std::string_view symbol,std::string_view topic){std::lock_guard lock(mutex_);
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"stream",topic},{"data",bj::object{{"u",9007199254740993ULL},{"s",symbol},{"b","1.00000000000000000001"},{"B","2"},{"a","1.2"},{"A","3"}}}})});}
        void defer_rpc(){std::lock_guard lock(mutex_);defer_rpc_=true;}
        bool reply_pending(){std::lock_guard lock(mutex_);return rpc_reply_.has_value();}
        void release_rpc(bool disconnect_before_reply=false,bool late=false){
            std::lock_guard lock(mutex_);check(rpc_reply_.has_value(),"deferred RPC reply");
            late_batch_=late;
            if(disconnect_before_reply)push({ex::WsEventKind::disconnected,rpc_reply_->session,1,{},true,false});
            else push(std::move(*rpc_reply_));
            rpc_reply_.reset();defer_rpc_=false;
        }
        void disconnect(std::uint64_t id){std::lock_guard lock(mutex_);push({ex::WsEventKind::disconnected,id,1,{},true,false});}
        void confirm_inverse(){
            std::lock_guard lock(mutex_);
            push(std::move(inverse_ack_.value()));inverse_ack_.reset();
        }
        void ticker(std::string_view type,int cs){
            std::lock_guard lock(mutex_);
            for(const auto& [id,name]:sessions_)if(name=="v5-ws-linear"){
                bj::object msg{{"topic","tickers.BTCUSDT"},{"type",type},{"cs",cs},
                               {"data",bj::object{{"symbol","BTCUSDT"},{"lastPrice","1.23"}}}};
                push({ex::WsEventKind::message,id,1,bj::serialize(msg)});
            }
        }
        std::string book(std::string depth,std::string type,int u,int seq){
            std::lock_guard lock(mutex_);
            const auto raw=bj::serialize(bj::object{{"topic","orderbook."+depth+".BTCUSDT"},
                {"type",type},{"ts",123},{"data",bj::object{{"s","BTCUSDT"},{"u",u},{"seq",seq},
                    {"a",bj::array{bj::array{"2","1"}}},{"b",bj::array{bj::array{"1","1"}}}}}});
            for(const auto& [id,name]:sessions_)if(name=="v5-ws-linear")
                push({ex::WsEventKind::message,id,1,raw});
            return raw;
        }
        void defer_linear_trade_ack(bool enabled){std::lock_guard lock(mutex_);defer_linear_trade_ack_=enabled;}
        void confirm_linear_trade(){
            std::lock_guard lock(mutex_);
            if(linear_trade_ack_){push(std::move(*linear_trade_ack_));linear_trade_ack_.reset();}
        }
        void defer_linear_book50_ack(bool enabled){std::lock_guard lock(mutex_);defer_linear_book50_ack_=enabled;}
        void confirm_linear_book50(){
            std::lock_guard lock(mutex_);
            if(linear_book50_ack_){push(std::move(*linear_book50_ack_));linear_book50_ack_.reset();}
        }
        void defer_linear_book50_unsub_ack(bool enabled){std::lock_guard lock(mutex_);defer_linear_book50_unsub_ack_=enabled;}
        void confirm_linear_book50_unsub(){
            std::lock_guard lock(mutex_);
            if(linear_book50_unsub_ack_){push(std::move(*linear_book50_unsub_ack_));linear_book50_unsub_ack_.reset();}
        }
        void linear_trade(int idx){
            std::lock_guard lock(mutex_);
            for(const auto& [id,name]:sessions_)if(name=="v5-ws-linear"){
                const auto msg=bj::serialize(bj::object{{"topic","publicTrade.BTCUSDT"},{"type","snapshot"},{"ts",123+idx},
                    {"data",bj::array{bj::object{{"T",123+idx},{"s","BTCUSDT"},{"S","Buy"},{"v","0.1"},{"p","100"},
                        {"i","t-"+std::to_string(idx)},{"BT",false}}}}});
                push({ex::WsEventKind::message,id,1,msg});
            }
        }
        void defer_spot_unsub_ack(bool enabled){std::lock_guard lock(mutex_);defer_spot_unsub_ack_=enabled;}
        bool spot_unsub_pending(){std::lock_guard lock(mutex_);return spot_unsub_ack_.has_value();}
        void confirm_spot_unsub(){
            std::lock_guard lock(mutex_);
            if(spot_unsub_ack_){push(std::move(*spot_unsub_ack_));spot_unsub_ack_.reset();}
        }
        void spot_ticker(){
            std::lock_guard lock(mutex_);
            for(const auto& [id,name]:sessions_)if(name=="v5-ws-spot"){
                push({ex::WsEventKind::message,id,1,R"({"topic":"tickers.BTCUSDT","type":"snapshot","cs":1,"data":{"symbol":"BTCUSDT","lastPrice":"1.23"}})"});
            }
        }
        void reject_bybit(){
            std::lock_guard lock(mutex_);
            for(const auto& [id,name]:sessions_)if(name=="v5-ws-spot"){
                ex::WsTransportEvent event{ex::WsEventKind::disconnected,id,1,{},true,false};
                event.stage=ex::WsTransportStage::upgrade;
                event.http_status=403;
                push(std::move(event));
            }
        }
    };
    void run(const std::filesystem::path& root){auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        ex::WsOptions options;options.enabled_operations={"binance.spot.ws.book-ticker","binance.spot.ws.time"};
        options.snapshot_timeout=500ms;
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
        until([&]{return e.state("a",*a)->state==g::StreamState::stale;},"freshness timeout");
        auto late=e.subscribe("late",op,params);
        check(late&&e.state("late",*late)->state==g::StreamState::stale&&
              e.statistics().subscribes==2,"late subscriber inherits stale ACK");
        check(e.unsubscribe("late",*late)&&e.state("a",*a)->queued==1,"stale retains unread packet");
        auto pa=e.next("a",*a),pb=e.next("b",*b);check(pa&&pb&&pa->raw==pb->raw&&pa->sequence==pb->sequence&&pa->raw->find("9007199254740993")!=std::string::npos,"shared exact payload");
        check(e.next("c",*c).has_value(),"different topic");
        // Непрерывно читаем a, оставляем b без чтения. Только b overflow.
        for(int n=0;n<3;++n){wire->snapshot(sid,"BTCUSDT","btcusdt@bookTicker");until([&]{return e.state("a",*a)->queued>0;},"fast consumer");check(e.next("a",*a).has_value(),"consume");}
        until([&]{return e.state("b",*b)->terminal;},"slow consumer overflow");
        check(e.state("b",*b)->status==g::Status::resync_required&&!e.state("a",*a)->terminal,"isolated backpressure");
        check(e.unsubscribe("b",*b),"remove slow consumer");check(e.statistics().unsubscribes==0,"another subscriber remains");
        auto epoch=e.state("a",*a)->epoch;wire->delay_stop(sid);wire->disconnect(sid);
        until([&]{return e.state("a",*a)->state==g::StreamState::reconnecting;},"disconnect before stopped");
        ex::WsProfiles profiles;
        const auto draining=e.statistics(profiles);
        check(draining.sessions==1&&profiles.size()==1&&!profiles.begin()->second.live&&
              !profiles.begin()->second.open,"draining sessions are not live");
        wire->finish_stop();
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
        wire->defer_rpc();
        auto late_rpc=e.rpc("a","binance.spot.ws.time","{}",ex::Clock::now()+300ms);
        check(late_rpc.has_value(),"late RPC admission");
        until([&]{return wire->reply_pending();},"late RPC sent");
        wire->release_rpc(false,true);
        until([&]{completed=e.poll_rpc("a",*late_rpc);return completed&&completed->state.terminal;},"late batch");
        check(!completed->packet&&completed->state.status==g::Status::timeout&&
              e.unsubscribe("a",*late_rpc),"late RPC cannot publish success");
        // Отключение до ответа не создаёт ложного успеха.
        wire->defer_rpc();
        auto lost=e.rpc("a","binance.spot.ws.time","{}",ex::Clock::now()+5s);check(lost.has_value(),"lost RPC admit");
        until([&]{return wire->reply_pending();},"lost RPC request sent");
        wire->release_rpc(true);
        std::optional<ex::WsRpcPoll> failed;
        until([&]{failed=e.poll_rpc("a",*lost);return failed&&failed->state.terminal;},"RPC disconnected");
        check(!failed->packet&&failed->state.status!=g::Status::ok,"no invented response after disconnect");
        check(e.unsubscribe("a",*lost)&&e.unsubscribe("a",*a)&&e.unsubscribe("c",*c),"remove consumers");
        until([&]{return e.statistics().unsubscribe_acks==2;},"last unsubscribe confirmed");
        auto reused=e.subscribe("again",op,params);
        check(reused.has_value(),"reuse idle connection");
        until([&]{return e.state("again",*reused)->state==g::StreamState::syncing;},"new ACK on idle session");
        check(wire->stream_session()==new_sid&&e.unsubscribe("again",*reused),"idle starts after last unsubscribe");
        until([&]{return e.statistics().sessions==0;},"unsubscribe ACK and idle close");
        check(e.statistics().unsubscribes==3&&wire->command_count("SUBSCRIBE")==5&&wire->command_count("UNSUBSCRIBE")==3,"wire accounting");
        e.shutdown();check(e.statistics().queued_bytes==0&&e.statistics().sessions==0,"drained");
    }
    class BookTransport final:public ex::Transport {
    public:
        std::atomic<unsigned> calls{0};
        std::atomic<bool> fail_next{false};
        int first_update=9;
        std::string large_book_pad;
        std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& request,
            ex::Clock::time_point,std::stop_token,Completion done)override{
            check(request.identity.id=="bybit.v5.market.full-ob","trusted full book route");
            if(fail_next.exchange(false)){
                done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::not_sent,{},false}));
                return {};
            }
            const auto update=++calls==1?first_update:10;
            done(ex::WireResponse{200,{},R"({"retCode":0,"retMsg":"OK","result":{"s":"BTCUSDT","a":[["2","1"]],"b":[],"ts":1,"seq":20,"cts":1,"u":)"+
                std::to_string(update)+R"(},"retExtInfo":{"pad":")"+large_book_pad+R"("},"time":1})",{}});
            return {};
        }
        void request_stop()noexcept override{}
    };
    void test_books(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();
        cat::MultiStore store(std::move(registry.value()));auto snapshot=store.initialize(root).value();
        auto limiter=std::make_shared<ex::RateLimiter>();
        ex::HttpOptions rest;rest.max_timeout=10s;rest.enabled_operations={"bybit.v5.market.full-ob"};
        auto http=std::make_unique<BookTransport>();auto* upstream=http.get();
        ex::WsOptions options;options.unsubscribe_grace=0ms;
        options.snapshot_engine=ex::HttpEngine::create(snapshot,rest,limiter,std::move(http)).value();
        constexpr auto full="bybit.linear.ws.orderbook-full",deep="bybit.linear.ws.orderbook-50";
        options.enabled_operations={full,deep};
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();
        auto engine=ex::WsEngine::create(snapshot,options,limiter,std::move(fake)).value();
        auto& e=*engine;
        constexpr auto params=R"({"symbol":"BTCUSDT"})";
        const auto id=e.subscribe("a",full,params).value();
        until([&]{return e.state("a",id)->state==g::StreamState::syncing;},"full ACK");
        wire->book("full","delta",10,20);
        const auto later=wire->book("full","delta",11,24);
        until([&]{return e.state("a",id)->queued==2;},"exact REST boundary and buffered delta");
        const auto base=e.next("a",id),delta=e.next("a",id);
        check(upstream->calls==2&&base&&base->rest_snapshot&&base->raw->contains("\"u\":10")&&
              delta&&!delta->rest_snapshot&&*delta->raw==later,"retry conflicting u, no duplicate boundary");
        wire->book("full","delta",13,19);
        until([&]{return e.state("a",id)->epoch>base->epoch;},"full gap restarts bootstrap");
        check(!e.next("a",id)&&e.unsubscribe("a",id),"gap never delivered");
        const auto sub=e.subscribe("a",deep,params).value();
        until([&]{return e.state("a",sub)->state==g::StreamState::syncing;},"book ACK");
        wire->book("50","snapshot",18,80);
        wire->book("50","delta",23,90);
        wire->book("50","snapshot",1,5);
        wire->book("50","delta",4,10);
        until([&]{return e.state("a",sub)->queued==4;},"replacement snapshot and non-adjacent counters");
        const auto epoch=e.state("a",sub)->epoch;
        wire->book("50","delta",3,11);
        until([&]{return e.state("a",sub)->epoch>epoch;},"regressing u invalidates epoch");
        check(!e.next("a",sub)&&!e.statistics().queued_bytes,"discard previous generation");
        e.shutdown();
    }
    void test_ticker(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        ex::WsOptions options;options.enabled_operations={"bybit.linear.ws.ticker","bybit.inverse.ws.ticker","bybit.spot.ws.kline"};
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();
        auto engine=ex::WsEngine::create(*snapshot,options,std::make_shared<ex::RateLimiter>(),std::move(fake));
        check(engine.has_value(),"Bybit engine");auto& e=**engine;
        const auto id=e.subscribe("a","bybit.linear.ws.ticker",R"({"symbol":"BTCUSDT"})");
        check(id&&e.subscribe("a","bybit.spot.ws.kline",R"({"symbol":"BTCUSDT","interval":"5"})"),"event and delta admission");
        until([&]{return e.state("a",*id)->state==g::StreamState::syncing;},"linear ticker ACK");
        wire->ticker("delta",9);
        until([&]{return e.state("a",*id)->epoch>1&&e.state("a",*id)->state==g::StreamState::syncing;},"delta before snapshot resync");
        check(!e.next("a",*id),"no unbased delta");
        wire->ticker("snapshot",10);wire->ticker("delta",14);
        until([&]{return e.statistics().fanout==2;},"cross sequence may skip");
        const auto epoch=e.state("a",*id)->epoch;
        check(!e.next_in_epoch("a",*id,epoch-1),"stale service observation cannot consume new data");
        const auto first=e.next_in_epoch("a",*id,epoch);
        check(first&&first->sequence==1&&first->raw->contains("snapshot"),"new baseline retained");
        wire->ticker("delta",13);
        until([&]{return e.state("a",*id)->epoch>epoch;},"regression forces new epoch");
        check(!e.next("a",*id),"old queued data cleared");
        auto inverse=e.subscribe("b","bybit.inverse.ws.ticker",R"({"symbol":"BTCUSD"})");
        check(inverse.has_value(),"inverse subscription");
        until([&]{return e.statistics().queued_bytes>0;},"early ticker buffered");
        check(!e.next("b",*inverse),"no data before ACK");
        wire->confirm_inverse();
        until([&]{return e.statistics().fanout==4;},"pre-ACK ticker released");
        auto base=e.next("b",*inverse),delta=e.next("b",*inverse);
        check(base&&delta&&base->sequence==1&&delta->sequence==2&&
              base->raw->contains("snapshot")&&delta->raw->contains("delta")&&
              !e.statistics().queued_bytes,"ordered baseline and delta");
        e.shutdown();
    }
    void test_selective_ban(const std::filesystem::path& root,bool from_ws){
        auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog");
        ex::WsOptions options;options.enabled_operations={"bybit.spot.ws.ticker","gate.spot.ws.ticker"};
        options.unsubscribe_grace=50ms;options.idle_timeout=100ms;options.reconnect_min=30ms;options.reconnect_max=100ms;
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();auto limiter=std::make_shared<ex::RateLimiter>();
        auto engine=ex::WsEngine::create(*snapshot,options,limiter,std::move(fake));check(engine.has_value(),"ban engine");auto& e=**engine;
        auto bybit=e.subscribe("a","bybit.spot.ws.ticker",R"({"symbol":"BTCUSDT"})");
        auto gate=e.subscribe("a","gate.spot.ws.ticker",R"({"symbol":"BTC_USDT"})");
        check(bybit&&gate,"dual exchange subscriptions");
        until([&]{return e.state("a",*bybit)->state==g::StreamState::syncing&&e.state("a",*gate)->state==g::StreamState::syncing;},"both sessions active");
        check(wire->session_count("v5-ws-spot")==1&&wire->session_count("v4-spot-ws-public")==1,"both sockets open");
        const ex::QuotaContext bybit_domain{"bybit","live",options.egress,{},{},{},{}};
        if(from_ws)wire->reject_bybit();
        else check(limiter->ban_live(bybit_domain,ex::Clock::now()+30s).has_value(),"publish Bybit hard IP ban");
        until([&]{return wire->session_count("v5-ws-spot")==0&&e.state("a",*bybit)->state==g::StreamState::rate_limited;},"Bybit session torn down selectively");
        const auto ban=limiter->banned_until_live(bybit_domain);
        check(ban&&*ban&&e.state("a",*bybit)->status==g::Status::rate_limited,"ban published with rate-limited status");
        check(wire->session_count("v4-spot-ws-public")==1&&e.state("a",*gate)->state==g::StreamState::syncing,"Gate session untouched by Bybit ban");
        std::this_thread::sleep_for(120ms);
        check(wire->session_count("v5-ws-spot")==0&&e.statistics().connects==2,"no reconnect storm during active ban");
        e.shutdown();check(e.statistics().sessions==0,"ban test drained");
    }
    void test_channel_isolation(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();
        cat::MultiStore store(std::move(registry.value()));auto snapshot=store.initialize(root).value();
        auto limiter=std::make_shared<ex::RateLimiter>();
        ex::HttpOptions rest;rest.max_timeout=10s;rest.enabled_operations={"bybit.v5.market.full-ob"};
        auto http=std::make_unique<BookTransport>();auto* upstream=http.get();
        ex::WsOptions options;options.unsubscribe_grace=0ms;options.max_queue_messages=2;
        options.snapshot_engine=ex::HttpEngine::create(snapshot,rest,limiter,std::move(http)).value();
        constexpr auto ticker="bybit.linear.ws.ticker",full="bybit.linear.ws.orderbook-full",
                       trades="bybit.linear.ws.public-trade";
        options.enabled_operations={ticker,full,trades};
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();
        auto engine=ex::WsEngine::create(snapshot,options,limiter,std::move(fake)).value();
        auto& e=*engine;
        constexpr auto params=R"({"symbol":"BTCUSDT"})";
        const auto healthy=e.subscribe("a",ticker,params).value();
        until([&]{return e.state("a",healthy)->state==g::StreamState::syncing;},"healthy ticker ACK");
        wire->ticker("snapshot",1);
        until([&]{return e.state("a",healthy)->state==g::StreamState::live;},"healthy ticker live");
        const auto healthy_epoch=e.state("a",healthy)->epoch;
        // 1. REST bootstrap failure isolates full-ob without closing healthy ticker.
        upstream->fail_next=true;
        const auto bad_book=e.subscribe("a",full,params).value();
        until([&]{return e.state("a",bad_book)->state==g::StreamState::syncing;},"bad book ACK");
        wire->book("full","delta",10,20);
        until([&]{return e.state("a",bad_book)->terminal;},"bad book isolated terminally");
        check(e.state("a",healthy)->state==g::StreamState::live&&e.state("a",healthy)->epoch==healthy_epoch&&
              wire->session_count("v5-ws-linear")==1,"sibling ticker stays live after full-ob REST failure");
        check(e.unsubscribe("a",bad_book),"cleanup failed book");
        // 2. Pre-ACK burst > max_queue_messages isolates public-trade without closing session.
        wire->defer_linear_trade_ack(true);
        const auto burst=e.subscribe("a",trades,params).value();
        until([&]{return e.statistics().subscribes>=3;},"trade subscribe sent");
        wire->linear_trade(1);wire->linear_trade(2);wire->linear_trade(3);
        until([&]{return e.state("a",burst)->terminal&&e.state("a",burst)->status==g::Status::resync_required;},
              "pre-ACK burst terminates only trade channel");
        // 3. Re-subscribing to a retiring channel must not send duplicate SUBSCRIBE
        // before UNSUBSCRIBE/ACK of the retiring channel completes.
        const auto subs_before_retry=e.statistics().subscribes;
        const auto rejoined=e.subscribe("a",trades,params).value();
        wire->defer_linear_trade_ack(false);
        wire->confirm_linear_trade();
        until([&]{return e.state("a",rejoined)->state==g::StreamState::syncing;},"rejoined trade waits for retire and reaches syncing");
        check(e.statistics().unsubscribes>=1&&e.statistics().subscribes>=subs_before_retry+1,"unsubscribed before resubscribe");
        check(e.state("a",healthy)->state==g::StreamState::live&&e.state("a",healthy)->epoch==healthy_epoch&&
              wire->session_count("v5-ws-linear")==1,"sibling ticker stays live after pre-ACK burst and rejoin");
        check(e.unsubscribe("a",burst)&&e.unsubscribe("a",rejoined),"cleanup burst and rejoined trade");
        // 4. 3rd orderbook.full channel behind global 2-bootstrap limit isolates on
        // snapshot_timeout without closing the healthy sibling ticker.
        {
            ex::WsOptions fast=options;fast.snapshot_timeout=250ms;
            auto fake2=std::make_unique<Fake>();auto* w2=fake2.get();
            auto lim2=std::make_shared<ex::RateLimiter>();
            ex::HttpOptions rest2;rest2.max_timeout=10s;rest2.enabled_operations={"bybit.v5.market.full-ob"};
            auto http2=std::make_unique<BookTransport>();
            fast.snapshot_engine=ex::HttpEngine::create(snapshot,rest2,lim2,std::move(http2)).value();
            auto eng2=ex::WsEngine::create(snapshot,fast,lim2,std::move(fake2)).value();
            auto& e2=*eng2;
            const auto t2=e2.subscribe("a",ticker,params).value();
            until([&]{return e2.state("a",t2)->state==g::StreamState::syncing;},"t2 ACK");
            w2->ticker("snapshot",1);
            until([&]{return e2.state("a",t2)->state==g::StreamState::live;},"t2 live");
            const auto t2_epoch=e2.state("a",t2)->epoch;
            const auto b1=e2.subscribe("a",full,R"({"symbol":"BTCUSDT"})").value();
            const auto b2=e2.subscribe("a",full,R"({"symbol":"ETHUSDT"})").value();
            const auto b3=e2.subscribe("a",full,R"({"symbol":"SOLUSDT"})").value();
            int seq=1;
            const auto deadline=std::chrono::steady_clock::now()+5s;
            while(!(e2.state("a",b1)->terminal&&e2.state("a",b2)->terminal&&e2.state("a",b3)->terminal)){
                if(std::chrono::steady_clock::now()>=deadline)
                    throw std::runtime_error("stalled full-ob channels isolate on snapshot_timeout");
                while(e2.next("a",t2).has_value()){}
                w2->ticker("delta",++seq);
                std::this_thread::sleep_for(50ms);
            }
            while(e2.next("a",t2).has_value()){}
            w2->ticker("delta",++seq);
            until([&]{return e2.state("a",t2)->state==g::StreamState::live;},"t2 stays live on same epoch");
            check(!e2.state("a",t2)->terminal&&e2.state("a",t2)->epoch==t2_epoch&&
                  w2->session_count("v5-ws-linear")==1,
                  "healthy ticker unaffected by full-ob snapshot timeouts");
            e2.shutdown();
        }
        // Verify queued_bytes drains cleanly back to zero before shutdown.
        while(e.next("a",healthy).has_value()){}
        until([&]{return e.statistics().queued_bytes==0;},"drain check");
        e.shutdown();
        check(e.statistics().queued_bytes==0,"zero queued_bytes after isolation shutdown");
    }
    void test_pending_unsubscribe_resets_book_baseline(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();
        cat::MultiStore store(std::move(registry.value()));auto snapshot=store.initialize(root).value();
        constexpr auto ticker="bybit.linear.ws.ticker",deep="bybit.linear.ws.orderbook-50";
        constexpr auto params=R"({"symbol":"BTCUSDT"})";
        ex::WsOptions options;options.unsubscribe_grace=2s;options.enabled_operations={ticker,deep};
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();
        auto engine=ex::WsEngine::create(snapshot,options,std::make_shared<ex::RateLimiter>(),std::move(fake)).value();
        auto& e=*engine;
        const auto t=e.subscribe("a",ticker,params).value();
        until([&]{return e.state("a",t)->state==g::StreamState::syncing;},"ticker ACK");
        wire->ticker("snapshot",1);
        until([&]{return e.state("a",t)->state==g::StreamState::live;},"ticker live");
        while(e.next("a",t).has_value()){}
        check(e.statistics().queued_bytes==0,"ticker queue drained before book50 snapshot check");
        const auto t_epoch=e.state("a",t)->epoch;
        wire->defer_linear_book50_ack(true);
        const auto c1=e.subscribe("a",deep,params).value();
        until([&]{return e.statistics().subscribes==2;},"book50 subscribe sent");
        wire->book("50","snapshot",10,100);
        until([&]{return e.statistics().queued_bytes>0;},"pre-ACK book50 snapshot buffered");
        check(e.unsubscribe("a",c1),"c1 unsubscribes while pending");
        const auto c2=e.subscribe("a",deep,params).value();
        wire->book("50","delta",11,101);
        wire->defer_linear_book50_ack(false);
        wire->confirm_linear_book50();
        // Retiring the poisoned pending channel forces unsubscribe + fresh subscribe for c2.
        until([&]{return e.statistics().unsubscribes>=1&&e.statistics().subscribes>=3&&
                         e.state("a",c2)->state==g::StreamState::syncing;},
              "c2 gets fresh subscription after retiring pre-ACK baseline");
        std::this_thread::sleep_for(60ms);
        check(!e.next("a",c2)&&e.state("a",c2)->state==g::StreamState::syncing&&
              e.state("a",t)->state==g::StreamState::live&&e.state("a",t)->epoch==t_epoch&&
              wire->session_count("v5-ws-linear")==1&&
              e.operation_statistics().at(deep).snapshots==0,
              "bare delta after pending unsubscribe never delivered and sibling ticker stays live");
        wire->defer_linear_book50_unsub_ack(true);
        wire->book("50","delta",12,102);
        until([&]{return e.state("a",c2)->state==g::StreamState::resync_required;},"c2 enters resync_required on bare delta");
        const auto c3=e.subscribe("a",deep,params).value();
        const auto c3_state=e.state("a",c3);
        // Either still syncing+resync_required or already transitioned to
        // removing (connecting); never falsely syncing/live with Status::ok.
        check(c3_state&&(c3_state->state==g::StreamState::resync_required||
              c3_state->state==g::StreamState::connecting),
              "joining channel with pending resync never reports syncing/live");
        check(!e.next("a",c2)&&!e.next("a",c3),"no bare delta delivered during resync");
        wire->defer_linear_book50_unsub_ack(false);
        wire->confirm_linear_book50_unsub();
        until([&]{return e.state("a",c2)->state==g::StreamState::syncing&&
                         e.state("a",c3)->state==g::StreamState::syncing;},"both resync cleanly");
        wire->book("50","snapshot",20,200);
        until([&]{return e.state("a",c2)->state==g::StreamState::live&&
                         e.state("a",c3)->state==g::StreamState::live;},"fresh snapshot promotes both");
        const auto s2=e.next("a",c2),s3=e.next("a",c3);
        check(s2&&s3&&s2->raw->contains("\"snapshot\"")&&s3->raw->contains("\"snapshot\"")&&
              e.operation_statistics().at(deep).snapshots==1,"fresh snapshot delivered cleanly");
        e.shutdown();
    }
    void test_full_book_tail_budget(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();
        cat::MultiStore store(std::move(registry.value()));auto snapshot=store.initialize(root).value();
        constexpr auto ticker="bybit.linear.ws.ticker",full="bybit.linear.ws.orderbook-full";
        constexpr auto params=R"({"symbol":"BTCUSDT"})";
        // Case 1: snapshot (fits alone) + post-boundary deltas > max_queue_bytes.
        {
            auto limiter=std::make_shared<ex::RateLimiter>();
            ex::HttpOptions rest;rest.max_timeout=10s;rest.enabled_operations={"bybit.v5.market.full-ob"};
            auto http=std::make_unique<BookTransport>();
            http->large_book_pad.assign(1600,'x'); // ~1720 bytes < 2048 max_queue_bytes
            ex::WsOptions options;options.unsubscribe_grace=0ms;
            options.max_queue_bytes=2048;options.max_message_bytes=2048;options.max_queue_messages=16;
            options.snapshot_engine=ex::HttpEngine::create(snapshot,rest,limiter,std::move(http)).value();
            options.enabled_operations={ticker,full};
            auto fake=std::make_unique<Fake>();auto* wire=fake.get();
            auto eng=ex::WsEngine::create(snapshot,options,limiter,std::move(fake)).value();
            auto& e=*eng;
            const auto t=e.subscribe("a",ticker,params).value();
            until([&]{return e.state("a",t)->state==g::StreamState::syncing;},"ticker ACK");
            wire->ticker("snapshot",1);
            until([&]{return e.state("a",t)->state==g::StreamState::live;},"ticker live");
            const auto t_epoch=e.state("a",t)->epoch;
            const auto b=e.subscribe("a",full,params).value();
            until([&]{return e.state("a",b)->state==g::StreamState::syncing;},"full ACK");
            // 4 deltas (~110B each -> ~440B tail). 1720 + 330 > 2048.
            wire->book("full","delta",10,20);
            wire->book("full","delta",11,21);
            wire->book("full","delta",12,22);
            wire->book("full","delta",13,23);
            until([&]{return e.state("a",b)->terminal;},"full-ob isolated on combined tail budget");
            check(e.state("a",b)->status==g::Status::overloaded&&
                  e.operation_statistics().at(full).snapshots==0&&
                  e.state("a",t)->state==g::StreamState::live&&
                  e.state("a",t)->epoch==t_epoch,
                  "combined snapshot+tail overflow isolates full-ob without false LIVE");
            e.shutdown();
            check(e.statistics().queued_bytes==0,"zero queued_bytes after tail overflow");
        }
        // Case 2: 2 consumers exhaust max_total_queue_bytes on combined snapshot+tail.
        {
            auto limiter=std::make_shared<ex::RateLimiter>();
            ex::HttpOptions rest;rest.max_timeout=10s;rest.enabled_operations={"bybit.v5.market.full-ob"};
            auto http=std::make_unique<BookTransport>();
            http->large_book_pad.assign(1000,'y'); // ~1120 bytes
            ex::WsOptions options;options.unsubscribe_grace=0ms;
            options.max_queue_bytes=2048;options.max_message_bytes=2048;
            options.max_total_queue_bytes=2048;options.max_queue_messages=16;
            options.snapshot_engine=ex::HttpEngine::create(snapshot,rest,limiter,std::move(http)).value();
            options.enabled_operations={full};
            auto fake=std::make_unique<Fake>();auto* wire=fake.get();
            auto eng=ex::WsEngine::create(snapshot,options,limiter,std::move(fake)).value();
            auto& e=*eng;
            const auto b1=e.subscribe("a",full,params).value();
            const auto b2=e.subscribe("b",full,params).value();
            until([&]{return e.state("a",b1)->state==g::StreamState::syncing&&
                             e.state("b",b2)->state==g::StreamState::syncing;},"both full ACK");
            wire->book("full","delta",10,20);
            wire->book("full","delta",11,21);
            until([&]{return e.state("a",b1)->terminal&&e.state("b",b2)->terminal;},"both isolated on total budget");
            check(e.state("a",b1)->status==g::Status::overloaded&&
                  e.state("b",b2)->status==g::Status::overloaded&&
                  e.operation_statistics().at(full).snapshots==0,
                  "multi-consumer total budget overflow avoids partial delivery");
            e.shutdown();
            check(e.statistics().queued_bytes==0,"zero queued_bytes after total overflow");
        }
        // Case 3: equal seq with higher u in REST snapshot waits for next delta instead of discarding snapshot.
        {
            auto limiter=std::make_shared<ex::RateLimiter>();
            ex::HttpOptions rest;rest.max_timeout=10s;rest.enabled_operations={"bybit.v5.market.full-ob"};
            auto http=std::make_unique<BookTransport>();auto* upstream=http.get();
            upstream->first_update=10;
            ex::WsOptions options;options.unsubscribe_grace=0ms;
            options.snapshot_engine=ex::HttpEngine::create(snapshot,rest,limiter,std::move(http)).value();
            options.enabled_operations={full};
            auto fake=std::make_unique<Fake>();auto* wire=fake.get();
            auto eng=ex::WsEngine::create(snapshot,options,limiter,std::move(fake)).value();
            auto& e=*eng;
            const auto b=e.subscribe("a",full,params).value();
            until([&]{return e.state("a",b)->state==g::StreamState::syncing;},"case3 full ACK");
            wire->book("full","delta",9,20);
            until([&]{return upstream->calls==1;},"case3 REST snapshot fetched");
            std::this_thread::sleep_for(60ms);
            wire->book("full","delta",10,20);
            until([&]{return e.state("a",b)->state==g::StreamState::live;},"case3 promoted with single REST call");
            const auto base=e.next("a",b);
            check(upstream->calls==1&&base&&base->rest_snapshot&&base->raw->contains("\"u\":10"),
                  "equal-seq higher-u snapshot retained without refetch");
            e.shutdown();
        }
    }
    void test_rpc_deadline_isolation(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();
        cat::MultiStore store(std::move(registry.value()));auto snapshot=store.initialize(root).value();
        constexpr auto stream_op="binance.spot.ws.book-ticker",rpc_op="binance.spot.ws.time";
        ex::WsOptions options;options.enabled_operations={stream_op,rpc_op};
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();
        auto engine=ex::WsEngine::create(snapshot,options,std::make_shared<ex::RateLimiter>(),std::move(fake)).value();
        auto& e=*engine;
        const auto s=e.subscribe("a",stream_op,R"({"symbol":"BTCUSDT"})").value();
        until([&]{return e.state("a",s)->state==g::StreamState::syncing;},"rpc-iso stream ACK");
        wire->snapshot(wire->stream_session(),"BTCUSDT","btcusdt@bookTicker");
        until([&]{return e.state("a",s)->state==g::StreamState::live;},"rpc-iso stream live");
        const auto s_epoch=e.state("a",s)->epoch;
        wire->defer_rpc();
        const auto r=e.rpc("a",rpc_op,"{}",ex::Clock::now()+30ms).value();
        until([&]{return e.state("a",r)->terminal;},"rpc deadline ends cleanly");
        check(e.state("a",r)->status==g::Status::timeout&&
              e.state("a",s)->state==g::StreamState::live&&
              e.state("a",s)->epoch==s_epoch&&
              wire->session_count("spot-ws-json")==1&&
              e.statistics().reconnects==0,
              "expired RPC ends with timeout without disrupting healthy sibling stream");
        e.shutdown();
    }
    void test_stale_reset_on_resubscribe(const std::filesystem::path& root){
        auto registry=g::exchanges::builtin_registry();
        cat::MultiStore store(std::move(registry.value()));auto snapshot=store.initialize(root).value();
        constexpr auto op="bybit.spot.ws.ticker";
        constexpr auto params=R"({"symbol":"BTCUSDT"})";
        ex::WsOptions options;options.unsubscribe_grace=0ms;options.snapshot_timeout=200ms;
        options.enabled_operations={op};
        auto fake=std::make_unique<Fake>();auto* wire=fake.get();
        auto engine=ex::WsEngine::create(snapshot,options,std::make_shared<ex::RateLimiter>(),std::move(fake)).value();
        auto& e=*engine;
        const auto a=e.subscribe("a",op,params).value();
        until([&]{return e.state("a",a)->state==g::StreamState::syncing;},"spot ticker ACK");
        wire->spot_ticker();
        until([&]{return e.state("a",a)->state==g::StreamState::live;},"spot ticker live");
        until([&]{return e.state("a",a)->state==g::StreamState::stale;},"spot ticker stale");
        wire->defer_spot_unsub_ack(true);
        check(e.unsubscribe("a",a),"unsubscribe A");
        until([&]{return wire->spot_unsub_pending();},"unsubscribe sent and pending ACK");
        const auto b=e.subscribe("a",op,params).value();
        wire->defer_spot_unsub_ack(false);
        wire->confirm_spot_unsub();
        until([&]{return e.state("a",b)->state==g::StreamState::syncing;},"B reaches syncing on new epoch");
        const auto c=e.subscribe("a",op,params).value();
        check(e.state("a",c)->state==g::StreamState::syncing&&
              e.state("a",c)->status==g::Status::ok,
              "C joining fresh syncing epoch must not inherit stale status");
        e.shutdown();
    }
}
int main(int argc,char** argv){try{check(argc==2,"exchanges directory");run(argv[1]);test_books(argv[1]);test_ticker(argv[1]);test_channel_isolation(argv[1]);test_pending_unsubscribe_resets_book_baseline(argv[1]);test_full_book_tail_budget(argv[1]);test_stale_reset_on_resubscribe(argv[1]);test_rpc_deadline_isolation(argv[1]);test_selective_ban(argv[1],false);test_selective_ban(argv[1],true);std::cout<<"WS engine tests passed\n";return EXIT_SUCCESS;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}}
