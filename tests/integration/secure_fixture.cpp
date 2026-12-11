#include "access/service.hpp"
#include <boost/json.hpp>
#include "exchanges/registry.hpp"
#include <qxs/encoding.hpp>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <map>
namespace g=quaxis::gateway;namespace ex=g::execution;namespace bj=boost::json;
using namespace std::chrono_literals;
namespace {
    constexpr auto fixture_operation="binance.fixture.write";
    constexpr auto fixture_reconcile="binance.fixture.reconcile";
    std::expected<std::string,g::Status> signature(qxs::crypto::ByteView key,std::string_view timestamp,std::string_view method,std::string_view target,std::string_view body){
        // Synthetic fixture protocol only; NOT an exchange signature scheme.
        const auto bytes=std::string(method)+"\n"+std::string(target)+"\n"+std::string(timestamp)+"\n"+std::string(body);
        auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,key,qxs::encoding::bytes(bytes));
        if(!mac)return std::unexpected(g::Status::auth_failed);
        auto hex=qxs::encoding::hex_encode(*mac);if(!hex)return std::unexpected(g::Status::auth_failed);return std::move(*hex);
    }
    class Http final:public ex::Transport{
        std::atomic<unsigned> dispatches_{0},retry_reads_{0};
        std::filesystem::path clock_disabled_;
    public:
        explicit Http(std::filesystem::path clock_disabled):clock_disabled_(std::move(clock_disabled)){}
        std::expected<void,ex::WireFailure> send(const g::catalog::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
            if(p.identity.id==fixture_operation){
                if(p.identity.access!=g::Access::private_account||p.method!=g::catalog::Method::post||p.path!="/api/v3/qxg-fixture-write"||!p.query.empty()||p.content_type!="application/json")return std::unexpected(ex::WireFailure{g::Status::config_error});
                std::string timestamp,mac;
                for(const auto& [name,value]:p.headers){if(name=="X-Fixture-Timestamp")timestamp=value;if(name=="X-Fixture-Mac")mac=value;}
                if(timestamp.empty()||mac.empty())return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                std::string key_name;
                for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                    auto expected=signature(qxs::encoding::bytes(key),timestamp,"POST",p.target(),p.body);
                    if(expected&&*expected==mac)key_name=std::string(1,std::string_view(key).back());
                }
                if(key_name.empty())return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                const auto parsed=bj::parse(p.body);const auto& obj=parsed.as_object();
                if(obj.at("amount").as_string()!="0.00000000000000000001"&&obj.at("amount").as_string()!="0.00000000000000000002")return std::unexpected(ex::WireFailure{g::Status::invalid_request});
                const auto mode=obj.at("mode").as_string();
                if(mode=="not-sent")return std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::not_sent});
                const auto dispatch=++dispatches_;
                if(mode=="unknown"){done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::possibly_sent}));return {};}
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"serverTime",1700000000000LL},{"dispatch",dispatch},{"key",key_name},{"clientId",obj.at("clientId")}}),0L});return {};
            }
            if(p.identity.id==fixture_reconcile){
                if(p.identity.access!=g::Access::private_account||p.method!=g::catalog::Method::get||p.path!="/api/v3/qxg-fixture-reconcile"||!p.query.starts_with("clientId=")||!p.body.empty())return std::unexpected(ex::WireFailure{g::Status::config_error});
                std::string timestamp,mac;
                for(const auto& [name,value]:p.headers){if(name=="X-Fixture-Timestamp")timestamp=value;if(name=="X-Fixture-Mac")mac=value;}
                if(timestamp.empty()||mac.empty())return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                const auto ref=p.query.substr(9);bool verified=false;
                for(const char* key:{"fixture-key-A","fixture-key-B","fixture-key-C","fixture-key-D"}){
                    auto expected=signature(qxs::encoding::bytes(key),timestamp,"GET",p.target(),{});if(expected&&*expected==mac)verified=true;}
                if(!verified)return std::unexpected(ex::WireFailure{g::Status::auth_failed});
                // Контролируемый transient read: повтор требует новой подписи и квоты.
                if(ref=="retry"&&retry_reads_.fetch_add(1)==0){done(std::unexpected(ex::WireFailure{g::Status::network_error,g::DeliveryState::possibly_sent,{},true}));return {};}
                // Контролируемый read fixture: только three известен бирже.
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"clientId",ref},{"terminal",ref=="three"?"confirmed":"unknown"}}),0L});return {};
            }
            if(p.identity.id!="binance.spot.market.time")return std::unexpected(ex::WireFailure{g::Status::unsupported_operation});
            if(std::filesystem::exists(clock_disabled_)){done(ex::WireResponse{200,{},R"({"serverTime":0})",0L});return {};}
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
int main(int argc,char** argv){
    if(argc!=4)return 2;
    namespace ac=g::access;namespace cat=g::catalog;
    ac::PrivateContract contract;contract.operation=fixture_operation;contract.exchange="binance";contract.profile="spot-v3";
    contract.revision="binance-fixture-r1";contract.auth="fixture-hmac";contract.time_profile="spot-v3";contract.time_operation="binance.spot.market.time";contract.environment=g::Environment::live;
    contract.path="/api/v3/qxg-fixture-write";contract.method=cat::Method::post;contract.effect=g::Effect::write;
    contract.max_sample_age=30s;contract.max_uncertainty=2s;
    contract.sign=[](const cat::PreparedHttp& p,qxs::crypto::ByteView key,ac::SigningTime time)->std::expected<ac::SignedFields,g::Status>{
        auto timestamp=std::to_string(time.timestamp_ms);auto mac=signature(key,timestamp,"POST",p.target(),p.body);if(!mac)return std::unexpected(mac.error());
        ac::SignedFields result{p.query,p.body,p.headers};result.headers.emplace_back("X-Fixture-Timestamp",std::move(timestamp));result.headers.emplace_back("X-Fixture-Mac",std::move(*mac));return result;
    };
    contract.reconciliation_ref=[](const cat::PreparedHttp& p,std::string_view command)->std::expected<std::string,g::Status>{
        auto parsed=bj::parse(p.body);const auto& id=parsed.as_object().at("clientId").as_string();
        if(std::string_view(id)!=command)return std::unexpected(g::Status::invalid_request);
        return std::string(id);
    };
    contract.evidence=[](const ex::Inspected& result){return result.result.status==g::Status::ok?g::CommandState::confirmed:g::CommandState::unknown_outcome;};
    contract.reconciliation=ac::ReconciliationRule{fixture_reconcile,
        [](std::string_view ref)->std::expected<std::string,g::Status>{return bj::serialize(bj::object{{"clientId",std::string(ref)}});},
        [](const ex::HttpResult& result,std::string_view ref){
            if(!result.payload||!result.payload->json_valid)return g::CommandState::unknown_outcome;
            const auto o=bj::parse(result.payload->raw).as_object();
            return std::string_view(o.at("clientId").as_string())==ref&&o.at("terminal").as_string()=="confirmed"?g::CommandState::confirmed:g::CommandState::unknown_outcome;
        }};
    ac::PrivateContract reader;reader.operation=fixture_reconcile;reader.exchange=contract.exchange;reader.profile=contract.profile;reader.revision=contract.revision;
    reader.auth=contract.auth;reader.time_profile=contract.time_profile;reader.time_operation=contract.time_operation;reader.environment=contract.environment;
    reader.path="/api/v3/qxg-fixture-reconcile";reader.method=cat::Method::get;reader.effect=g::Effect::read;reader.max_sample_age=30s;reader.max_uncertainty=2s;
    reader.sign=[](const cat::PreparedHttp& p,qxs::crypto::ByteView key,ac::SigningTime time)->std::expected<ac::SignedFields,g::Status>{
        auto timestamp=std::to_string(time.timestamp_ms);auto mac=signature(key,timestamp,"GET",p.target(),{});if(!mac)return std::unexpected(mac.error());
        ac::SignedFields result{p.query,p.body,p.headers};result.headers.emplace_back("X-Fixture-Timestamp",std::move(timestamp));result.headers.emplace_back("X-Fixture-Mac",std::move(*mac));return result;
    };
    auto contracts=std::make_shared<const ac::PrivateContracts>(ac::PrivateContracts{{fixture_operation,std::move(contract)},{fixture_reconcile,std::move(reader)}});
    auto registry=[]()->std::expected<cat::Registry,cat::LoadError>{
        auto builtin=g::exchanges::builtin_registry();if(!builtin)return std::unexpected(builtin.error());
        std::vector<cat::AdapterDefinition> definitions;for(const auto& [name,definition]:builtin->entries()){
            auto d=definition;if(name=="binance")d.trust.signed_auth.insert("fixture-hmac");definitions.push_back(std::move(d));}
        return cat::Registry::create(std::move(definitions));
    };
    return ac::serve_with_transports(argv[1],argv[2],argv[3],{
        [disabled=std::filesystem::path(argv[2]).parent_path()/"clock-disabled"]()->std::expected<std::unique_ptr<ex::Transport>,g::Status>{return std::make_unique<Http>(disabled);},
        []()->std::expected<std::unique_ptr<ex::WsTransport>,g::Status>{return std::make_unique<Ws>();},std::move(contracts),registry});
}
