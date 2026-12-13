#include "stream_worker.hpp"
#include <boost/json.hpp>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace quaxis::gateway::client::detail {
    namespace {
        namespace bj=boost::json;
        using Clock=std::chrono::steady_clock;
        using namespace std::chrono_literals;
        constexpr std::size_t max_params=2U*1024U*1024U;
        Failure fail(FailureKind k,bool sent=false){return {k,{},sent};}
        bool identifier(std::string_view s){return !s.empty()&&s.size()<=128&&std::ranges::all_of(s,[](char c){return(c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-'||c==':';});}
        std::string_view str(const bj::object& o,const char* key){const auto* v=o.if_contains(key);return v&&v->is_string()?std::string_view(v->as_string()):std::string_view{};}
        std::chrono::milliseconds remaining(Clock::time_point deadline){return std::max(0ms,std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()));}
        struct CombinedStop {
            struct Relay{std::stop_source source;void operator()()const noexcept{(void)source.request_stop();}};
            std::stop_source source;
            std::stop_callback<Relay> first,second;
            CombinedStop(std::stop_token a,std::stop_token b):first(a,Relay{source}),second(b,Relay{source}){}
            std::stop_token token()const noexcept{return source.get_token();}
        };
    }
    bool stream_options_ok(const AsyncStreamOptions& o)noexcept{
        return o.endpoint.queue_limit>0&&o.endpoint.queue_limit<=64&&o.subscriptions>0&&o.subscriptions<=32&&
            o.events>0&&o.events<=1024&&o.event_bytes>0&&o.event_bytes<=64U*1024U*1024U&&
            o.reconnect_min>=10ms&&o.reconnect_min<=o.reconnect_max&&o.reconnect_max<=60s&&
            o.restore_timeout>=100ms&&o.restore_timeout<=60s;
    }
    struct StreamWorker::Impl {
        enum class Kind{subscribe,unsubscribe,next};
        struct Job{Kind kind;std::uint64_t id=0;std::string operation,params;Clock::time_point deadline;std::stop_token stop;std::promise<StreamOutcome> result;std::string account_ref{};};
        struct Subscription{std::string operation,params,remote,account_ref;};
        const AsyncStreamOptions options;const WireFactory factory;
        std::mutex mutex;std::condition_variable_any cv;std::deque<Job> incoming;std::size_t outstanding=0;bool accepting=true;
        // Всё ниже (кроме worker) принадлежит исключительно worker thread.
        std::deque<Job> commands,readers;std::deque<StreamEvent> events;std::size_t event_bytes=0;
        std::map<std::uint64_t,Subscription> subscriptions;
        std::unique_ptr<StreamWire> wire;std::uint64_t next_id=1,next_request=1,epoch=0;
        bool gap=false;std::uint64_t gap_epoch=0;Clock::time_point reconnect_due{};std::chrono::milliseconds delay;
        std::jthread worker;
        Impl(AsyncStreamOptions o,WireFactory f):options(std::move(o)),factory(std::move(f)),delay(options.reconnect_min){
            if(!stream_options_ok(options)||!factory)throw std::invalid_argument("stream options");
            worker=std::jthread([this](std::stop_token stop){run(stop);});
        }
        ~Impl(){stop();if(worker.joinable())worker.join();}
        void stop()noexcept{{std::lock_guard lock(mutex);accepting=false;}worker.request_stop();cv.notify_all();}
        StreamFuture submit(Kind kind,std::uint64_t id,std::string op,std::string params,std::chrono::milliseconds timeout,std::stop_token token,std::string ref={}){
            if(!ref.empty()&&!identifier(ref))return std::unexpected(fail(FailureKind::invalid_request));
            if(timeout<=0ms||timeout>120s||(kind==Kind::subscribe&&(!identifier(op)||params.empty()||params.size()>max_params))||(kind==Kind::unsubscribe&&!id))return std::unexpected(fail(FailureKind::invalid_request));
            if(token.stop_requested())return std::unexpected(fail(FailureKind::canceled));
            try{std::lock_guard lock(mutex);if(!accepting)return std::unexpected(fail(FailureKind::canceled));if(outstanding>=options.endpoint.queue_limit)return std::unexpected(fail(FailureKind::overloaded));
                Job job{kind,id,std::move(op),std::move(params),Clock::now()+timeout,token,{},std::move(ref)};auto result=job.result.get_future();incoming.push_back(std::move(job));++outstanding;cv.notify_one();return result;
            }catch(...){return std::unexpected(fail(FailureKind::overloaded));}
        }
        void finish(Job& j,StreamOutcome result)noexcept{
            {std::lock_guard lock(mutex);--outstanding;}
            try{j.result.set_value(std::move(result));}catch(...){}
        }
        void take(){std::lock_guard lock(mutex);while(!incoming.empty()){
            auto& target=incoming.front().kind==Kind::next?readers:commands;
            target.push_back(std::move(incoming.front()));incoming.pop_front();}}
        static std::optional<Failure> expired(const Job& j,std::stop_token owner){if(owner.stop_requested()||j.stop.stop_requested())return fail(FailureKind::canceled);if(Clock::now()>=j.deadline)return fail(FailureKind::timeout);return {};}
        void clear_events()noexcept{events.clear();event_bytes=0;}
        void forget_events(std::uint64_t id)noexcept{
            for(auto it=events.begin();it!=events.end();){
                if(it->subscription==id){event_bytes-=size(*it);it=events.erase(it);}else ++it;
            }
        }
        static std::size_t size(const StreamEvent& e)noexcept{return e.frame.json.size()+e.frame.payload.size();}
        void lost()noexcept{
            wire.reset();for(auto& [id,sub]:subscriptions){(void)id;sub.remote.clear();}
            // Старая очередь больше не представляет непрерывную историю.
            // Sticky gap доставляется даже при заполненной очереди.
            clear_events();gap=true;gap_epoch=epoch;reconnect_due=Clock::now()+delay;delay=std::min(delay*2,options.reconnect_max);
        }
        bool emit(StreamEvent e){const auto n=size(e);if(events.size()>=options.events||n>options.event_bytes-event_bytes){lost();return false;}events.push_back(std::move(e));event_bytes+=n;return true;}
        void readers_ready(std::stop_token owner){
            for(auto it=readers.begin();it!=readers.end();){if(auto f=expired(*it,owner)){finish(*it,std::unexpected(*f));it=readers.erase(it);}else ++it;}
            while(!readers.empty()&&(gap||!events.empty())){
                auto& j=readers.front();if(gap){gap=false;finish(j,StreamEvent{StreamEventKind::disconnected,0,gap_epoch,{}});}
                else{auto e=std::move(events.front());event_bytes-=size(e);events.pop_front();finish(j,std::move(e));}readers.pop_front();}
        }
        std::optional<std::uint64_t> find_remote(std::string_view id)const{if(id.empty())return {};for(const auto& [key,sub]:subscriptions)if(sub.remote==id)return key;return {};}
        bool route(StreamFrame frame,const bj::object& o,std::string_view retiring={}){
            const auto type=str(o,"type");auto id=find_remote(str(o,"subscription_id"));
            if(type=="status"||type=="data"||type=="error"){
                // До ACK сервер может прислать CONNECTING с wire ID; до
                // публикации mapping это не data действующей подписки.
                if(!id)return type!="data"||(!retiring.empty()&&str(o,"subscription_id")==retiring);
                if(frame.binary&&(type!="data"||str(o,"format")!="binary"))return false;
                auto kind=type=="data"?StreamEventKind::data:type=="status"?StreamEventKind::status:StreamEventKind::error;
                if(type=="error"){subscriptions.erase(*id);forget_events(*id);} // terminal, без автоматического восстановления
                return emit({kind,*id,epoch,std::move(frame)});
            }
            // Нет одновременных wire commands: unmatched ACK не должен
            // завершать другую команду. Pong — служебное сообщение.
            return type=="pong";
        }
        StreamOutcome command(bool subscribe,std::uint64_t id,const Subscription& sub,Clock::time_point deadline,std::stop_token user,std::stop_token owner){
            CombinedStop combined(user,owner);auto token=combined.token();
            if(!wire||next_request==std::numeric_limits<std::uint64_t>::max())return std::unexpected(fail(FailureKind::transport));
            const auto req="sdk-"+std::to_string(next_request++);
            std::string message;
            if(subscribe){bj::object request{{"type","subscribe"},{"request_id",req},{"operation",sub.operation}};
                if(!sub.account_ref.empty())request["account_ref"]=sub.account_ref;
                message=bj::serialize(request);message.pop_back();message+=",\"params\":";message+=sub.params;message+='}';}
            else message=bj::serialize(bj::object{{"type","unsubscribe"},{"request_id",req},{"subscription_id",sub.remote}});
            auto left=remaining(deadline);if(left<=0ms||token.stop_requested())return std::unexpected(fail(token.stop_requested()?FailureKind::canceled:FailureKind::timeout));
            auto sent=wire->send(message,std::min(left,60000ms),token);
            if(!sent){auto error=sent.error();lost();return std::unexpected(error);}
            while(!token.stop_requested()&&(left=remaining(deadline))>0ms){
                take();readers_ready(owner);auto frame=wire->next(std::min(left,50ms),token);
                if(!frame){if(frame.error().kind==FailureKind::timeout)continue;auto error=frame.error();lost();return std::unexpected(error);}
                auto parsed=bj::parse(frame->json);if(!parsed.is_object()){lost();return std::unexpected(fail(FailureKind::protocol,true));}
                const auto& o=parsed.as_object();auto type=str(o,"type");
                if(str(o,"request_id")==req){
                    if(!frame->binary&&type=="error")return StreamEvent{StreamEventKind::error,id,epoch,std::move(*frame)};
                    if(!frame->binary&&((subscribe&&type=="subscribed")||(!subscribe&&type=="unsubscribed"))){
                        const auto remote=str(o,"subscription_id");if(!identifier(remote)||(subscribe&&find_remote(remote))||(!subscribe&&remote!=sub.remote)){lost();return std::unexpected(fail(FailureKind::protocol,true));}
                        if(subscribe){auto it=subscriptions.find(id);if(it==subscriptions.end()){lost();return std::unexpected(fail(FailureKind::protocol,true));}it->second.remote=remote;}
                        return StreamEvent{subscribe?StreamEventKind::subscribed:StreamEventKind::unsubscribed,id,epoch,std::move(*frame)};
                    }
                    lost();return std::unexpected(fail(FailureKind::protocol,true));
                }
                if(!route(std::move(*frame),o,subscribe?std::string_view{}:std::string_view(sub.remote))){if(wire)lost();return std::unexpected(fail(FailureKind::resync_required,true));}
            }
            lost();return std::unexpected(fail(token.stop_requested()?FailureKind::canceled:FailureKind::timeout,true));
        }
        bool connect(Clock::time_point deadline,std::stop_token user,std::stop_token owner){
            if(wire)return true;
            auto left=remaining(deadline);if(left<=0ms||epoch==std::numeric_limits<std::uint64_t>::max())return false;
            CombinedStop combined(user,owner);auto result=factory(std::min(left,10000ms),combined.token());
            if(!result){reconnect_due=Clock::now()+delay;delay=std::min(delay*2,options.reconnect_max);return false;}
            wire=std::move(*result);++epoch;return true;
        }
        bool restore(Clock::time_point deadline,std::stop_token user,std::stop_token owner){
            deadline=std::min(deadline,Clock::now()+options.restore_timeout);
            // Восстанавливаем только подтверждённые subscribe. При ACL error
            // удаляем logical subscription; не повторяем бесконечно отказ.
            for(auto it=subscriptions.begin();it!=subscriptions.end();){
                if(owner.stop_requested()||!wire)return false;
                if(user.stop_requested()||Clock::now()>=deadline){lost();return false;}
                if(!it->second.remote.empty()){++it;continue;}
                const auto id=it->first;auto result=command(true,id,it->second,deadline,user,owner);
                if(!result){if(wire)lost();return false;}
                if(result->kind==StreamEventKind::error){subscriptions.erase(id);it=subscriptions.upper_bound(id);}
                else it=subscriptions.upper_bound(id);
                if(!emit(std::move(*result)))return false;
            }
            delay=options.reconnect_min;return true;
        }
        void process(Job& j,std::stop_token owner){
            if(auto f=expired(j,owner)){finish(j,std::unexpected(*f));return;}
            if(j.kind==Kind::unsubscribe){
                auto it=subscriptions.find(j.id);if(it==subscriptions.end()){finish(j,std::unexpected(fail(FailureKind::invalid_request)));return;}
                // Удаляем desired state до send. Даже при потере ACK эта
                // подписка не будет восстановлена на новом socket.
                auto sub=std::move(it->second);subscriptions.erase(it);forget_events(j.id);
                if(!wire||sub.remote.empty()){finish(j,StreamEvent{StreamEventKind::unsubscribed,j.id,epoch,{}});return;}
                auto result=command(false,j.id,sub,j.deadline,j.stop,owner);if(wire&&(!result||result->kind==StreamEventKind::error))lost();finish(j,std::move(result));return;
            }
            if(subscriptions.size()>=options.subscriptions||next_id==std::numeric_limits<std::uint64_t>::max()){finish(j,std::unexpected(fail(FailureKind::overloaded)));return;}
            boost::system::error_code parse_error;const auto params=bj::parse(j.params,parse_error);
            if(parse_error||!params.is_object()){finish(j,std::unexpected(fail(FailureKind::invalid_request)));return;}
            if(!connect(j.deadline,j.stop,owner)||!restore(j.deadline,j.stop,owner)){finish(j,std::unexpected(expired(j,owner).value_or(fail(FailureKind::transport))));return;}
            if(auto f=expired(j,owner)){finish(j,std::unexpected(*f));return;}
            const auto id=next_id++;
            auto [it,ok]=subscriptions.emplace(id,Subscription{std::move(j.operation),std::move(j.params),{},std::move(j.account_ref)});(void)ok;
            auto result=command(true,id,it->second,j.deadline,j.stop,owner);
            if(!result||result->kind!=StreamEventKind::subscribed)subscriptions.erase(id);
            finish(j,std::move(result));
        }
        void run(std::stop_token owner)noexcept{
            std::optional<Job> active;
            try{while(!owner.stop_requested()){
                take();readers_ready(owner);
                if(!commands.empty()){active.emplace(std::move(commands.front()));commands.pop_front();process(*active,owner);active.reset();continue;}
                if(!wire&&!gap&&!subscriptions.empty()&&Clock::now()>=reconnect_due){if(connect(Clock::now()+10s,{},owner))(void)restore(Clock::now()+options.restore_timeout,{},owner);continue;}
                if(wire){auto frame=wire->next(25ms,owner);if(frame){auto parsed=bj::parse(frame->json);if(!parsed.is_object()||!route(std::move(*frame),parsed.as_object())){if(wire)lost();}}
                    else if(frame.error().kind!=FailureKind::timeout)lost();
                    continue;}
                std::unique_lock lock(mutex);cv.wait_for(lock,owner,25ms,[&]{return !incoming.empty();});
            }}catch(...){if(active)finish(*active,std::unexpected(fail(FailureKind::transport,true)));}
            // Закрываем admission и все futures. Никаких callbacks после join.
            wire.reset();std::deque<Job> last;{std::lock_guard lock(mutex);accepting=false;last.swap(incoming);}
            for(auto* q:{&last,&commands,&readers})for(auto& j:*q)finish(j,std::unexpected(fail(FailureKind::canceled)));
        }
    };
    StreamWorker::StreamWorker(AsyncStreamOptions options,WireFactory factory):impl_(std::make_unique<Impl>(std::move(options),std::move(factory))){}
    StreamWorker::~StreamWorker()=default;
    StreamFuture StreamWorker::subscribe_private(std::string op,std::string ref,std::string params,std::chrono::milliseconds timeout,std::stop_token stop){
        if(!identifier(ref))return std::unexpected(fail(FailureKind::invalid_request));
        return impl_->submit(Impl::Kind::subscribe,0,std::move(op),std::move(params),timeout,stop,std::move(ref));
    }
    StreamFuture StreamWorker::subscribe(std::string op,std::string params,std::chrono::milliseconds timeout,std::stop_token stop){return impl_->submit(Impl::Kind::subscribe,0,std::move(op),std::move(params),timeout,stop);}
    StreamFuture StreamWorker::unsubscribe(std::uint64_t id,std::chrono::milliseconds timeout,std::stop_token stop){return impl_->submit(Impl::Kind::unsubscribe,id,{},{},timeout,stop);}
    StreamFuture StreamWorker::next(std::chrono::milliseconds timeout,std::stop_token stop){return impl_->submit(Impl::Kind::next,0,{},{},timeout,stop);}
    void StreamWorker::stop()noexcept{impl_->stop();}
}
namespace quaxis::gateway::client {
    AsyncStream::AsyncStream(std::unique_ptr<detail::StreamWorker> worker):worker_(std::move(worker)){}
    AsyncStream::~AsyncStream()=default;
    StreamFuture AsyncStream::subscribe_private(std::string op,std::string ref,std::string params,std::chrono::milliseconds timeout,std::stop_token stop){
        return worker_->subscribe_private(std::move(op),std::move(ref),std::move(params),timeout,stop);
    }
    StreamFuture AsyncStream::subscribe(std::string op,std::string params,std::chrono::milliseconds timeout,std::stop_token stop){return worker_->subscribe(std::move(op),std::move(params),timeout,stop);}
    StreamFuture AsyncStream::unsubscribe(std::uint64_t id,std::chrono::milliseconds timeout,std::stop_token stop){return worker_->unsubscribe(id,timeout,stop);}
    StreamFuture AsyncStream::next(std::chrono::milliseconds timeout,std::stop_token stop){return worker_->next(timeout,stop);}
    void AsyncStream::request_stop()noexcept{worker_->stop();}
}
