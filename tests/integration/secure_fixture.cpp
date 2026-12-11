#include "access/service.hpp"
#include <boost/json.hpp>
#include <condition_variable>
#include <mutex>
#include <map>
namespace g=quaxis::gateway;namespace ex=g::execution;namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
    class Http final:public ex::Transport{
    public:
        std::expected<void,ex::WireFailure> send(const g::catalog::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
            if(p.identity.id!="binance.spot.market.time")return std::unexpected(ex::WireFailure{g::Status::unsupported_operation});
            // Сохраняем число, которое нельзя безопасно round-trip через double.
            done(ex::WireResponse{200,{{"Content-Type","application/json"},{"Set-Cookie","do-not-forward"}}," { \"serverTime\" : 1700000000000, \"unknown\":9007199254740993 } \n",1L});return {};
        }
        void request_stop()noexcept override{}
    };
    class Ws final:public ex::WsTransport{
        struct Session{std::string profile;bool subscribed=false;};
        std::mutex mutex_;std::condition_variable cv_;std::vector<ex::WsTransportEvent> events_;std::map<std::uint64_t,Session> sessions_;bool dirty_=false;
        void push(ex::WsTransportEvent e){events_.push_back(std::move(e));dirty_=true;cv_.notify_one();}
    public:
        bool connect(std::uint64_t id,const g::catalog::ProtocolProfile& profile)override{
            std::lock_guard lock(mutex_);sessions_.emplace(id,Session{profile.id,false});push({ex::WsEventKind::opened,id,1});return true;}
        bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point)override{
            std::lock_guard lock(mutex_);auto session=sessions_.find(id);if(session==sessions_.end())return false;
            const auto v=bj::parse(bytes);const auto& o=v.as_object();auto method=o.at("method").as_string();push({ex::WsEventKind::sent,id,token});
            if(method=="time"){push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",o.at("id")},{"status",200},{"result",bj::object{{"serverTime",123456}}}})});return true;}
            if(method=="SUBSCRIBE")session->second.subscribed=true;else if(method=="UNSUBSCRIBE")session->second.subscribed=false;else return false;
            push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"id",o.at("id")},{"result",nullptr}})});return true;
        }
        void abort(std::uint64_t id)noexcept override{std::lock_guard lock(mutex_);if(sessions_.erase(id))push({ex::WsEventKind::stopped,id,1});}
        ex::WsTransportBatch drain()override{std::lock_guard lock(mutex_);ex::WsTransportBatch b;b.events.swap(events_);dirty_=false;return b;}
        void notify()noexcept override{std::lock_guard lock(mutex_);dirty_=true;cv_.notify_one();}
        void wait_for(std::chrono::milliseconds timeout)override{
            std::unique_lock lock(mutex_);if(cv_.wait_for(lock,std::min(timeout,100ms),[&]{return dirty_;}))return;
            if(events_.empty())for(const auto& [id,s]:sessions_)if(s.subscribed)push({ex::WsEventKind::message,id,1,R"({"stream":"btcusdt@bookTicker","data":{"u":9007199254740993,"s":"BTCUSDT","b":"1.00000000000000000001","B":"2","a":"1.2","A":"3"}})"});
        }
        void shutdown()noexcept override{std::lock_guard lock(mutex_);sessions_.clear();}
    };
}
int main(int argc,char** argv){if(argc!=4)return 2;return g::access::serve_with_transports(argv[1],argv[2],argv[3],{
    []()->std::expected<std::unique_ptr<ex::Transport>,g::Status>{return std::make_unique<Http>();},
    []()->std::expected<std::unique_ptr<ex::WsTransport>,g::Status>{return std::make_unique<Ws>();}});}
