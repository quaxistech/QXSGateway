#include "exchanges/bitget/reviewed_rest.hpp"
#include "exchanges/bitget/private_rest.hpp"
#include "exchanges/bitget/private_ws.hpp"
#include "exchanges/bitget/trading_ws.hpp"
#include "exchanges/registry.hpp"
#include "catalog/http_contract.hpp"
#include <qxs/encoding.hpp>
#include <qxs/json.hpp>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <atomic>
#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
#include <sys/stat.h>

namespace {
namespace g=quaxis::gateway;
namespace cat=g::catalog;
namespace ac=g::access;
namespace bg=g::bitget;
namespace ex=g::execution;
namespace bj=boost::json;
namespace fs=std::filesystem;
using namespace std::chrono_literals;
constexpr auto info_id="bitget.uta.account.info";
constexpr auto assets_id="bitget.uta.account.assets";
constexpr auto funding_id="bitget.uta.account.funding-assets";
constexpr auto collateral_id="bitget.uta.account.custom-collateral-coins";
constexpr auto fee_id="bitget.uta.account.fee-rate";
constexpr std::string_view material="QXG-BITGET-REST-1\nHMAC-SHA256\nfixture-key\nfixture-pass\nfixture-secret\n";
void check(bool value,std::string_view name){if(!value)throw std::runtime_error(std::string(name));}
std::string read(const fs::path& path){std::ifstream f(path,std::ios::binary);check(f.is_open(),"fixture open");return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};}
void write_secret(const fs::path& path,std::string_view text){std::ofstream f(path,std::ios::binary);f.write(text.data(),static_cast<std::streamsize>(text.size()));f.close();check(bool(f)&&::chmod(path.c_str(),0600)==0,"fixture permissions");}
struct Temp {
    fs::path root;
    Temp(){auto base=(fs::temp_directory_path()/"qxs-bitget-XXXXXX").string();const auto* p=::mkdtemp(base.data());check(p!=nullptr,"mkdtemp");root=p;}
    ~Temp(){std::error_code ec;fs::remove_all(root,ec);}
};
struct Case {const char* id;const char* stem;const char* params;const char* target;std::uint64_t rate;bool is_private;};
struct Negative {const char* id;const char* params;bool is_private;};
#include "bitget_private_cases.inc"

std::shared_ptr<const ac::Policy> policy(const Temp& tmp,bool with_info=true,bool master=false,bool writes_enabled=false,bool recovery_enabled=true,bool external=false,bool transfer_enabled=true,bool scoped=true){
    const auto key=tmp.root/"credential";write_secret(key,material);
    bj::array grants;
    const auto ws=bg::private_ws_contracts();
    for(const auto& [id,contract]:*ws){if(contract.identity.environment==g::Environment::live&&(contract.identity.effect==g::Effect::read||writes_enabled))grants.push_back(bj::object{{"operation",id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect",contract.identity.effect==g::Effect::read?"read":"trade"}});}
    for(auto op:{assets_id,funding_id,collateral_id,fee_id,"bitget.uta.user.sub-list","bitget.uta.position.current-position","bitget.uta.position.adl-rank","bitget.uta.position.history-position","bitget.uta.account.move-position-history"})grants.push_back(bj::object{{"operation",op},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    for(const auto* op:{"bitget.uta.affiliate.customer-asset","bitget.uta.p2p.balance","bitget.uta.account.max-open-available","bitget.uta.trade.grid.validate","bitget.uta.trade.grid.validate-neutral","bitget.uta.p2p.fee-simulate","bitget.uta.stockplus.market.quote","bitget.uta.stockplus.trade.today-orders"})
        grants.push_back(bj::object{{"operation",op},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    for(const auto& row:bg::reviewed::reads)if(std::string_view(row.path).starts_with("/api/v3/account/fixed-loan/"))
        grants.push_back(bj::object{{"operation",row.id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    if(with_info)grants.push_back(bj::object{{"operation",info_id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    if(writes_enabled){
        for(const auto* op:{"bitget.uta.trade.place-order","bitget.uta.trade.cancel-order","bitget.uta.trade.place-batch","bitget.uta.trade.cancel-batch"})grants.push_back(bj::object{{"operation",op},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","trade"}});
        if(recovery_enabled)grants.push_back(bj::object{{"operation","bitget.uta.trade.order-info"},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    }
    if(external){
        for(const auto& row:bg::reviewed::external_write)if(!std::string_view(row.id).starts_with("bitget.uta.demo."))grants.push_back(bj::object{{"operation",row.id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","trade"}});
        for(const auto& row:bg::reviewed::external_admin){
            bj::object grant{{"operation",row.id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","admin"}};
            const std::string_view path=row.path;
            if(master&&scoped&&(path=="/api/v3/account/adjust-account-mode"||path=="/api/v3/user/delete-sub"||path=="/api/v3/user/freeze-sub"||
                path=="/api/v3/account/add-groups-members"||path=="/api/v3/account/remove-groups-members"||path=="/api/v3/user/set-rate-limit-quota"||
                path=="/api/v3/broker/modify-sub"||path=="/api/v3/broker/modify-subaccount-email"||path=="/api/v3/broker/sub-deposit-address"))grant["target_uids"]=bj::array{"101"};
            if(scoped&&path=="/api/v3/ins-loan/bind-uid")grant["transfer_pairs"]=master?bj::array{bj::object{{"from_uid","102"},{"to_uid","101"}}}:bj::array{bj::object{{"from_uid","101"},{"to_uid","102"}}};
            grants.push_back(std::move(grant));
        }
        for(const auto& row:bg::reviewed::external_get_admin){
            bj::object grant{{"operation",row.id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","admin"}};
            if(master&&scoped&&std::string_view(row.path)=="/api/v3/account/sub-deposit-address")grant["target_uids"]=bj::array{"101"};
            grants.push_back(std::move(grant));
        }
        if(transfer_enabled)for(const auto& row:bg::reviewed::external_withdraw){
            bj::object grant{{"operation",row.id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","withdraw"}};
            const std::string_view path=row.path;
            if(scoped&&path=="/api/v3/account/withdrawal")grant["withdrawal_destinations"]=bj::array{bj::object{{"coin","USDT"},{"method","internal_transfer"},{"address","555"},{"inner_type","uid"}}};
            if(master&&scoped&&path=="/api/v3/broker/sub-withdrawal")grant["withdrawal_destinations"]=bj::array{bj::object{{"sub_uid","101"},{"coin","USDT"},{"method","internal_transfer"},{"address","555"},{"inner_type","uid"}}};
            grants.push_back(std::move(grant));
        }
        if(transfer_enabled)for(const auto& row:bg::reviewed::external_transfer){
            bj::object grant{{"operation",row.id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","transfer"}};
            const std::string_view path=row.path;
            if(scoped&&((master&&path=="/api/v3/account/move-positions")||(!master&&path=="/api/v3/account/sub-master-transfer")))
                grant["transfer_pairs"]=bj::array{bj::object{{"from_uid","101"},{"to_uid","100"}}};
            grants.push_back(std::move(grant));
        }
    }
    const bj::object config{
        {"accounts",bj::array{bj::object{{"id","master"},{"master","master"},{"exchange","bitget"},{"uid","100"},{"profile","uta-v3"},{"additional_profiles",bj::array{"uta-ws-private"}},{"environment","live"}},bj::object{{"id","sub"},{"master","master"},{"exchange","bitget"},{"uid","101"},{"profile","uta-v3"},{"additional_profiles",bj::array{"uta-ws-private"}},{"environment","live"}},bj::object{{"id","sub2"},{"master","master"},{"exchange","bitget"},{"uid","102"},{"profile","uta-v3"},{"additional_profiles",bj::array{"uta-ws-private"}},{"environment","live"}}}},
        {"account_refs",bj::array{bj::object{{"ref","sub-ref"},{"account",master?"master":"sub"}}}},
        {"credentials",bj::array{bj::object{{"id","sub-key"},{"account",master?"master":"sub"},{"generation",1},{"file",key.string()},{"effects",external?(transfer_enabled?bj::array{"read","trade","admin","transfer","withdraw"}:bj::array{"read","trade","admin"}):writes_enabled?bj::array{"read","trade"}:bj::array{"read"}}}}},
        {"principals",bj::array{bj::object{{"id","reader"},{"uid",static_cast<std::uint32_t>(::geteuid())},{"grants",std::move(grants)}}}}
    };
    const auto cfg=tmp.root/"policy.json";write_secret(cfg,bj::serialize(config));auto value=ac::Policy::load(cfg);check(value.has_value(),"policy load");return std::make_shared<const ac::Policy>(std::move(*value));
}
template<class T>std::string header(const T& p,std::string_view name){for(const auto& [n,v]:p.headers)if(n==name)return v;return {};}
class Fake final:public ex::Transport {
public:
    explicit Fake(const fs::path& root):root_(root){}
    std::string uid="101",parent="100",permission="uta_mgt",perm_type="read-only";
    std::vector<std::string> paths;
    bool allow_post=false,lose_ack=false,wrong_echo=false,demo=false,null_parent=false;
    std::size_t posted=0;
    std::string placed_oid,order_status="live",external_path,external_reply,external_sent_body;
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        const bool post=p.method==cat::Method::post;
        check(demo?(header(p,"paptrading")=="1"&&p.identity.environment==g::Environment::demo):(header(p,"paptrading").empty()&&p.identity.environment==g::Environment::live),"transport environment isolation");
        check((p.method==cat::Method::get&&p.body.empty())||(allow_post&&post&&((p.content_type=="application/json"&&!p.body.empty())||(p.path==external_path&&p.body.empty()&&!p.query.empty()))),"reviewed transport method");
        const auto timestamp=header(p,"ACCESS-TIMESTAMP");
        check(header(p,"ACCESS-KEY")=="fixture-key"&&header(p,"ACCESS-PASSPHRASE")=="fixture-pass"&&!timestamp.empty(),"credential binding");
        const auto preimage=timestamp+(post?"POST":"GET")+p.target()+p.body;
        const auto signature=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,qxs::encoding::bytes("fixture-secret"),qxs::encoding::bytes(preimage));
        check(signature.has_value(),"reference MAC");const auto encoded=qxs::encoding::base64_encode(*signature);
        check(encoded&&*encoded==header(p,"ACCESS-SIGN"),"exact wire MAC");
        paths.push_back(p.path);
        std::string body;
        if(p.path==external_path&&p.body.empty()&&!p.query.empty()){
            check(allow_post&&p.body.empty()&&!p.query.empty(),"reviewed query operation");++posted;external_sent_body=p.query;
            if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            done(ex::WireResponse{200,{{"Content-Type","application/json"}},external_reply,0L});return {};
        }
        if(post&&p.identity.effect==g::Effect::read){
            ++posted;
            check(p.query.empty(),"read POST query empty");
            if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            if(p.path=="/api/v3/account/max-open-available")body=read(root_/"private-account-max-open-available.success.json");
            else if(p.path=="/api/v3/trade/grid/validate")body=read(root_/"private-trade-grid-validate.success.json");
            else if(p.path=="/api/v3/trade/grid/validate-neutral")body=read(root_/"private-trade-grid-validate-neutral.success.json");
            else if(p.path=="/api/v3/p2p/fee-simulate")body=read(root_/"private-p2p-fee-simulate.success.json");
            else throw std::runtime_error("unexpected read POST");
        }else if(post){
            ++posted;
            const auto payload=qxs::parse_json(p.body);check(payload&&(payload->is_object()||(p.path=="/api/v3/trade/batch-modify-order"&&payload->is_array())),"write JSON");
            if(!external_path.empty()&&p.path==external_path){
                external_sent_body=p.body;
                if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
                done(ex::WireResponse{200,{{"Content-Type","application/json"}},external_reply,0L});return {};
            }
            if(p.path=="/api/v3/trade/place-order"){
                const auto& oid=payload->as_object().at("clientOid").as_string();placed_oid.assign(oid.data(),oid.size());
                check(placed_oid.size()==32U,"stable clientOid");
            }else check(p.path=="/api/v3/trade/cancel-order","exact cancel path");
            if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",bj::object{{"orderId","111111111111111111"},{"clientOid",placed_oid}}}});
        }else if(p.path=="/api/v3/trade/order-info"){
            body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",bj::object{{"orderId","111111111111111111"},{"clientOid",wrong_echo?"other":placed_oid},{"category","SPOT"},{"orderStatus",order_status}}}});
        }else if(p.path=="/api/v3/account/info")body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",bj::object{{"userId",uid},{"parentId",null_parent?bj::value(nullptr):bj::value(parent)},{"permType",perm_type},{"permissions",(permission=="combined"?bj::array{"uta_mgt","uta_trade"}:bj::array{permission})}}}});
        else if(p.path=="/api/v3/account/assets")body=read(root_/"private-account-assets.success.json");
        else if(p.path.starts_with("/api/v3/account/fixed-loan/"))
            body=read(root_/("private-account-fixed-loan-"+p.path.substr(p.path.rfind('/')+1)+".success.json"));
        else if(p.path=="/api/v3/account/funding-assets")body=read(root_/"private-account-funding-assets.success.json");
        else if(p.path=="/api/v3/account/custom-collateral-coins")body=read(root_/"custom-collateral-coins.success.json");
        else if(p.path=="/api/v3/user/sub-list")body=read(root_/"private-user-sub-list.success.json");
        else if(p.path=="/api/v3/position/current-position")body=read(root_/"private-position-current-position.success.json");
        else if(p.path=="/api/v3/position/history-position")body=read(root_/"private-position-history-position.success.json");
        else if(p.path=="/api/v3/position/adlRank")body=read(root_/"private-position-adl-rank.success.json");
        else if(p.path=="/api/v3/account/move-position-history")body=read(root_/"private-account-move-position-history.success.json");
        else if(p.path=="/api/v3/affiliate/customer-asset")body=read(root_/"private-affiliate-customer-asset.success.json");
        else if(p.path=="/api/v3/p2p/balance")body=read(root_/"private-p2p-balance.success.json");
        else if(p.path=="/api/v3/stockplus/market/quote")body=read(root_/"private-stockplus-market-quote.success.json");
        else if(p.path=="/api/v3/stockplus/trade/today-orders")body=read(root_/"private-stockplus-trade-today-orders.success.json");
        else throw std::runtime_error("unexpected private operation");
        done(ex::WireResponse{200,{{"Content-Type","application/json"}},std::move(body),0L});return {};
    }
    void request_stop()noexcept override{}
private:fs::path root_;
};
// Scheduler fixture: настоящий WsEngine, только сеть заменена локальным transport.
class PrivateWsFake final:public ex::WsTransport {
    std::mutex m_;std::condition_variable cv_;bool dirty_=false;
    std::vector<ex::WsTransportEvent> events_;std::map<std::uint64_t,bool> sessions_;
    void push(ex::WsTransportEvent e){events_.push_back(std::move(e));dirty_=true;cv_.notify_one();}
public:
    std::atomic<unsigned> trades=0;
    std::atomic<bool> lose_trade=false;
    void account(std::string_view action){
        std::lock_guard lock(m_);
        for(const auto& [id,logged]:sessions_)if(logged){
            bj::object msg{{"arg",bj::object{{"instType","UTA"},{"topic","account"}}},
                           {"action",action},{"data",bj::array{}}};
            push({ex::WsEventKind::message,id,1,bj::serialize(msg)});
        }
    }
    bool connect(std::uint64_t,const cat::ProtocolProfile&)override{return false;}
    bool connect_authenticated(std::uint64_t id,const cat::ProtocolProfile& p,const ex::WsUpgradeGrant*)override{
        std::lock_guard lock(m_);check(p.id=="uta-ws-private","private transport only");sessions_[id]=false;push({ex::WsEventKind::opened,id,1});return true;
    }
    bool send(std::uint64_t id,std::uint64_t token,std::string bytes,ex::Clock::time_point)override{
        std::lock_guard lock(m_);if(!sessions_.contains(id))return false;
        push({ex::WsEventKind::sent,id,token});if(bytes=="ping"){push({ex::WsEventKind::message,id,1,"pong"});return true;}
        const auto msg=bj::parse(bytes);const auto& o=msg.as_object();
        if(o.at("op")=="login"){sessions_[id]=true;push({ex::WsEventKind::message,id,1,R"({"event":"login","code":"0"})"});return true;}
        check(sessions_.at(id),"no business command before login");
        if(o.at("op")=="trade"){
            ++trades;if(lose_trade.load())return true;
            bj::array results;for(const auto& item:o.at("args").as_array()){
                const auto& row=item.as_object();bj::object result{{"code","0"},{"msg","Success"},{"orderId","123"}};
                for(const auto* k:{"clientOid","orderId","symbol","requestId"})if(const auto* value=row.if_contains(k))result[k]=*value;
                results.push_back(std::move(result));
            }
            bj::object ack{{"event","trade"},{"id",o.at("id")},{"topic",o.at("topic")},{"code","0"},{"args",std::move(results)}};
            if(const auto* category=o.if_contains("category"))ack["category"]=*category;
            push({ex::WsEventKind::message,id,1,bj::serialize(ack)});return true;
        }
        auto arg=o.at("args").as_array().at(0);push({ex::WsEventKind::message,id,1,bj::serialize(bj::object{{"event",o.at("op")},{"arg",arg}})});return true;
    }
    void abort(std::uint64_t id)noexcept override{std::lock_guard lock(m_);if(sessions_.erase(id))push({ex::WsEventKind::stopped,id,1});}
    ex::WsTransportBatch drain()override{std::lock_guard lock(m_);ex::WsTransportBatch b;b.events.swap(events_);dirty_=false;return b;}
    void notify()noexcept override{std::lock_guard lock(m_);dirty_=true;cv_.notify_one();}
    void wait_for(std::chrono::milliseconds t)override{std::unique_lock lock(m_);cv_.wait_for(lock,t,[&]{return dirty_;});}
    void shutdown()noexcept override{std::lock_guard lock(m_);sessions_.clear();}
};
void private_ws_scheduler(const cat::MultiRevision::Ptr& snapshot){
    const auto contracts=bg::private_ws_contracts();const auto sessions=bg::private_ws_sessions();
    const auto session=sessions->at(ac::ws_session_key("bitget","uta-ws-private"));
    ex::WsOptions o;o.trusted_operations=contracts;o.unsubscribe_grace=0ms;o.idle_timeout=100ms;o.snapshot_timeout=100ms;
    auto fake=std::make_unique<PrivateWsFake>();auto* wire=fake.get();
    auto made=ex::WsEngine::create(snapshot,o,std::make_shared<ex::RateLimiter>(),std::move(fake));check(made.has_value(),"private scheduler create");auto& engine=**made;
    std::atomic<bool> ready=false;std::atomic<int> polls=0;
    const auto binding=[&](std::string ref,std::string uid,std::string op,bool deny){
        auto b=std::make_shared<ex::WsBinding>();b->principal="reader";b->account_ref=ref;b->generation=1;b->auth_identity=session;b->operation=contracts->at(op).identity;
        b->quota={"bitget","live","default-egress",uid,ref,ref+"-key",{},"master"};
        b->authorized=[] {return true;};b->gate=[](const std::function<bool()>& f){return f();};
        b->preflight=[&,deny](auto,std::stop_token)->std::expected<bool,g::Status>{++polls;if(deny)return std::unexpected(g::Status::access_denied);return ready.load();};
        b->login=[session](std::uint64_t id,auto)->std::expected<std::optional<ex::WsLoginRequest>,g::Status>{auto r=session->login(qxs::encoding::bytes(material),{1700000000000LL,1ms},id);if(!r)return std::unexpected(r.error());return std::optional<ex::WsLoginRequest>{std::move(*r)};};
        b->login_result=session->classify_login;return b;
    };
    const std::string order="bitget.uta.ws.order",fill="bitget.uta.ws.fill";
    const auto until=[&](auto pred,std::string_view why){auto end=ex::Clock::now()+8s;do{if(pred())return;std::this_thread::sleep_for(10ms);}while(ex::Clock::now()<end);check(false,why);};
    auto a=engine.trusted("reader",order,"{}",{},binding("sub","101",order,false));
    auto b=engine.trusted("reader",fill,"{}",{},binding("sub","101",fill,false));
    auto c=engine.trusted("reader",order,"{}",{},binding("sub2","102",order,false));
    auto denied=engine.trusted("reader",order,"{}",{},binding("denied","103",order,true));
    check(a&&b&&c&&denied,"private admission");
    until([&]{return polls.load()>=4&&engine.state("reader",*denied)->terminal;},"proof pending/denied");
    check(engine.statistics().connects==0,"no connect before proof");ready=true;
    until([&]{return engine.state("reader",*a)->state==g::StreamState::live&&engine.state("reader",*b)->state==g::StreamState::live&&engine.state("reader",*c)->state==g::StreamState::live;},"login and event ACK");
    std::this_thread::sleep_for(300ms);check(engine.state("reader",*a)->state==g::StreamState::live&&engine.statistics().connects==2&&engine.statistics().subscribes==3,"quiet stream and per-UID session isolation");
    auto quiet=engine.trusted("reader",order,"{}",{},binding("sub","101",order,false));
    check(quiet&&engine.state("reader",*quiet)->state==g::StreamState::live&&
          engine.statistics().subscribes==3&&!engine.next("reader",*quiet),"late quiet ACK without fictitious event");
    check(engine.unsubscribe("reader",*quiet),"detach late quiet client");
    check(engine.unsubscribe("reader",*a)&&engine.unsubscribe("reader",*b)&&engine.unsubscribe("reader",*c),"private unsubscribe");
    until([&]{return engine.statistics().unsubscribe_acks==3;},"private unsubscribe ACKs");
    const std::string account="bitget.uta.ws.account";
    auto active=binding("sub","101",account,false);
    auto first=engine.trusted("reader",account,"{}",{},active);
    check(first.has_value(),"account admission");
    until([&]{return engine.state("reader",*first)->state==g::StreamState::syncing;},"account ACK");
    wire->account("snapshot");
    until([&]{return engine.state("reader",*first)->queued==1;},"account baseline");
    const auto epoch=engine.state("reader",*first)->epoch;
    ready=false;
    auto late=engine.trusted("reader",account,"{}",{},active);
    check(late.has_value(),"late account admission");
    until([&]{return engine.state("reader",*late)->epoch>epoch;},"account rebootstrap");
    check(engine.state("reader",*late)->state==g::StreamState::connecting,"unsubscribe ACK cannot confirm new subscription");
    ready=true;
    until([&]{return engine.state("reader",*late)->state==g::StreamState::syncing;},"fresh account ACK");
    wire->account("update");wire->account("snapshot");
    until([&]{return engine.state("reader",*late)->queued!=0;},"late account baseline");
    const auto packet=engine.next("reader",*late);
    check(packet&&packet->sequence==1&&packet->raw->contains("snapshot"),"no private update before baseline");
    until([&]{return engine.state("reader",*first)->epoch>packet->epoch&&
                    engine.state("reader",*first)->state==g::StreamState::syncing;},"stale baseline resync");
    check(!engine.next("reader",*first),"unread stale baseline discarded");
    wire->account("update");wire->account("snapshot");
    until([&]{return engine.state("reader",*first)->queued!=0;},"restored account baseline");
    const auto restored=engine.next("reader",*first);
    check(restored&&restored->sequence==1&&restored->raw->contains("snapshot"),"no update after stale");
}
// Реальный общий WS scheduler + durable SQLite, не отдельный mock executor.
void trading_rpc_cases(const cat::MultiRevision::Ptr& snapshot,const fs::path& examples,const ac::PrivateContracts& rest){
    const auto contracts=bg::private_ws_contracts();const auto sessions=bg::private_ws_sessions();
    const auto session=sessions->at(ac::ws_session_key("bitget","uta-ws-private"));
    const auto revision=snapshot->exchange("bitget");
    auto limiter=std::make_shared<ex::RateLimiter>();auto transport=std::make_unique<PrivateWsFake>();auto* wire=transport.get();
    ex::WsOptions o;o.trusted_operations=contracts;o.unsubscribe_grace=0ms;o.idle_timeout=5s;
    auto made=ex::WsEngine::create(snapshot,o,limiter,std::move(transport));check(made.has_value(),"RPC engine");auto& engine=**made;
    Temp tmp;auto journal=ac::CommandJournal::open(tmp.root/"rpc.sqlite");check(journal.has_value(),"RPC journal");
    const auto binding=[&](std::string op){
        auto b=std::make_shared<ex::WsBinding>();b->principal="reader";b->account_ref="sub-ref";b->generation=1;b->auth_identity=session;b->operation=contracts->at(op).identity;
        b->revision=revision;b->quota={"bitget","live","default-egress","101","sub","sub-key",{},"master"};
        b->authorized=[] {return true;};b->gate=[](const std::function<bool()>& f){return f();};
        b->preflight=[](auto,std::stop_token)->std::expected<bool,g::Status>{return true;};
        b->login=[session](std::uint64_t token,auto)->std::expected<std::optional<ex::WsLoginRequest>,g::Status>{auto r=session->login(qxs::encoding::bytes(material),{1700000000000LL,1ms},token);if(!r)return std::unexpected(r.error());return std::optional<ex::WsLoginRequest>{std::move(*r)};};
        b->login_result=session->classify_login;return b;
    };
    const std::string prefix="bitget.uta.ws.trade.";
    const std::array<std::pair<std::string_view,std::string_view>,6> rows{{{"place-order","place-order"},{"cancel-order","cancel-order"},{"modify-order","modify-order"},{"batch-place","place-batch"},{"batch-cancel","cancel-batch"},{"batch-modify","batch-modify-order"}}};
    auto sub=engine.trusted("reader","bitget.uta.ws.order","{}",{},binding("bitget.uta.ws.order"));check(sub.has_value(),"RPC shared stream");
    for(const auto& [topic,stem]:rows){
        const auto id=prefix+std::string(topic);const auto& c=contracts->at(id);const auto args=read(examples/("private-trade-"+std::string(stem)+".request.json"));
        auto b=binding(id);const auto command="rpc-"+std::string(topic);
        auto bound=c.bind_request(args,*b,command);check(bound.has_value(),id);check(!bound->rates.empty(),"RPC shared rates");
        auto w=c.prepare(bound->params,123,false);check(w.has_value(),"RPC wire compile");
        const auto json=bj::parse(w->message).as_object();check(json.at("op")=="trade"&&json.at("topic").as_string()==boost::json::string_view(topic.data(),topic.size()),"RPC wire topic");
        check(c.classify(*w,R"({"event":"trade","id":"456","code":"0"})",true)==ex::WsFrameClass::unrelated,"wrong ID");
        check(c.classify(*w,R"({"event":"error","id":"123","code":"40010"})",true)==ex::WsFrameClass::rpc_unknown,"ambiguous error");
        auto result=ac::execute_private_ws(engine,journal->get(),c,b,args,command,{ex::Clock::now()+8s,{}});
        check(result.result.status==g::Status::unknown_outcome&&result.command_state==g::CommandState::unknown_outcome&&result.result.payload&&result.result.payload->json_valid,"ACK not terminal, original caller receives RAW");
        const auto sent=wire->trades.load();auto again=ac::execute_private_ws(engine,journal->get(),c,binding(id),args,command,{ex::Clock::now()+3s,{}});
        check(again.command_state==g::CommandState::unknown_outcome&&!again.result.payload&&wire->trades.load()==sent,"no RPC replay");
        check(engine.statistics().connects==1,"RPC and order stream share same physical socket");
    }
    // Same command scope across transports: a REST attempt after WS must
    // not produce an additional POST, even if its JSON is identical.
    auto admitted=policy(tmp,true,false,true);ac::PolicySlot slot(admitted);ac::SigningClock clock;Fake http(examples);http.allow_post=true;http.permission="uta_trade";http.perm_type="read-and-write";
    auto time=snapshot->resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,{1700000000000LL,0,1ms,ex::Clock::now()}),"clock for RPC/REST collision");
    ac::PrivateExecutor executor(slot,clock,*limiter,http,journal->get(),{},0);
    auto place=snapshot->resolve("bitget.uta.trade.place-order");check(place.has_value(),"REST place");
    const auto args=read(examples/"private-trade-place-order.request.json");
    auto cross=executor.execute(ac::PrivateInvocation{*place,admitted,"reader","sub-ref","rpc-place-order",args},rest.at(place->operation->identity.id),{ex::Clock::now()+5s,{}});
    check(cross.result.status==g::Status::command_conflict&&http.posted==0,"REST/WS idempotency collision");
    wire->lose_trade=true;const auto& c=contracts->at(prefix+"place-order");
    auto lost=ac::execute_private_ws(engine,journal->get(),c,binding(c.identity.id),args,"rpc-lost",{ex::Clock::now()+2500ms,{}});
    check(lost.command_state==g::CommandState::unknown_outcome&&!lost.result.payload,"lost ACK remains uncertain");
    check(wire->trades.load()==7,"exactly one send per command");
    auto page=journal->get()->recovery_page("",20);check(page&&page->size()==7,"durable seven unresolved intents");
    auto recs=bg::trading_ws_reconciliations();check(recs->size()==8,"independent read for four RPC topics");
    check(engine.unsubscribe("reader",*sub),"RPC shared stream unsubscribe");
}
// Независимые официальные wire-примеры и HMAC-вектор.
void private_ws_cases(const cat::MultiRevision& snapshot,const fs::path& root,const ac::PrivateContracts& contracts){
    const auto ws=bg::private_ws_contracts();check(ws->size()==26,"seven private channels and six RPCs");
    const auto sessions=bg::private_ws_sessions();const auto session=sessions->at(ac::ws_session_key("bitget","uta-ws-private"));
    const auto corpus=bj::parse(read(root/"bitget/research/contracts/protocols.json"));
    for(auto i:{21U,24U,25U,30U,32U,33U,34U}){
        bj::value sub,ack,data;for(const auto& e:corpus.as_array().at(i).as_object().at("examples").as_array()){
            auto* v=e.as_object().if_contains("parsed_json");if(!v||!v->is_object())continue;
            if(v->as_object().if_contains("data"))data=*v;else if(v->as_object().if_contains("event"))ack=*v;else if(v->as_object().if_contains("op"))sub=*v;
        }
        const auto topic=sub.as_object().at("args").as_array().at(0).as_object().at("topic").as_string();
        const auto id="bitget.uta.ws."+std::string(topic);const auto& c=ws->at(id);
        auto wire=c.prepare("{}",1,false);check(wire&&bj::parse(wire->message)==sub,"exact private subscribe");
        check(c.classify(*wire,bj::serialize(ack),true)==ex::WsFrameClass::ack,"private ACK");
        check(c.classify(*wire,bj::serialize(data),true)==(c.quiet_events?ex::WsFrameClass::event:ex::WsFrameClass::snapshot),"private data");
        check(!c.prepare(R"({"symbol":"BTCUSDT"})",1,false),"no user-selected UID/topic");
        auto foreign=data;foreign.as_object().at("arg").as_object()["instType"]="spot";
        check(c.classify(*wire,bj::serialize(foreign),true)==ex::WsFrameClass::unrelated,"wrong private scope");
        auto bad=data;bad.as_object()["data"]=bj::object{};
        check(c.classify(*wire,bj::serialize(bad),true)==ex::WsFrameClass::malformed,"private malformed data");
        auto un=c.prepare("{}",2,true);check(un&&c.classify(*un,bj::serialize(ack),true)==ex::WsFrameClass::unrelated,"subscribe ACK not unsubscribe");
        check(c.classify(*un,bj::serialize(bad),true)==ex::WsFrameClass::event,"late data discarded by engine");
        ack.as_object()["event"]="unsubscribe";check(c.classify(*un,bj::serialize(ack),true)==ex::WsFrameClass::ack,"private unsubscribe ACK");
    }
    auto login=session->login(qxs::encoding::bytes(material),{1700000000000LL,1ms},1);check(login.has_value(),"WS HMAC");
    const auto obj=bj::parse(login->message).as_object().at("args").as_array().at(0).as_object();
    check(obj.at("timestamp")=="1700000000000"&&obj.at("sign")=="f3TiHZHsTPiHOohMMr2i+EqHs6W+oG0V2XRy5NOr4FU=","independent WS signature");
    check(session->classify_login(*login,R"({"event":"login","code":"0"})",true)==ex::WsFrameClass::ack,"login success");
    check(session->classify_login(*login,R"({"event":"login","code":0})",true)==ex::WsFrameClass::ack,"live integer login code");
    check(session->classify_login(*login,R"({"event":"login","code":0.0})",true)==ex::WsFrameClass::nack,"non-integer login code");
    check(session->classify_login(*login,R"({"event":"login","code":30005})",true)==ex::WsFrameClass::nack,"integer login failure code");
    check(session->classify_login(*login,R"({"event":"login","code":"30005"})",true)==ex::WsFrameClass::nack,"login rejected");
    check(!session->login(qxs::encoding::bytes(material),{1700000000000LL,3s},1),"uncertain login clock");
    Temp tmp;auto admitted=policy(tmp);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(root/"bitget/examples");
    const auto& id=ws->at("bitget.uta.ws.account").identity;
    check(!slot.cached_claim(*admitted,"reader",id,"sub-ref","uta_mgt").has_value(),"no proof before account.info");
    const auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,{1700000000000LL,0,1ms,ex::Clock::now()}),"clock seed");
    auto op=snapshot.resolve(info_id);check(op.has_value(),"info resolve");
    ac::PrivateExecutor executor(slot,clock,limiter,transport,nullptr,{},0);
    auto proof=executor.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref",{},"{}",{id}},contracts.at(info_id),{ex::Clock::now()+5s,{}});
    check(proof.result.status==g::Status::ok&&slot.cached_claim(*admitted,"reader",id,"sub-ref","uta_mgt")==true,"same-key WS UID proof");
    check(slot.cached_claim(*admitted,"reader",id,"sub-ref","uta_trade")==false,"missing provider permission");
    const auto compatible=std::make_shared<const ac::Policy>(*admitted);
    check(slot.publish(admitted,compatible),"publish compatible policy");
    check(!slot.cached_claim(*admitted,"reader",id,"sub-ref","uta_mgt").has_value(),
          "existing WS binding must re-prove after reload");
    auto renewed=executor.execute(ac::PrivateInvocation{*op,slot.snapshot(),"reader","sub-ref",{},"{}",{id}},
                                  contracts.at(info_id),{ex::Clock::now()+5s,{}});
    check(renewed.result.status==g::Status::ok&&
          slot.cached_claim(*admitted,"reader",id,"sub-ref","uta_mgt")==true,
          "compatible old binding consumes proof from current generation");
}
void executor_case(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts,int scenario){
    Temp tmp;auto admitted=policy(tmp,scenario!=4);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
    if(scenario==0)transport.perm_type="read_and_write";
    if(scenario==1||scenario==5)transport.uid="999";
    if(scenario==2)transport.parent="999";
    if(scenario==7)transport.null_parent=true;
    if(scenario==8)transport.perm_type="unknown";
    if(scenario==3)transport.permission="uta_trade";
    const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"time resolve");
    check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"clock seed");
    ac::PrivateExecutor executor(slot,clock,limiter,transport,nullptr,{},0);
    const auto invoke=[&](const char* id,std::string params){auto op=snapshot.resolve(id);check(op.has_value(),"resolve signed GET");
        return executor.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref",{},std::move(params)},contracts.at(id),{ex::Clock::now()+5s,{}});};
    if(scenario==6){auto bad=invoke(assets_id,R"({"unknown":"x"})");check(bad.result.status==g::Status::invalid_request&&transport.paths.empty(),"invalid request before proof");return;}
    auto result=invoke(scenario==5?info_id:assets_id,"{}");
    if(scenario==0){check(result.result.status==g::Status::ok&&result.result.payload&&transport.paths.size()==2,"proof + private read");
        check(transport.paths[0]=="/api/v3/account/info"&&transport.paths[1]=="/api/v3/account/assets","proof precedes read");
        auto second=invoke(funding_id,"{}");check(second.result.status==g::Status::ok&&transport.paths.size()==3,"reuse verified binding without extra request");
        auto direct=invoke(info_id,"{}");check(direct.result.status==g::Status::ok&&transport.paths.size()==4,"explicit info fresh");
        auto collateral=invoke(collateral_id,"{}");
        check(collateral.result.status==g::Status::ok&&collateral.result.payload&&
            collateral.result.payload->raw==read(examples/"custom-collateral-coins.success.json")&&
            transport.paths.size()==5&&transport.paths.back()=="/api/v3/account/custom-collateral-coins","signed collateral list preserves RAW");
    }else{
        const auto expected=scenario==8?g::Status::auth_failed:g::Status::access_denied;
        check(result.result.status==expected&&!result.result.payload,"fail closed without payload");
        check(transport.paths.size()==(scenario==4?0U:1U),"no operation sent without verified proof");
    }
}
// Дополнительные права должны проверяться и при cache hit, а не только
// при первом proof. Ни один synthetic test не использует реальные ключи.
void claim_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    for(int scenario=0;scenario<6;++scenario){
        const bool master=scenario==1||scenario==5;
        Temp tmp;auto admitted=policy(tmp,true,master);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
        if(master){transport.uid="100";transport.parent="";transport.null_parent=scenario==1;}
        if(scenario>=2)transport.permission="uta_trade";
        if(scenario==2)transport.perm_type="read_only";
        if(scenario==3)transport.perm_type="read_and_write";
        const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"time resolve for new claims");
        check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"clock seed");
        ac::PrivateExecutor executor(slot,clock,limiter,transport,nullptr,{},0);
        const auto call=[&](const char* id,std::string params){auto op=snapshot.resolve(id);check(op.has_value(),id);
            return executor.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref",{},std::move(params)},contracts.at(id),{ex::Clock::now()+5s,{}});};
        // Prepopulate proof via ordinary read, then exercise stronger claim.
        const auto first=scenario<2?call(assets_id,"{}"):call("bitget.uta.position.current-position",R"({"category":"USDT-FUTURES"})");
        check(first.result.status==g::Status::ok&&transport.paths.size()==2,"ordinary read with proof");
        auto second=scenario<2?call("bitget.uta.user.sub-list","{}"):scenario<4?call("bitget.uta.position.adl-rank","{}"):call("bitget.uta.account.move-position-history",R"({"category":"USDT-FUTURES"})");
        const bool allowed=scenario==1||scenario==3||scenario==5;
        check(second.result.status==(allowed?g::Status::ok:g::Status::access_denied),"strong claim enforced on cache hit");
        check(transport.paths.size()==(allowed?3U:2U),"no send with insufficient master/write permission");
        check(allowed||!second.result.payload,"denial without payload");
    }
}
void cursor_cases(const cat::MultiRevision& snapshot){
    const auto prepare=[&](const char* id,const char* params){auto op=snapshot.resolve(id);check(op.has_value(),id);
        auto value=cat::prepare_private_http(*op->revision,id,params);check(value.has_value(),"cursor prepare");return std::move(*value);};
    const auto read_cursor=[](const cat::PreparedHttp& p,const char* raw,std::size_t bound=4096){auto value=qxs::parse_json(raw);check(value.has_value(),"cursor JSON");return cat::read_next_cursor(p,*value,bound);};
    const auto eq=[&](const cat::PreparedHttp& p,const char* raw,std::string_view expected){auto c=read_cursor(p,raw);check(c&&*c&&**c==expected,"cursor expected");};
    const auto end=[&](const cat::PreparedHttp& p,const char* raw){auto c=read_cursor(p,raw);check(c&&!*c,"cursor explicit end");};
    for(const char* id:{"bitget.uta.account.deposit-records","bitget.uta.account.withdrawal-records"}){
        auto p=prepare(id,R"({"startTime":"1","endTime":"2"})");
        eq(p,R"({"data":[{"orderId":"200"},{"orderId":"9"},{"orderId":"10"}]})","9");
        eq(p,R"({"data":[{"orderId":"184467440737095516160"},{"orderId":"184467440737095516159"}]})","184467440737095516159");
        eq(p,R"({"data":[{"orderId":"0010"},{"orderId":"0009"}]})","0009");
        end(p,R"({"data":[]})");
        for(const char* bad:{R"({"data":[{"orderId":"3"},{}]})",R"({"data":[{"orderId":3}]})",R"({"data":[{"orderId":"-3"}]})",R"({"data":{}})",R"({"data":[{"orderId":""}]})"})
            check(!read_cursor(p,bad),"malformed smallest orderId");
        auto over=read_cursor(p,R"({"data":[{"orderId":"123"}]})",2);check(!over&&over.error()==cat::CursorIssue::too_large,"cursor size bound");
    }
    auto sub=prepare("bitget.uta.user.sub-list","{}");
    end(sub,R"({"data":{"hasNext":false,"cursor":"18484"}})");
    eq(sub,R"({"data":{"hasNext":true,"cursor":"18484"}})","18484");
    for(const char* bad:{R"({"data":{"hasNext":true,"cursor":""}})",R"({"data":{"hasNext":"false","cursor":"18484"}})",R"({"data":{"cursor":"18484"}})"})
        check(!read_cursor(sub,bad),"malformed hasNext");
    auto copy=prepare("bitget.uta.copy.copy-profit-details",R"({"projectId":"123"})");
    eq(copy,R"({"data":{"nextCursor":"abc"}})","abc");end(copy,R"({"data":{"nextCursor":""}})");
    check(!read_cursor(copy,R"({"data":{"nextCursor":null}})"),"null cursor requires a reviewed contract");
    auto financial=prepare("bitget.uta.account.financial-records",R"({"category":"USDT-FUTURES"})");
    end(financial,R"({"data":{"cursor":null,"list":null}})");
    const auto financial_op=snapshot.resolve(financial.identity.id);
    check(financial_op&&financial_op->revision->validate_response(financial.identity.id,"success",bj::parse(
        R"({"code":"00000","msg":"success","requestTime":1700000000000,"data":{"cursor":null,"list":null}})"))==
        cat::Verdict::valid,"empty live financial response");
    check(!read_cursor(financial,R"({"data":{"list":null}})"),"missing cursor remains malformed");
    check(!read_cursor(financial,R"({"data":{"cursor":false,"list":[]}})"),"boolean cursor remains malformed");
    auto strategies=prepare("bitget.uta.trade.history-strategy-orders",R"({"category":"USDT-FUTURES"})");
    eq(strategies,R"({"data":{"cursor":9223372036854775809}})","9223372036854775809");
    eq(strategies,R"({"data":{"cursor":"00123"}})","00123");
    check(!read_cursor(strategies,R"({"data":{"cursor":1.5}})"),"fractional strategy cursor malformed");
    auto numeric=prepare("bitget.uta.trade.strategy-sub-orders",R"({"orderId":"123"})");
    eq(numeric,R"({"data":{"cursor":18446744073709551615}})","18446744073709551615");
    eq(numeric,R"({"data":{"cursor":0}})","0");
    for(const char* bad:{R"({"data":{"cursor":-1}})",R"({"data":{"cursor":1.5}})",R"({"data":{"cursor":"9"}})",R"({"data":{}})"})
        check(!read_cursor(numeric,bad),"numeric cursor malformed");
    check(!read_cursor(numeric,R"({"data":{"cursor":123}})",2),"numeric cursor size");
    auto uniform=prepare("bitget.uta.account.sub-unified-assets","{}");
    eq(uniform,R"({"data":[{"cursor":"a"},{"cursor":"a"}]})","a");end(uniform,R"({"data":[]})");
    for(const char* bad:{R"({"data":[{"cursor":"a"},{"cursor":"b"}]})",R"({"data":[{"cursor":""}]})",R"({"data":[{}]})",R"({"data":[{"cursor":1}]})"})
        check(!read_cursor(uniform,bad),"ambiguous per-row cursor");
    check(!read_cursor(uniform,R"({"data":[{"cursor":"abc"}]})",2),"per-row cursor size");
    auto affiliate=prepare("bitget.uta.affiliate.customer-commission","{}");
    eq(affiliate,R"({"data":{"endId":"abc"}})","abc");end(affiliate,R"({"data":{"endId":""}})");
    auto sub_customer=prepare("bitget.uta.affiliate.sub-customer-list","{}");
    eq(sub_customer,R"({"data":{"minId":"9"}})","9");
    check(!read_cursor(sub_customer,R"({"data":{"uid":"1","registerTime":"2"}})"),"flat variant does not prove cursor");
    auto broker=prepare("bitget.uta.broker.sub-list","{}");
    eq(broker,R"({"data":{"subList":[{"subUid":"11"},{"subUid":"7"}]}})","7");
    end(broker,R"({"data":{"subList":[]}})");
    check(!read_cursor(broker,R"({"data":{"subList":[{}]}})"),"broker missing subUid");
    auto p2p=prepare("bitget.uta.p2p.all-orders","{}");
    eq(p2p,R"({"data":{"nextId":"ORD123"}})","ORD123");end(p2p,R"({"data":{"nextId":""}})");
    check(!read_cursor(p2p,R"({"data":{"nextId":123}})"),"p2p wrong cursor type");
}
void replay_public_evidence(const cat::MultiRevision& snapshot,const fs::path& root){
    const auto dir=root.parent_path()/"tests/unit/fixtures/bitget/live-r8";
    auto report=qxs::parse_json(read(dir/"report.json"));check(report.has_value(),"public evidence report");
    const auto& rows=report->as_object().at("results").as_array();check(rows.size()==19,"19 raw samples");
    const auto txt=[](const bj::object& o,const char* field){const auto& s=o.at(field).as_string();return std::string(s.data(),s.size());};
    for(const auto& item:rows){
        const auto& row=item.as_object();auto op=snapshot.resolve(txt(row,"id"));check(op.has_value(),"live evidence resolve");
        const auto raw=read(dir/(txt(row,"case")+".raw"));auto parsed=qxs::parse_json(raw);check(parsed.has_value(),"exact live JSON");
        const auto http=static_cast<unsigned>(row.at("http_status").as_int64());
        const auto start=ex::Clock::now();const auto wall=std::chrono::system_clock::now();
        auto result=ex::inspect_response(*op,ex::WireResponse{http,{{"Content-Type","application/json"}},raw,0L},2U*1024U*1024U,start,start,wall,wall);
        const auto expected=txt(row,"expected_status");check(std::string(g::wire_name(result.result.status))==expected,"native replay classification");
        check(result.result.payload&&result.result.payload->raw==raw&&result.result.payload->json_valid,"native exact RAW preservation");
        if(http==200)check(op->revision->validate_response(txt(row,"id"),"success",*parsed)==cat::Verdict::valid,"native success schema");
    }
    auto negative_responses=qxs::parse_json(read(dir/"negative.json"));check(negative_responses.has_value(),"negative response fixtures");
    check(negative_responses->as_array().size()==31,"31 negative response fixtures");
    for(const auto& value:negative_responses->as_array()){
        const auto& row=value.as_object();const auto id=txt(row,"id");auto op=snapshot.resolve(id);check(op.has_value(),"negative resolve");
        check(op->revision->validate_response(id,"success",row.at("payload"))==cat::Verdict::invalid,"native invalid payload rejected");
        const auto start=ex::Clock::now();const auto wall=std::chrono::system_clock::now();
        auto result=ex::inspect_response(*op,ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(row.at("payload")),0L},2U*1024U*1024U,start,start,wall,wall);
        check(result.result.status==g::Status::schema_mismatch,"native mismatch classification");
    }
}
void r10_response_negatives(const cat::MultiRevision& snapshot,const fs::path& root){
    qxs::JsonLimits limits;limits.max_bytes=2U*1024U*1024U;limits.max_depth=32;limits.max_nodes=65536U;
    auto rows=qxs::parse_json(read(root.parent_path()/"tests/unit/fixtures/bitget/r10-negative-response.json"),limits);
    check(rows&&rows->is_array()&&rows->as_array().size()==224U,"r10 negative response fixtures");
    for(const auto& row:rows->as_array()){
        const auto& object=row.as_object();const auto& text=object.at("id").as_string();
        const std::string_view id(text.data(),text.size());auto op=snapshot.resolve(id);check(op.has_value(),"r10 negative resolve");
        check(op->revision->validate_response(id,"success",object.at("payload"))==cat::Verdict::invalid,id);
    }
}

// Реальный SQLite journal с fake upstream: ACK не является terminal outcome.
void write_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    constexpr auto place="bitget.uta.trade.place-order", cancel="bitget.uta.trade.cancel-order";
    constexpr auto params=R"({"category":"SPOT","symbol":"BTCUSDT","qty":"0.0001","side":"buy","orderType":"limit","price":"10000"})";
    const auto place_op=snapshot.resolve(place),cancel_op=snapshot.resolve(cancel);check(place_op&&cancel_op,"write operations");
    for(const auto* operation:{place,cancel}){
        auto resolved=snapshot.resolve(operation);check(resolved&&contracts.at(operation).matches(*resolved),"static write identity");
        check(contracts.at(operation).bind_write&&contracts.at(operation).reconciliation,"durable write contract");
        const auto stem=operation==std::string_view(place)?"private-trade-place-order":"private-trade-cancel-order";
        auto request=cat::prepare_private_http(*resolved->revision,operation,read(examples/(std::string(stem)+".request.json")));
        check(request&&request->method==cat::Method::post&&!request->body.empty(),"native write preparation");
        auto response=qxs::parse_json(read(examples/(std::string(stem)+".success.json")));
        check(response&&resolved->revision->validate_response(operation,"success",*response)==cat::Verdict::valid,"official write response schema");
    }
    const ac::CommandScope scope{"reader","bitget","uta-v3","sub","live","stable-command"};
    auto first=cat::prepare_private_http(*place_op->revision,place,params);check(first.has_value(),"prepare stable ID");
    auto ref=contracts.at(place).bind_write(*first,scope,"101");check(ref&&ref->starts_with("p.SPOT."),"reference format");
    auto second=cat::prepare_private_http(*place_op->revision,place,first->body);check(second.has_value(),"prepare explicit stable ID");
    auto ref2=contracts.at(place).bind_write(*second,scope,"101");check(ref2&&*ref2==*ref&&first->body==second->body,"canonical identical explicit or generated ID");
    // Входной порядок полей не должен менять байты команды. clientOid
    // в каталоге расположен между category и orderType, а не в конце.
    const auto parsed=qxs::parse_json(first->body);check(parsed&&parsed->is_object(),"bound JSON");
    const auto& fields=parsed->as_object();
    bj::object reversed;
    for(auto it=fields.end();it!=fields.begin();){--it;reversed.emplace(it->key(),it->value());}
    auto reordered=cat::prepare_private_http(*place_op->revision,place,bj::serialize(reversed));check(reordered.has_value(),"reordered input");
    auto ref3=contracts.at(place).bind_write(*reordered,scope,"101");
    check(ref3&&*ref3==*ref&&reordered->body==first->body,"canonical independent of input property order");
    auto again=contracts.at(place).bind_write(*first,scope,"101");
    check(again&&*again==*ref&&first->body==second->body,"bind_write is byte-idempotent");
    for(int scenario=0;scenario<6;++scenario){
        Temp tmp;auto admitted=policy(tmp,true,false,true,scenario!=3);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
        transport.allow_post=true;transport.permission="uta_trade";transport.perm_type=scenario==2?"read-only":"read-and-write";
        transport.lose_ack=scenario==1;
        auto journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"durable journal open");
        const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"write clock identity");
        check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"write clock seed");
        ac::PrivateExecutor executor(slot,clock,limiter,transport,scenario==4?nullptr:journal->get(),{},0);
        const auto invoke=[&](std::string_view operation,std::string cmd,std::string arguments){auto resolved=snapshot.resolve(operation);check(resolved.has_value(),"resolve command");
            return executor.execute(ac::PrivateInvocation{*resolved,admitted,"reader","sub-ref",std::move(cmd),std::move(arguments)},contracts.at(std::string(operation)),{ex::Clock::now()+5s,{}});};
        if(scenario==5){auto rejected=invoke(place,"wrong-id",R"({"category":"SPOT","symbol":"BTCUSDT","qty":"0.0001","side":"buy","orderType":"limit","price":"10000","clientOid":"wrong"})");check(rejected.result.status==g::Status::invalid_request&&transport.paths.empty(),"wrong ID denied before proof");continue;}
        auto sent=invoke(place,"place-command",params);
        if(scenario>=2){check(transport.posted==0U&&!sent.result.payload,"denied command not sent");if(scenario>=3)check(transport.paths.empty(),"no proof without recovery grant/journal");continue;}
        check(sent.result.status==g::Status::unknown_outcome&&sent.command_state==g::CommandState::unknown_outcome&&transport.posted==1U&&!sent.result.payload,"ACK/timeout uncertain; one POST");
        auto pending=(*journal)->recovery_page("",100);check(pending&&pending->size()==1U,"durable pending command");
        const auto recover=[&](const ac::RecoveryCommand& item){return executor.reconcile(item,snapshot,contracts,{ex::Clock::now()+5s,{}});};
        transport.wrong_echo=true;auto mismatch=recover(pending->front());check(mismatch&&*mismatch==g::CommandState::unknown_outcome,"mismatched order not terminal");
        transport.wrong_echo=false;auto confirmed=recover(pending->front());check(confirmed&&*confirmed==g::CommandState::confirmed,"exact order confirmed by read");
        const auto dispatched=transport.paths.size();
        auto repeated=invoke(place,"place-command",params);check(repeated.command_state==g::CommandState::confirmed&&transport.paths.size()==dispatched,"same command never replays proof or POST");
        if(scenario==1){
            // Включая восстановленный после timeout ордер: явно переданный
            // стабильный идентификатор не создаёт новый fingerprint/POST.
            auto explicit_params=qxs::parse_json(params);check(explicit_params&&explicit_params->is_object(),"explicit replay JSON");
            explicit_params->as_object()["clientOid"]=transport.placed_oid;
            auto explicit_replay=invoke(place,"place-command",bj::serialize(*explicit_params));
            check(explicit_replay.result.status==g::Status::ok&&explicit_replay.command_state==g::CommandState::confirmed&&transport.posted==1U,"explicit ID replay uses the same durable ticket");
        }
        if(scenario==0){
            auto conflict=invoke(place,"place-command",R"({"category":"SPOT","symbol":"BTCUSDT","qty":"0.0002","side":"buy","orderType":"limit","price":"10000"})");check(conflict.result.status==g::Status::command_conflict&&transport.posted==1U,"different payload conflicts");
            check(transport.paths.size()==dispatched,"conflict requires no proof");
            auto cancelled=invoke(cancel,"cancel-command",R"({"category":"SPOT","orderId":"111111111111111111"})");check(cancelled.command_state==g::CommandState::unknown_outcome&&transport.posted==2U,"cancel ACK uncertain");
            auto cancellation=(*journal)->recovery_page("",100);check(cancellation&&cancellation->size()==1U,"durable cancel");
            auto live=recover(cancellation->front());check(live&&*live==g::CommandState::unknown_outcome,"live order not cancelled");
            transport.order_status="cancelled";auto done=recover(cancellation->front());check(done&&*done==g::CommandState::confirmed&&transport.posted==2U,"cancel terminal read; no replay");
        }
    }
}
void r11_response_negatives(const cat::MultiRevision& snapshot,const fs::path& root){
    qxs::JsonLimits limits;limits.max_bytes=2U*1024U*1024U;limits.max_depth=32;limits.max_nodes=65536U;
    auto rows=qxs::parse_json(read(root.parent_path()/"tests/unit/fixtures/bitget/r11-negative-response.json"),limits);
    check(rows&&rows->is_array()&&rows->as_array().size()==128U,"r11 negative response fixtures");
    for(const auto& row:rows->as_array()){
        const auto& object=row.as_object();const auto& text=object.at("id").as_string();const std::string_view id(text.data(),text.size());
        auto op=snapshot.resolve(id);check(op.has_value(),"r11 negative resolve");
        check(op->revision->validate_response(id,"success",object.at("payload"))==cat::Verdict::invalid,id);
    }
}

// Специализированные чтения: проверка точного права, master UID и read POST.
void r12_cases(const cat::MultiRevision& snapshot,const fs::path& root,const fs::path& examples,const ac::PrivateContracts& contracts){
    const char* ids[]={"bitget.uta.account.max-open-available","bitget.uta.trade.grid.validate","bitget.uta.trade.grid.validate-neutral"};
    const char* stems[]={"private-account-max-open-available","private-trade-grid-validate","private-trade-grid-validate-neutral"};
    const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"r12 time");
    for(std::size_t n=0;n<3U;++n){
        const auto op=snapshot.resolve(ids[n]);check(op.has_value(),ids[n]);
        const auto& contract=contracts.at(ids[n]);
        check(contract.matches(*op)&&contract.method==cat::Method::post&&contract.effect==g::Effect::read&&!contract.bind_write&&!contract.reconciliation&&!op->operation->safe_read_retry,"r12 read POST boundary");
        const auto params=read(examples/(std::string(stems[n])+".request.json"));
        const auto response=qxs::parse_json(read(examples/(std::string(stems[n])+".success.json")));
        check(response&&op->revision->validate_response(ids[n],"success",*response)==cat::Verdict::valid,"r12 read POST schema");
        auto prepared=cat::prepare_private_http(*op->revision,ids[n],params);
        check(prepared&&prepared->method==cat::Method::post&&!prepared->body.empty()&&prepared->query.empty(),"r12 prepare read POST");
        check(!cat::prepare_public_http(*op->revision,ids[n],params),"r12 read POST not public");
        auto signed_request=bg::sign_rest(*prepared,qxs::encoding::bytes(material),{1700000000000LL,1ms});
        check(signed_request&&signed_request->body==prepared->body,"r12 body unchanged by signing");
        prepared->path="/api/v3/trade/place-order";
        check(!bg::sign_rest(*prepared,qxs::encoding::bytes(material),{1700000000000LL,1ms}),"r12 read POST cannot sign a write path");
        for(int scenario=0;scenario<5;++scenario){
            Temp tmp;auto admitted=policy(tmp,scenario!=4);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
            transport.permission="uta_trade";transport.perm_type=scenario==2?"read-only":"read-and-write";transport.allow_post=true;transport.lose_ack=scenario==1;
            check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"r12 clock seed");
            // No journal is passed: calculation must not be a financial write.
            ac::PrivateExecutor executor(slot,clock,limiter,transport,nullptr,{},2);
            auto result=executor.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref",scenario==3?"unexpected-command":"",params},contract,{ex::Clock::now()+5s,{}});
            const bool permitted=scenario==0||scenario==1||(scenario==2&&n==0);
            if(permitted){
                check(result.result.status==(scenario==1?g::Status::timeout:g::Status::ok),"r12 read POST status");
                check(transport.posted==1U&&transport.paths.size()==2U&&!result.command_state,"r12 no retry or journal state");
            }else{
                check(result.result.status==(scenario==3?g::Status::invalid_request:g::Status::access_denied),"r12 read POST denial");
                check(transport.posted==0U&&transport.paths.size()==(scenario==2?1U:0U),"r12 deny before POST");
            }
        }
    }
    for(int scenario=0;scenario<4;++scenario){
        const bool master=scenario==1||scenario==3;
        Temp tmp;auto admitted=policy(tmp,scenario!=3,master);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
        if(master){transport.uid="100";transport.parent="";}
        // Unknown upstream permission is NOT mapped to a fabricated claim.
        transport.permission="specialized-not-enumerated";
        check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"r12 specialized clock");
        ac::PrivateExecutor executor(slot,clock,limiter,transport,nullptr,{},0);
        const auto* id=scenario==2?"bitget.uta.p2p.balance":"bitget.uta.affiliate.customer-asset";
        auto op=snapshot.resolve(id);check(op.has_value(),id);
        auto result=executor.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref",{},scenario==2?R"({"token":"USDT"})":"{}"},contracts.at(id),{ex::Clock::now()+5s,{}});
        const bool allowed=scenario==1||scenario==2;
        check(result.result.status==(allowed?g::Status::ok:g::Status::access_denied),"r12 exact ACL and master identity");
        check(transport.paths.size()==(allowed?2U:scenario==3?0U:1U),"r12 no upstream send after denied proof");
    }
    qxs::JsonLimits limits;limits.max_bytes=2U*1024U*1024U;limits.max_depth=32;limits.max_nodes=65536U;
    auto requests=qxs::parse_json(read(root.parent_path()/"tests/unit/fixtures/bitget/r12-negative-request.json"),limits);
    check(requests&&requests->is_array()&&requests->as_array().size()==420U,"r12 negative request fixtures");
    for(const auto& row:requests->as_array()){
        const auto& o=row.as_object();const auto& text=o.at("id").as_string();const std::string_view id(text.data(),text.size());
        auto op=snapshot.resolve(id);check(op.has_value(),id);
        check(!cat::prepare_private_http(*op->revision,id,bj::serialize(o.at("params"))),id);
    }
    auto responses=qxs::parse_json(read(root.parent_path()/"tests/unit/fixtures/bitget/r12-negative-response.json"),limits);
    check(responses&&responses->is_array()&&responses->as_array().size()==200U,"r12 negative response fixtures");
    for(const auto& row:responses->as_array()){
        const auto& o=row.as_object();const auto& text=o.at("id").as_string();const std::string_view id(text.data(),text.size());
        auto op=snapshot.resolve(id);check(op.has_value(),id);
        check(op->revision->validate_response(id,"success",o.at("payload"))==cat::Verdict::invalid,id);
    }
}

// Реальный executor, настоящий durable SQLite journal, без сетевых обращений.
class BatchFake final:public ex::Transport {
public:
    std::map<std::string,std::string,std::less<>> symbols;
    std::vector<std::string> ordered_ids;
    std::size_t posts=0,reads=0;
    bool lose_ack=true,read_only=false,cancelled=false;
    std::string mismatch;
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        const bool post=p.method==cat::Method::post;
        const auto timestamp=header(p,"ACCESS-TIMESTAMP");
        const auto preimage=timestamp+(post?"POST":"GET")+p.target()+p.body;
        auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,qxs::encoding::bytes("fixture-secret"),qxs::encoding::bytes(preimage));
        check(mac.has_value(),"batch HMAC");auto signature=qxs::encoding::base64_encode(*mac);
        check(signature&&*signature==header(p,"ACCESS-SIGN"),"batch exact wire signature");
        bj::value data;
        if(p.path=="/api/v3/account/info")data=bj::object{{"userId","101"},{"parentId","100"},{"permType",read_only?"read-only":"read-and-write"},{"permissions",bj::array{"uta_trade"}}};
        else if(post){
            check(p.path=="/api/v3/trade/place-batch"||p.path=="/api/v3/trade/cancel-batch","batch exact path");
            check(p.content_type=="application/json"&&p.query.empty(),"batch exact content type");
            const auto body=qxs::parse_json(p.body);check(body&&body->is_array(),"wire root array");
            ++posts;ordered_ids.clear();bj::array ack;
            for(const auto& item:body->as_array()){
                const auto& row=item.as_object();
                const auto* oid=row.if_contains("clientOid");const auto& text=(oid?*oid:row.at("orderId")).as_string();
                const std::string id(text.data(),text.size());const auto& sym=row.at("symbol").as_string();
                symbols.insert_or_assign(id,std::string(sym.data(),sym.size()));ordered_ids.push_back(id);
                ack.emplace_back(bj::object{{"clientOid",oid?id:""},{"orderId","999"}});
            }
            if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            data=std::move(ack);
        }else{
            check(p.path=="/api/v3/trade/order-info","batch recovery read only");++reads;
            const bool client=p.query.starts_with("clientOid=");
            check(client||p.query.starts_with("orderId="),"batch selector");
            const std::string id=p.query.substr(p.query.find('=')+1U);
            const auto it=symbols.find(id);check(it!=symbols.end(),"batch exact selector value");
            data=bj::object{{"clientOid",client?id:""},{"orderId",client?"999":id},{"category","SPOT"},
                {"symbol",id==mismatch?"WRONGUSDT":it->second},{"orderStatus",cancelled?"cancelled":"live"}};
        }
        auto body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",std::move(data)}});
        done(ex::WireResponse{200,{{"Content-Type","application/json"}},std::move(body),0L});return {};
    }
    void request_stop()noexcept override{}
};
void r13_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    const std::string place="bitget.uta.trade.place-batch",cancel="bitget.uta.trade.cancel-batch",fee="bitget.uta.p2p.fee-simulate";
    const auto prepare=[&](const std::string& id,std::string_view input){const auto op=snapshot.resolve(id);check(op.has_value(),"r13 resolve");return cat::prepare_private_http(*op->revision,id,input);};
    const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"r13 clock op");
    for(const auto& [id,stem]:std::vector<std::pair<std::string,std::string>>{{place,"private-trade-place-batch"},{cancel,"private-trade-cancel-batch"},{fee,"private-p2p-fee-simulate"}}){
        const auto op=snapshot.resolve(id);check(op&&contracts.at(id).matches(*op),"r13 exact adapter");
        auto p=prepare(id,read(examples/(stem+".request.json")));check(p.has_value(),"r13 prepare fixture");
        auto response=qxs::parse_json(read(examples/(stem+".success.json")));check(response&&op->revision->validate_response(id,"success",*response)==cat::Verdict::valid,"r13 official response");
        const auto wire=qxs::parse_json(p->body);check(wire&&(id==fee?wire->is_object():wire->is_array()),"r13 wire shape");
        check(!cat::prepare_public_http(*op->revision,id,read(examples/(stem+".request.json"))),"r13 never public");
    }
    check(!prepare(place,"[]")&&!prepare(place,R"({"orders":[]})"),"batch invalid IPC shape");
    check(!prepare(place,R"({"orders":[{"category":"SPOT","symbol":"BTCUSDT","qty":"0","side":"buy","orderType":"market"}]})"),"batch invalid amount");
    check(!prepare(place,R"({"orders":[{"category":"SPOT","symbol":"BTCUSDT","qty":"1","side":"buy","orderType":"limit"}]})"),"batch limit price required");
    check(!prepare(cancel,R"({"orders":[{"category":"SPOT","symbol":"BTCUSDT","orderId":"1","clientOid":"2"}]})"),"batch ambiguous selector");
    check(!prepare(cancel,R"({"orders":[{"category":"SPOT","symbol":"BTCUSDT","orderId":"1"},{"category":"SPOT","symbol":"ETHUSDT","orderId":"1"}]})"),"batch duplicate order ID");
    check(!prepare(cancel,R"({"orders":[{"category":"SPOT","symbol":"BTCUSDT","orderId":"1"},{"category":"USDT-FUTURES","symbol":"ETHUSDT","orderId":"2"}]})"),"batch mixed category");
    check(!prepare(fee,R"({"token":"USDT","fiat":"CNY","side":"sell","marketType":"public","amount":"0"})"),"fee positive amount");
    bj::array rows;
    for(std::size_t i=0;i<20U;++i)rows.emplace_back(bj::object{{"category","SPOT"},{"symbol",i%2U==0U?"BTCUSDT":"ETHUSDT"},{"qty","1"},{"side","buy"},{"orderType","limit"},{"price","100"}});
    const auto params=bj::serialize(bj::object{{"orders",rows}});
    rows.push_back(rows.front());check(!prepare(place,bj::serialize(bj::object{{"orders",rows}})),"batch max 20");
    ac::CommandScope scope{"reader","bitget","uta-v3","sub","live","batch-command"};
    auto prepared=prepare(place,params);check(prepared.has_value(),"20 item batch");
    auto reference=contracts.at(place).bind_write(*prepared,scope,"101");check(reference&&reference->size()>128U&&reference->size()<=ac::reconciliation_reference_limit,"bounded long recovery metadata");
    auto refs=contracts.at(place).reconciliation->expand_references(*reference);check(refs&&refs->size()==20U,"20 recovery references");
    auto original=prepared->body;auto again=contracts.at(place).bind_write(*prepared,scope,"101");check(again&&*again==*reference&&prepared->body==original,"batch stable binding");
    auto bound=qxs::parse_json(original);check(bound&&bound->is_array(),"canonical array");bj::array reversed;
    for(const auto& item:bound->as_array()){
        std::vector<std::pair<std::string,bj::value>> keys;
        for(const auto& kv:item.as_object())keys.emplace_back(std::string(kv.key().data(),kv.key().size()),kv.value());
        bj::object obj;for(auto it=keys.rbegin();it!=keys.rend();++it)obj.emplace(it->first,it->second);reversed.push_back(std::move(obj));
    }
    auto explicit_p=prepare(place,bj::serialize(bj::object{{"orders",reversed}}));check(explicit_p.has_value(),"explicit batch prepare");
    auto explicit_ref=contracts.at(place).bind_write(*explicit_p,scope,"101");check(explicit_ref&&*explicit_ref==*reference&&explicit_p->body==original,"explicit IDs and reverse key order identical");
    reversed.front().as_object()["clientOid"]="wrong";
    auto wrong=prepare(place,bj::serialize(bj::object{{"orders",reversed}}));check(wrong&&!contracts.at(place).bind_write(*wrong,scope,"101"),"wrong generated child ID rejected");
    check(!contracts.at(cancel).reconciliation->expand_references(*reference),"place reference cannot reconcile cancel");
    check(!contracts.at(place).reconciliation->expand_references(*reference+"_"+refs->front()),"duplicate recovery reference rejected");
    Temp tmp;auto admitted=policy(tmp,true,false,true);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;BatchFake transport;
    check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"batch clock");
    const auto journal_path=tmp.root/"commands.sqlite";
    auto journal=ac::CommandJournal::open(journal_path);check(journal.has_value(),"batch journal");
    const auto invoke=[&](ac::PrivateExecutor& executor,const std::string& op,std::string cmd,const std::string& input){auto resolved=snapshot.resolve(op);check(resolved.has_value(),"batch invocation");return executor.execute(ac::PrivateInvocation{*resolved,admitted,"reader","sub-ref",std::move(cmd),input},contracts.at(op),{ex::Clock::now()+10s,{}});};
    {
        ac::PrivateExecutor executor(slot,clock,limiter,transport,journal->get(),{},0);
        auto sent=invoke(executor,place,"batch-command",params);check(sent.command_state==g::CommandState::unknown_outcome&&transport.posts==1U,"batch timeout single send");
        auto pending=(*journal)->recovery_page("",100);check(pending&&pending->size()==1U&&pending->front().reconciliation_ref==*reference,"durable full batch reference");
    }
    journal->reset();journal=ac::CommandJournal::open(journal_path);check(journal.has_value(),"batch journal reopen");
    ac::PrivateExecutor executor(slot,clock,limiter,transport,journal->get(),{},0);
    auto pending=(*journal)->recovery_page("",100);check(pending&&pending->size()==1U,"recover batch after restart");
    transport.mismatch=transport.ordered_ids.back();
    auto state=executor.reconcile(pending->front(),snapshot,contracts,{ex::Clock::now()+10s,{}});
    check(state&&*state==g::CommandState::unknown_outcome&&transport.reads==20U,"19 correct and one wrong symbol not terminal");
    // New limiter avoids consuming another 20 reads in the same one-second window.
    ex::RateLimiter second_limiter;ac::PrivateExecutor recovery(slot,clock,second_limiter,transport,journal->get(),{},0);
    transport.mismatch.clear();state=recovery.reconcile(pending->front(),snapshot,contracts,{ex::Clock::now()+10s,{}});
    check(state&&*state==g::CommandState::confirmed&&transport.posts==1U&&transport.reads==40U,"all 20 exact orders confirmed");
    auto replay=invoke(recovery,place,"batch-command",params);check(replay.command_state==g::CommandState::confirmed&&transport.posts==1U,"batch replay no POST");
    auto changed=qxs::parse_json(params);changed->as_object().at("orders").as_array().front().as_object()["qty"]="2";
    auto conflict=invoke(recovery,place,"batch-command",bj::serialize(*changed));check(conflict.result.status==g::Status::command_conflict&&transport.posts==1U,"changed batch payload conflict");
    // Mixed selector types in distinct entries are documented.
    const std::string cancel_params=R"({"orders":[{"category":"SPOT","symbol":"BTCUSDT","orderId":"123"},{"category":"SPOT","symbol":"ETHUSDT","clientOid":"abc"}]})";
    transport.lose_ack=false;auto ack=invoke(recovery,cancel,"cancel-batch-command",cancel_params);check(ack.command_state==g::CommandState::unknown_outcome&&transport.posts==2U,"batch ACK never terminal");
    auto cancels=(*journal)->recovery_page("",100);check(cancels&&cancels->size()==1U,"cancel batch durable");
    ex::RateLimiter third_limiter;ac::PrivateExecutor cancellation(slot,clock,third_limiter,transport,journal->get(),{},0);
    state=cancellation.reconcile(cancels->front(),snapshot,contracts,{ex::Clock::now()+10s,{}});check(state&&*state==g::CommandState::unknown_outcome,"live order not cancelled");
    transport.cancelled=true;state=cancellation.reconcile(cancels->front(),snapshot,contracts,{ex::Clock::now()+10s,{}});check(state&&*state==g::CommandState::confirmed&&transport.posts==2U,"both cancelled exact selectors");
    // P2P simulation needs a provider RW key but no local trade grant/journal.
    for(int scenario=0;scenario<3;++scenario){
        Temp fee_tmp;auto p=policy(fee_tmp);ac::PolicySlot fee_slot(p);ex::RateLimiter fee_limiter;Fake fake(examples);fake.allow_post=true;fake.perm_type=scenario==0?"read-only":"read-and-write";fake.lose_ack=scenario==2;
        ac::PrivateExecutor fee_exec(fee_slot,clock,fee_limiter,fake,nullptr,{},2);
        auto resolved=snapshot.resolve(fee);auto result=fee_exec.execute(ac::PrivateInvocation{*resolved,p,"reader","sub-ref",{},read(examples/"private-p2p-fee-simulate.request.json")},contracts.at(fee),{ex::Clock::now()+5s,{}});
        check(result.result.status==(scenario==0?g::Status::access_denied:scenario==1?g::Status::ok:g::Status::timeout),"fee RW proof or one-shot result");
        check(fake.posted==(scenario==0?0U:1U)&&!result.command_state,"fee no journal and no retry");
    }
}
void r13_revision_replay(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    const std::string id="bitget.uta.trade.place-order",params=R"({"category":"SPOT","symbol":"BTCUSDT","qty":"1","side":"buy","orderType":"limit","price":"100"})";
    const auto resolved=snapshot.resolve(id);check(resolved.has_value(),"legacy command resolve");
    const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"legacy clock");
    for(const std::string& revision:std::vector<std::string>{"bitget-2026-12-13-r11","bitget-2026-12-13-r12","bitget-2026-12-13-r13","bitget-2026-12-13-r14","bitget-2026-12-14-r15","bitget-2026-12-14-r16","bitget-2026-12-14-r17","bitget-2026-12-14-r18","bitget-2026-12-14-r19","bitget-2026-12-15-r20"}){
        Temp tmp;auto p=policy(tmp,true,false,true);ac::PolicySlot slot(p);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);transport.allow_post=true;transport.permission="uta_trade";transport.perm_type="read-and-write";
        check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"legacy clock seed");
        auto journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"legacy journal");
        ac::CommandScope scope{"reader","bitget","uta-v3","sub","live","legacy-command"};
        auto prepared=cat::prepare_private_http(*resolved->revision,id,params);check(prepared.has_value(),"legacy prepared");
        const auto ref=contracts.at(id).bind_write(*prepared,scope,"101");check(ref.has_value(),"legacy ref");
        // Independent legacy serialization vector from accepted r11/r12.
        std::string bytes;
        const auto append=[&](std::string_view value){bytes+=std::to_string(value.size())+":"+std::string(value);};
        for(const std::string_view value:{std::string_view("qxg-private-http-v1"),std::string_view(id),std::string_view("bitget"),std::string_view("uta-v3"),std::string_view(revision),std::string_view("live")})append(value);
        append(std::to_string(static_cast<int>(g::Effect::write)));append(std::to_string(static_cast<int>(cat::Method::post)));
        append(prepared->origin);append(prepared->path);append(prepared->query);append(prepared->body);append(prepared->content_type);append("0");append(*ref);
        auto admission=(*journal)->begin(scope,bytes,{},id,*ref,revision,"101","master");check(admission&&admission->dispatch,"seed legacy intent");
        auto saved=(*journal)->finish(admission->ticket,g::CommandState::confirmed);check(saved&&*saved==g::CommandState::confirmed,"seed legacy terminal");
        ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);
        auto replay=exec.execute(ac::PrivateInvocation{*resolved,p,"reader","sub-ref","legacy-command",params},contracts.at(id),{ex::Clock::now()+5s,{}});
        check(replay.command_state==g::CommandState::confirmed&&transport.posted==0U,"legacy exact replay without POST");
        auto changed=exec.execute(ac::PrivateInvocation{*resolved,p,"reader","sub-ref","legacy-command",R"({"category":"SPOT","symbol":"BTCUSDT","qty":"2","side":"buy","orderType":"limit","price":"100"})"},contracts.at(id),{ex::Clock::now()+5s,{}});
        check(changed.result.status==g::Status::command_conflict&&transport.posted==0U,"legacy changed payload still conflict");
    }
}

// Stock+ uses exact same private compiler and signer. Test all reviewed GETs.
void r14_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    const auto prepare=[&](const std::string& id,std::string_view params){const auto op=snapshot.resolve(id);check(op.has_value(),"r14 resolve");return cat::prepare_private_http(*op->revision,id,params);};
    for(const auto& [id,stem]:std::vector<std::pair<std::string,std::string>>{
        {"bitget.uta.stockplus.asset.account","private-stockplus-asset-account"},
        {"bitget.uta.stockplus.asset.cash-flow","private-stockplus-asset-cash-flow"},
        {"bitget.uta.stockplus.asset.stock-position","private-stockplus-asset-stock-position"},
        {"bitget.uta.stockplus.asset.transfer-records","private-stockplus-asset-transfer-records"},
        {"bitget.uta.stockplus.market.option-chain-info","private-stockplus-market-option-chain-info"},
        {"bitget.uta.stockplus.market.option-expiry-date","private-stockplus-market-option-expiry-date"},
        {"bitget.uta.stockplus.market.option-quote","private-stockplus-market-option-quote"},
        {"bitget.uta.stockplus.market.option-volume","private-stockplus-market-option-volume"},
        {"bitget.uta.stockplus.trade.max-purchase","private-stockplus-trade-max-purchase"},
        {"bitget.uta.stockplus.trade.history-executions","private-stockplus-trade-history-executions"},
        {"bitget.uta.stockplus.trade.history-orders","private-stockplus-trade-history-orders"},
        {"bitget.uta.stockplus.trade.order-detail","private-stockplus-trade-order-detail"},
        {"bitget.uta.stockplus.trade.today-executions","private-stockplus-trade-today-executions"},
        {"bitget.uta.stockplus.trade.today-orders","private-stockplus-trade-today-orders"},
        {"bitget.uta.stockplus.market.candlestick","private-stockplus-market-candlestick"},
        {"bitget.uta.stockplus.market.depth","private-stockplus-market-depth"},
        {"bitget.uta.stockplus.market.history-candlestick","private-stockplus-market-history-candlestick"},
        {"bitget.uta.stockplus.market.intraday","private-stockplus-market-intraday"},
        {"bitget.uta.stockplus.market.quote","private-stockplus-market-quote"},
        {"bitget.uta.stockplus.market.static","private-stockplus-market-static"},
        {"bitget.uta.stockplus.market.trade","private-stockplus-market-trade"}}){
        const auto op=snapshot.resolve(id);check(op&&contracts.at(id).matches(*op),id);
        const auto params=read(examples/(stem+".request.json"));const auto p=prepare(id,params);check(p&&p->body.empty(),id);
        const auto response=qxs::parse_json(read(examples/(stem+".success.json")));check(response&&op->revision->validate_response(id,"success",*response)==cat::Verdict::valid,id);
        check(!cat::prepare_public_http(*op->revision,id,params),"Stock+ never public");
        check(bg::sign_rest(*p,qxs::encoding::bytes(material),{1700000000000LL,1ms}).has_value(),"Stock+ signing");
    }
    const std::string orders="bitget.uta.stockplus.trade.today-orders";
    auto p=prepare(orders,R"({"status":["Filled","New"],"symbol":"AAPL.US"})");check(p.has_value(),"repeated status compile");
    auto signed_order=bg::sign_rest(*p,qxs::encoding::bytes(material),{1700000000000LL,1ms});check(signed_order&&signed_order->query=="status=Filled&status=New&symbol=AAPL.US","status canonical exact wire");
    check(!prepare(orders,R"({"status":["Filled","Filled"]})"),"duplicate status rejected");
    check(!prepare("bitget.uta.stockplus.market.depth",R"({"symbol":"AAPL.US,MSTR.US"})"),"single symbol only");
    check(!prepare("bitget.uta.stockplus.market.option-chain-info",R"({"symbol":"AAPL.US","expiryDate":"20260230"})"),"invalid calendar date");
    check(!prepare("bitget.uta.stockplus.asset.cash-flow",R"({"startTime":200,"endTime":100})"),"inverted seconds");
    check(!prepare("bitget.uta.stockplus.asset.transfer-records",R"({"limit":"0"})"),"zero limit");
    auto a=prepare("bitget.uta.stockplus.market.depth",R"({"symbol":"AAPL.US"})");auto b=prepare("bitget.uta.stockplus.market.option-volume",R"({"symbol":"AAPL.US"})");check(a&&b,"quote quota fixtures");
    ex::RateLimiter limiter;const auto now=ex::Clock::now();ex::QuotaContext q{"bitget","live","egress","101","sub","key-a",{},"master"};
    std::vector<std::uint64_t> tickets;
    for(int i=0;i<5;++i){auto r=limiter.reserve(q,i%2?a->charges:b->charges,now);check(r&&r->admitted,"five active requests");tickets.push_back(r->ticket);}
    q.credential="key-b";auto blocked=limiter.reserve(q,b->charges,now+2s);check(blocked&&!blocked->admitted&&blocked->pending,"sixth active blocked across keys/endpoints even after time");
    check(limiter.complete(tickets.front(),now+2s).has_value(),"physical completion");auto resumed=limiter.reserve(q,b->charges,now+2s+1ms);check(resumed&&resumed->admitted,"slot released after completion");
    ex::RateLimiter pacing;auto t=prepare("bitget.uta.stockplus.trade.order-detail",R"({"orderId":"123"})");check(t.has_value(),"trade quota fixture");auto first=pacing.reserve(q,t->charges,now);check(first&&first->admitted,"first trade read");check(pacing.complete(first->ticket,now).has_value(),"trade completion");auto early=pacing.reserve(q,t->charges,now+19ms);check(early&&!early->admitted,"20ms spacing");auto next=pacing.reserve(q,t->charges,now+20ms);check(next&&next->admitted,"20ms elapsed");
    for(const auto* id:{"bitget.uta.trade.place-batch","bitget.uta.trade.cancel-batch"})check(contracts.at(id).reconciliation->compatible_revisions.contains("bitget-2026-12-13-r13"),"previous batch revision recoverable");
    // Проверяем именно executor, а не только compiler: чужой UID, отсутствие
    // account.info grant и command_id у read не допускают Stock+ dispatch.
    const auto time=snapshot.resolve("bitget.uta.market.time");check(time.has_value(),"Stock+ clock");
    const auto op=snapshot.resolve(orders);check(op.has_value(),"Stock+ today orders resolve");
    for(int scenario=0;scenario<5;++scenario){
        Temp tmp;auto admitted=policy(tmp,scenario!=2);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limits;Fake transport(examples);
        transport.permission="stockplus-provider-specific";if(scenario==1)transport.uid="999";
        check(clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"Stock+ clock seed");
        ac::PrivateExecutor exec(slot,clock,limits,transport,nullptr,{},2);
        const auto result=exec.execute(ac::PrivateInvocation{*op,admitted,scenario==4?"wrong-principal":"reader","sub-ref",scenario==3?"unexpected":"",R"({"status":["Filled","New"]})"},contracts.at(orders),{ex::Clock::now()+5s,{}});
        check(result.result.status==(scenario==0?g::Status::ok:scenario==3?g::Status::invalid_request:g::Status::access_denied),"Stock+ identity and ACL");
        check(transport.paths.size()==(scenario==0?2U:scenario==1?1U:0U)&&transport.posted==0U&&!result.command_state,"Stock+ no unintended sends or intent");
    }
    auto transfer=prepare("bitget.uta.stockplus.asset.transfer-records",R"({"limit":"10"})");check(transfer.has_value(),"Stock+ transfer cursor prepare");
    auto raw=qxs::parse_json(read(examples/"private-stockplus-asset-transfer-records.success.json"));check(raw.has_value(),"Stock+ transfer example");
    auto cursor=cat::read_next_cursor(*transfer,*raw);check(cursor&&cursor->has_value()&&**cursor=="abc123","Stock+ cursor extraction");

}

// Реальный ACL и журнал, транспорт заменён детерминированным стендом без денег.
bj::object transfer_config(const Temp& tmp,bool recovery=true){
    const auto key=tmp.root/"credential";write_secret(key,material);
    bj::array grants;
    for(auto op:{info_id,"bitget.uta.account.settings","bitget.uta.account.deduct-info","bitget.uta.account.withdraw-address"})grants.push_back(bj::object{{"operation",op},{"account_ref","master-ref"},{"credential","master-key"},{"effect","read"}});
    if(recovery)grants.push_back(bj::object{{"operation","bitget.uta.account.sub-transfer-record"},{"account_ref","master-ref"},{"credential","master-key"},{"effect","read"}});
    grants.push_back(bj::object{{"operation","bitget.uta.account.transfer"},{"account_ref","master-ref"},{"credential","master-key"},{"effect","transfer"}});
    grants.push_back(bj::object{{"operation","bitget.uta.account.sub-transfer"},{"account_ref","master-ref"},{"credential","master-key"},{"effect","transfer"},{"transfer_pairs",bj::array{bj::object{{"from_uid","101"},{"to_uid","100"}}}}});
    for(auto op:{"bitget.uta.account.set-hold-mode","bitget.uta.account.set-repay-mode","bitget.uta.account.switch-deduct"})grants.push_back(bj::object{{"operation",op},{"account_ref","master-ref"},{"credential","master-key"},{"effect","admin"}});
    return {{"accounts",bj::array{bj::object{{"id","master"},{"master","master"},{"exchange","bitget"},{"uid","100"},{"profile","uta-v3"},{"environment","live"}},bj::object{{"id","sub"},{"master","master"},{"exchange","bitget"},{"uid","101"},{"profile","uta-v3"},{"environment","live"}},bj::object{{"id","sub2"},{"master","master"},{"exchange","bitget"},{"uid","102"},{"profile","uta-v3"},{"environment","live"}}}},
        {"account_refs",bj::array{bj::object{{"ref","master-ref"},{"account","master"}}}},
        {"credentials",bj::array{bj::object{{"id","master-key"},{"account","master"},{"generation",1},{"file",key.string()},{"effects",bj::array{"read","transfer","admin"}}}}},
        {"principals",bj::array{bj::object{{"id","reader"},{"uid",static_cast<std::uint32_t>(::geteuid())},{"grants",std::move(grants)}}}}};
}
class TransferFake final:public ex::Transport{
public:
    explicit TransferFake(fs::path root):root_(std::move(root)){}
    std::string permission="read-and-write",state="Successful",mutate;
    bool lose_ack=true,duplicate=false;
    unsigned posts=0,reads=0;bj::object sent;
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        const bool post=p.method==cat::Method::post;
        auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,qxs::encoding::bytes("fixture-secret"),qxs::encoding::bytes(header(p,"ACCESS-TIMESTAMP")+(post?"POST":"GET")+p.target()+p.body));
        check(mac.has_value(),"transfer MAC");auto encoded=qxs::encoding::base64_encode(*mac);check(encoded&&*encoded==header(p,"ACCESS-SIGN"),"transfer exact wire signature");
        bj::value data;
        if(post){++posts;auto parsed=qxs::parse_json(p.body);check(parsed&&parsed->is_object(),"transfer body");sent=parsed->as_object();if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            data=bj::object{{"transferId","123"},{"clientOid",sent.at("clientOid")}};
        }else{++reads;
            if(p.path=="/api/v3/account/info")data=bj::object{{"userId","100"},{"parentId",""},{"permType",permission},{"permissions",bj::array{"uta_mgt"}}};
            else if(p.path=="/api/v3/account/sub-transfer-record"){
                auto row=sent;row.erase("allowBorrow");row["transferId"]="123";row["status"]=state;row["amount"]="10.250000";
                if(!row.if_contains("fromUserId")){row["fromUserId"]="100";row["toUserId"]="100";}
                if(row.at("fromType")=="uta")row["fromType"]="unified";
                if(row.at("toType")=="uta")row["toType"]="unified";
                if(!mutate.empty())row[mutate]="999";
                bj::array rows{row};if(duplicate)rows.push_back(row);data=bj::object{{"list",std::move(rows)},{"cursor",""}};
                check(p.query.find("clientOid=")!=std::string::npos,"history exact client ID filter");
            }else if(p.path=="/api/v3/account/settings")data=bj::object{{"uid","100"},{"holdMode",state},{"repayMode",state}};
            else if(p.path=="/api/v3/account/deduct-info")data=bj::object{{"deduct",state}};
            else if(p.path=="/api/v3/account/withdraw-address"){done(ex::WireResponse{200,{{"Content-Type","application/json"}},read(root_/"private-account-withdraw-address.success.json"),0L});return {};}
            else throw std::runtime_error("unexpected account mutation path");
        }
        done(ex::WireResponse{200,{{"Content-Type","application/json"}},bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",std::move(data)}}),0L});return {};
    }
    void request_stop()noexcept override{}
private:fs::path root_;
};
void r15_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    for(const auto* leaf:{"transfer","sub-transfer","set-hold-mode","set-repay-mode","switch-deduct","withdraw-address"}){
        const auto id=std::string("bitget.uta.account.")+leaf;auto op=snapshot.resolve(id);check(op.has_value(),"r15 operation");const auto stem=std::string("private-account-")+leaf;
        auto req=cat::prepare_private_http(*op->revision,id,read(examples/(stem+".request.json")));check(req&&contracts.at(id).matches(*op),"r15 request and contract");
        auto response=qxs::parse_json(read(examples/(stem+".success.json")));check(response&&op->revision->validate_response(id,"success",*response)==cat::Verdict::valid,"r15 response");
        check(bg::sign_rest(*req,qxs::encoding::bytes(material),{1700000000000LL,1ms}).has_value(),"r15 signer");
    }
    for(int scenario=0;scenario<8;++scenario){
        Temp tmp;auto cfg=transfer_config(tmp,scenario!=4);auto& grants=cfg.at("principals").as_array()[0].as_object().at("grants").as_array();
        auto pair=std::ranges::find_if(grants,[](const auto& v){return v.as_object().at("operation")=="bitget.uta.account.sub-transfer";});check(pair!=grants.end(),"pair fixture");
        auto bad=cfg;for(auto& v:bad.at("principals").as_array()[0].as_object().at("grants").as_array())if(v.as_object().at("operation")=="bitget.uta.account.sub-transfer")v.as_object()["transfer_pairs"]=bj::array{bj::object{{"from_uid","999"},{"to_uid","100"}}};
        check(!ac::Policy::parse(bj::serialize(bad)),"unregistered UID denied");
        const auto path=tmp.root/"policy.json";write_secret(path,bj::serialize(cfg));auto loaded=ac::Policy::load(path);check(loaded.has_value(),"transfer policy load");auto admitted=std::make_shared<const ac::Policy>(std::move(*loaded));
        ac::PolicySlot slot(admitted);ac::SigningClock clock;auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"transfer clock");
        TransferFake transport(examples);transport.lose_ack=scenario!=1;if(scenario==5)transport.permission="read-only";
        auto journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"transfer journal");
        const std::string leaf=scenario==1?"transfer":"sub-transfer",id="bitget.uta.account."+leaf;auto params=read(examples/("private-account-"+leaf+".request.json"));auto op=snapshot.resolve(id);check(op.has_value(),"transfer resolve");
        if(scenario==2||scenario==3){auto v=qxs::parse_json(params);v->as_object()["fromUserId"]=scenario==2?"102":"100";v->as_object()["toUserId"]=scenario==2?"100":"101";params=bj::serialize(*v);}
        auto invoke=[&](std::string args){ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);return exec.execute(ac::PrivateInvocation{*op,admitted,"reader","master-ref","transfer-command",std::move(args)},contracts.at(id),{ex::Clock::now()+5s,{}});};
        auto result=invoke(params);
        if(scenario>=2&&scenario<=5){check(transport.posts==0U&&!result.command_state,"denied transfer no intent or POST");if(scenario!=5)check(transport.reads==0U,"denied before proof");continue;}
        check(result.command_state==g::CommandState::unknown_outcome&&transport.posts==1U,"transfer ACK/timeout uncertain");
        check(transport.sent.at("allowBorrow")=="no"&&transport.sent.at("clientOid").as_string().size()==32U,"bound transfer ID and no implicit borrow");
        journal->reset();journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"transfer journal reopen");auto pending=(*journal)->recovery_page("",100);check(pending&&pending->size()==1U,"transfer durable intent");
        auto recover=[&](){ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);return exec.reconcile(pending->front(),snapshot,contracts,{ex::Clock::now()+5s,{}});};
        if(scenario==6){auto& a=cfg.at("principals").as_array()[0].as_object().at("grants").as_array();auto it=std::ranges::find_if(a,[](const auto& v){return v.as_object().at("operation")=="bitget.uta.account.sub-transfer";});a.erase(it);write_secret(path,bj::serialize(cfg));auto next=ac::Policy::load(path);check(next&&admitted->reload_compatible(*next),"revoke grant");auto changed=std::make_shared<const ac::Policy>(std::move(*next));check(slot.publish(admitted,changed),"publish revoke");const auto reads=transport.reads;auto s=recover();check(s&&*s==g::CommandState::unknown_outcome&&transport.reads==reads,"revoked pair recovery denied");continue;}
        for(auto field:{"amount","coin","fromType","toUserId","clientOid"}){transport.mutate=field;auto s=recover();check(s&&*s==g::CommandState::unknown_outcome,"mismatched transfer evidence");}
        transport.mutate.clear();transport.duplicate=true;auto s=recover();check(s&&*s==g::CommandState::unknown_outcome,"duplicate transfer evidence");transport.duplicate=false;transport.state="Processing";s=recover();check(s&&*s==g::CommandState::unknown_outcome,"processing not terminal");
        transport.state=scenario==7?"Failed":"Successful";s=recover();auto expected=scenario==7?g::CommandState::rejected:g::CommandState::confirmed;check(s&&*s==expected,"exact terminal transfer evidence");
        check(invoke(params).command_state==expected&&transport.posts==1U,"transfer replay no POST");
        auto changed=qxs::parse_json(params);changed->as_object()["amount"]="11";check(invoke(bj::serialize(*changed)).result.status==g::Status::command_conflict&&transport.posts==1U,"transfer changed amount conflict");
    }
    for(auto leaf:{"set-hold-mode","set-repay-mode","switch-deduct"}){
        Temp tmp;auto cfg=transfer_config(tmp);auto path=tmp.root/"policy.json";write_secret(path,bj::serialize(cfg));auto p=ac::Policy::load(path);check(p.has_value(),"setting policy");auto admitted=std::make_shared<const ac::Policy>(std::move(*p));ac::PolicySlot slot(admitted);ac::SigningClock clock;auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"setting clock");TransferFake transport(examples);auto journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"setting journal");const auto id=std::string("bitget.uta.account.")+leaf;auto op=snapshot.resolve(id);check(op.has_value(),"setting resolve");
        ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);auto r=exec.execute(ac::PrivateInvocation{*op,admitted,"reader","master-ref","setting-command",read(examples/(std::string("private-account-")+leaf+".request.json"))},contracts.at(id),{ex::Clock::now()+5s,{}});check(r.command_state==g::CommandState::unknown_outcome&&transport.posts==1U,"setting uncertain");auto pending=(*journal)->recovery_page("",100);check(pending&&pending->size()==1U,"setting intent");auto s=exec.reconcile(pending->front(),snapshot,contracts,{ex::Clock::now()+5s,{}});check(s&&*s==g::CommandState::unknown_outcome,"wrong state not confirmed");transport.state=std::string(transport.sent.begin()->value().as_string());ex::RateLimiter again;ac::PrivateExecutor recovery(slot,clock,again,transport,journal->get(),{},0);s=recovery.reconcile(pending->front(),snapshot,contracts,{ex::Clock::now()+5s,{}});check(s&&*s==g::CommandState::confirmed&&transport.posts==1U,"observed target state only");
    }
}


// Реальные journal, подпись, ACL и transport dispatch. Upstream только fixture.
void external_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    // Historical external membership comes from the immutable release review
    // files, not from the current generated registration.
    std::set<std::string,std::less<>> r17,r18,r19,r20;
    for(const auto& [version,set]:std::array<std::pair<std::string_view,std::set<std::string,std::less<>>*>,4>{{{"r17",&r17},{"r18",&r18},{"r19",&r19},{"r20",&r20}}}){
        const auto text=read(examples.parent_path()/"research/contracts"/("rest-"+std::string(version)+"-review.json"));
        auto review=qxs::parse_json(text);check(review&&review->is_object(),"historical review");
        for(const auto& r:review->as_object().at("records").as_array())set->emplace(r.as_object().at("id").as_string().c_str());
    }
    r18.insert(r17.begin(),r17.end());r19.insert(r18.begin(),r18.end());r20.insert(r19.begin(),r19.end());
    const auto test=[&](const bg::reviewed::Reviewed& row){
        const std::string id(row.id),path(row.path);auto op=snapshot.resolve(id);check(op.has_value(),"r17 resolve");
        const auto& contract=contracts.at(id);check(contract.matches(*op)&&contract.external_reconciliation&&!contract.reconciliation,"explicit external rule");
        const bool fixed_loan=std::string_view(path).starts_with("/api/v3/account/fixed-loan/");
        if(fixed_loan)check(contract.external_compatible_revisions.empty(),"fixed loan has no legacy revision");
        else for(const auto* prior:{"bitget-2026-12-15-r24","bitget-2026-12-17-r25"})
            check(contract.external_compatible_revisions.contains(prior),"r24/r25 external command recovery");
        auto invalid=contract;invalid.evidence=[](const ex::Inspected&){return g::CommandState::confirmed;};check(!invalid.matches(*op),"contradictory terminal policy rejected");
        std::string stem="private-"+path.substr(std::string("/api/v3/").size());std::ranges::replace(stem,'/','-');
        const auto args=read(examples/(stem+".request.json")),reply=read(examples/(stem+".success.json"));
        auto prepared=cat::prepare_private_http(*op->revision,id,args);check(prepared.has_value(),id+" prepare");
        auto doc=qxs::parse_json(reply);check(doc&&op->revision->validate_response(id,"success",*doc)==cat::Verdict::valid,id+" response");
        check(!cat::prepare_public_http(*op->revision,id,args),"external command never public");
        const bool master=path!="/api/v3/account/sub-master-transfer"&&path!="/api/v3/account/withdrawal"&&(std::string_view(row.permission)=="uta_mgt_master_write"||std::string_view(row.permission)=="withdraw_master_write"||bool(contract.authorize_request));
        const auto configure=[&](Fake& transport){
            const std::string_view permission=row.permission;
            transport.permission=permission.starts_with("withdraw_")?"withdraw":(permission=="uta_trade_write"||permission=="uta_trade_master_write")?"uta_trade":permission=="copy_futures_order_write"?"copy_futures_order":permission=="uta_mgt_trade_write"?"combined":"uta_mgt";
            if(master){transport.uid="100";transport.parent.clear();}
        };
        for(const std::string& previous_revision:std::array<std::string,4>{"bitget-2026-12-14-r17","bitget-2026-12-14-r18","bitget-2026-12-14-r19","bitget-2026-12-15-r20"}){
            // Независимый wire fingerprint предыдущей принятой ревизии.
            // Проверяем точный старый intent, без повторного POST, а также
            // что новая операция r18 не объявлена совместимой с r17.
            const bool existed=(previous_revision.ends_with("r17")?r17:previous_revision.ends_with("r18")?r18:previous_revision.ends_with("r19")?r19:r20).contains(id);
            check(contract.external_compatible_revisions.contains(previous_revision)==existed,"explicit historical compatibility");
            Temp tmp;auto admitted=policy(tmp,true,master,false,true,true);ac::PolicySlot slot(admitted);ac::SigningClock clock;Fake transport(examples);
            configure(transport);
            transport.perm_type="read-and-write";transport.allow_post=true;transport.external_path=path;transport.external_reply=reply;
            auto journal=ac::CommandJournal::open(tmp.root/"previous.sqlite");check(journal.has_value(),"previous external journal");
            auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"previous external clock");
            const ac::CommandScope scope{"reader","bitget","uta-v3",master?"master":"sub","live","prior-external"};
            auto legacy=cat::prepare_private_http(*op->revision,id,args);check(legacy.has_value(),"legacy external prepared");
            const auto ref=contract.bind_write(*legacy,scope,transport.uid);check(ref.has_value(),"legacy external reference");
            std::string bytes;
            const auto append=[&](std::string_view v){bytes+=std::to_string(v.size())+":"+std::string(v);};
            for(const std::string_view v:{std::string_view("qxg-private-http-v1"),std::string_view(id),std::string_view("bitget"),std::string_view("uta-v3"),std::string_view(previous_revision),std::string_view("live")})append(v);
            append(std::to_string(static_cast<int>(contract.effect)));append(std::to_string(static_cast<int>(contract.method)));
            append(legacy->origin);append(legacy->path);append(legacy->query);append(legacy->body);append(legacy->content_type);append("0");append(*ref);
            auto intent=(*journal)->begin(scope,bytes,{},id,*ref,previous_revision,transport.uid,"master");check(intent&&intent->dispatch,"seed previous external intent");
            auto saved=(*journal)->finish(intent->ticket,g::CommandState::unknown_outcome);check(saved&&*saved==g::CommandState::unknown_outcome,"seed previous external unknown");
            ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);
            const auto replay=exec.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref","prior-external",args},contract,{ex::Clock::now()+5s,{}});
            check(replay.result.status==(existed?g::Status::unknown_outcome:g::Status::command_conflict)&&transport.posted==0U,"previous external fingerprint only for exact accepted operation");
        }
        for(int scenario=0;scenario<11;++scenario){
            // С отдельным grant trade и правильным provider permission
            // transfer все равно запрещен без явного local effect grant.
            if(scenario==8&&contract.effect!=g::Effect::transfer&&contract.effect!=g::Effect::withdraw)continue;
            if(scenario==9&&!contract.authorize_request)continue;
            if(scenario==10&&std::string_view(row.permission)!="uta_mgt_master_write"&&std::string_view(row.permission)!="uta_trade_master_write"&&std::string_view(row.permission)!="withdraw_master_write"&&std::string_view(row.permission)!="uta_mgt_master")continue;
            // Institutional bind explicitly accepts UTA management read key.
            if(scenario==3&&(path=="/api/v3/ins-loan/bind-uid"||contract.method==cat::Method::get))continue;
            Temp tmp;auto admitted=policy(tmp,scenario!=4,master&&scenario!=10,false,true,scenario!=5,scenario!=8,scenario!=9);ac::PolicySlot slot(admitted);ac::SigningClock clock;Fake transport(examples);
            transport.allow_post=true;configure(transport);if(scenario==10){transport.uid="101";transport.parent="100";}
            if(scenario==7)transport.permission="copy_futures_position";
            transport.perm_type=(scenario==3||path=="/api/v3/ins-loan/bind-uid"||contract.method==cat::Method::get)?"read-only":"read-and-write";transport.external_path=path;transport.external_reply=scenario==2?"{}":reply;transport.lose_ack=scenario==1;
            auto journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"r17 journal");
            auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"r17 clock");
            const auto invoke=[&](const std::string& params){ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,scenario==6?nullptr:journal->get(),{},0);
                return exec.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref","external-command",params},contract,{ex::Clock::now()+5s,{}});};
            if(scenario==0&&contract.authorize_request&&path!="/api/v3/account/sub-master-transfer"){
                auto wrong=qxs::parse_json(args);check(wrong&&wrong->is_object(),"scope fixture");auto& obj=wrong->as_object();
                if(obj.if_contains("targetUid"))obj["targetUid"]="999";
                else if(obj.if_contains("subUid"))obj["subUid"]="999";
                else if(obj.if_contains("fromUid"))obj["fromUid"]="999";
                else if(obj.if_contains("uid"))obj["uid"]="999";
                else if(obj.if_contains("address"))obj["address"]="999";
                else if(obj.at("uids").is_array())obj["uids"]=bj::array{"101","999"};
                else obj["uids"]="101,999";
                auto denied=invoke(bj::serialize(*wrong));check(denied.result.status==g::Status::access_denied&&transport.posted==0U&&transport.paths.empty(),"foreign UID denied before proof");
            }
            const auto r=invoke(args);
            if(scenario>=3){check(transport.posted==0U&&!r.result.payload,"r17 deny before POST");continue;}
            check(r.command_state==g::CommandState::unknown_outcome&&r.result.status==g::Status::unknown_outcome&&transport.posted==1U,id+" uncertain");
            check(bool(r.result.payload)==(scenario==0),"only valid ACK retained");
            if(scenario==0)check(r.result.payload->raw==reply,"exact ACK RAW");
            auto payload=qxs::parse_json(transport.external_sent_body);
            if(contract.method==cat::Method::get)check(transport.external_sent_body.starts_with("chain=ERC20&coin=USDT"),"exact signed deposit query");
            else check(payload&&(payload->is_object()||(path=="/api/v3/trade/batch-modify-order"&&payload->is_array())),"external sent JSON");
            if(path=="/api/v3/account/borrow"||path=="/api/v3/account/sub-master-transfer"||path=="/api/v3/trade/place-strategy-order"||path=="/api/v3/trade/place-reality-order")check(payload->as_object().at("clientOid").as_string().size()==32U,"stable ID");
            if(path=="/api/v3/earn/cashplus/subscribe")check(transport.external_sent_body.find("\"amount\":1.234567890123456789")!=std::string::npos&&payload->as_object().at("idempotentNo").as_string().size()==32U,"exact Cash+ number");
            if(fixed_loan){
                auto expected=qxs::parse_json(args);
                check(expected&&*payload==*expected&&!payload->as_object().if_contains("clientOid"),"exact fixed-loan wire without injected fields");
            }
            journal->reset();journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"r17 restart");
            auto pending=(*journal)->recovery_page("",100);check(pending&&pending->size()==1U,"r17 durable unknown");
            const auto before=transport.paths.size();ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);
            auto state=exec.reconcile(pending->front(),snapshot,contracts,{ex::Clock::now()+5s,{}});
            check(state&&*state==g::CommandState::unknown_outcome&&transport.paths.size()==before,"external recovery never sends");
            auto repeat=invoke(args);check(repeat.command_state==g::CommandState::unknown_outcome&&transport.posted==1U&&!repeat.result.payload,"no command replay after restart");
            if(path=="/api/v3/account/borrow"){
                auto echo=invoke(transport.external_sent_body);check(echo.command_state==g::CommandState::unknown_outcome&&transport.posted==1U,"explicit stable borrow ID reuses journal");
                auto changed=invoke(R"({"coin":"USDT","amount":"11"})");check(changed.result.status==g::Status::command_conflict&&transport.posted==1U,"borrow payload conflict");
                auto wrong=invoke(R"({"coin":"USDT","amount":"10","clientOid":"00000000000000000000000000000000"})");check(wrong.result.status==g::Status::invalid_request&&transport.posted==1U,"foreign borrow ID blocked");
            }

        }
    };
    for(const auto& row:bg::reviewed::external_write)if(!std::string_view(row.id).starts_with("bitget.uta.demo."))test(row);
    for(const auto& row:bg::reviewed::external_admin)test(row);
    for(const auto& row:bg::reviewed::external_transfer)test(row);
    for(const auto& row:bg::reviewed::external_get_admin)test(row);
    for(const auto& row:bg::reviewed::external_withdraw)test(row);
    const auto reject=[&](const char* id,const char* params){auto op=snapshot.resolve(id);check(op.has_value(),"r17 negative resolve");check(!cat::prepare_private_http(*op->revision,id,params),"r17 invalid arguments");};
    reject("bitget.uta.trade.place-strategy-order",R"({"category":"SPOT","symbol":"BTCUSDT","type":"twap","side":"buy","qty":"1","twapParams":[{"duration":"1441","interval":"5"}]})");
    reject("bitget.uta.trade.place-strategy-order",R"({"category":"SPOT","symbol":"BTCUSDT","type":"trigger","side":"buy","qty":"1","triggerOrderType":"limit","triggerPrice":"100"})");
    reject("bitget.uta.trade.place-strategy-order",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","type":"oco","side":"buy","qty":"1","ocoParams":[{"ocoLimitPrice":"10","ocoTriggerPrice":"20","ocoOrderType":"market"}]})");
    reject("bitget.uta.trade.place-strategy-order",R"({"category":"SPOT","symbol":"BTCUSDT","type":"trailing_stop","side":"sell","qty":"1","trailingStopParams":[{"activationPrice":"100","activationType":"market","trailType":"ratio","trailVariance":"20.1","preOrderType":"market"}]})");
    reject("bitget.uta.earn.cashplus.subscribe",R"({"productSubId":"123","amount":"01.1"})");
    reject("bitget.uta.earn.cashplus.subscribe",R"({"productSubId":"123","amount":"1e3"})");
    reject("bitget.uta.account.move-positions",R"({"fromUid":"101","toUid":"101","category":"USDT-FUTURES","positionList":[{"symbol":"BTCUSDT","side":"sell","qty":"1"}]})");
    reject("bitget.uta.trade.place-reality-order",R"({"symbol":"rAAPLUSDT","side":"buy","orderType":"limit","qty":"1"})");
    const auto strategy=snapshot.resolve("bitget.uta.trade.place-strategy-order");check(strategy.has_value(),"strategy resolve");
    const auto& sc=contracts.at("bitget.uta.trade.place-strategy-order");
    const std::array<std::string_view,5> variants{
        R"({"category":"SPOT","symbol":"BTCUSDT","type":"trigger","side":"buy","qty":"1","triggerOrderType":"limit","triggerPrice":"100","triggerOrderPrice":"99"})",
        R"({"category":"SPOT","symbol":"BTCUSDT","type":"oco","side":"sell","qty":"1","ocoParams":[{"ocoLimitPrice":"100","ocoTriggerPrice":"90","ocoOrderType":"market"}]})",
        R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","type":"trailing_stop","side":"sell","qty":"1","trailingStopParams":[{"activationPrice":"100","activationType":"mark","trailType":"ratio","trailVariance":"10","preOrderType":"market"}]})",
        R"({"category":"SPOT","symbol":"BTCUSDT","type":"iceberg","side":"buy","qty":"1","icebergParams":[{"splitMode":"order","splitOrderNumbers":"10","orderPreference":"fixed_price","fixedPrice":"100"}]})",
        R"({"category":"SPOT","symbol":"BTCUSDT","type":"twap","side":"buy","qty":"1","twapParams":[{"duration":"10","interval":"5","orderType":"limit","limitOffsetType":"percentage","limitOffsetPercentage":"0.01234567890123456789","twapTriggerPrice":"123.4567890123456789"}]})"};
    for(const auto params:variants){
        Temp tmp;auto admitted=policy(tmp,true,false,false,true,true);ac::PolicySlot slot(admitted);ac::SigningClock clock;Fake transport(examples);ex::RateLimiter limiter;
        transport.allow_post=true;transport.permission="uta_trade";transport.perm_type="read-and-write";transport.external_path="/api/v3/trade/place-strategy-order";transport.external_reply=read(examples/"private-trade-place-strategy-order.success.json");
        auto journal=ac::CommandJournal::open(tmp.root/"strategy.sqlite");check(journal.has_value(),"strategy journal");auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"strategy clock");
        ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);
        auto r=exec.execute(ac::PrivateInvocation{*strategy,admitted,"reader","sub-ref","strategy-command",std::string(params)},sc,{ex::Clock::now()+5s,{}});
        check(r.command_state==g::CommandState::unknown_outcome&&transport.posted==1U&&r.result.payload,std::string("strategy variant full path: ")+std::string(params)+" status="+std::to_string(static_cast<int>(r.result.status))+" posted="+std::to_string(transport.posted));
        if(params.find("twapParams")!=params.npos)check(transport.external_sent_body.find("\"limitOffsetPercentage\":0.01234567890123456789")!=std::string::npos&&transport.external_sent_body.find("\"twapTriggerPrice\":123.4567890123456789")!=std::string::npos,"TWAP exact decimals");
    }
    reject("bitget.uta.account.deposit-address",R"({"coin":"USDT","chain":"LIGHTNING","size":"0.0001"})");
    reject("bitget.uta.account.deposit-address",R"({"coin":"BTC","chain":"LIGHTNING","size":"0.0000001"})");
    reject("bitget.uta.account.withdrawal",R"({"coin":"USDT","transferType":"on_chain","address":"fixture","size":"1"})");
    reject("bitget.uta.account.withdrawal",R"({"coin":"USDT","transferType":"internal_transfer","address":"555","size":"1","chain":"ERC20"})");
    reject("bitget.uta.account.cancel-withdrawal",R"({"clientOid":"abc","orderId":"123"})");
    reject("bitget.uta.account.borrow",R"({"coin":"USDT","amount":"0"})");
    reject("bitget.uta.account.fixed-loan.borrow",R"({"coin":"USDT","amount":"0","term":"30"})");
    reject("bitget.uta.account.fixed-loan.borrow",R"({"coin":"USDT","amount":"1","term":"0"})");
    reject("bitget.uta.account.fixed-loan.borrow",R"({"coin":"USDT","amount":"1","term":"30","clientOid":"not-supported"})");
    reject("bitget.uta.account.fixed-loan.renew",R"({"coin":"USDT","amount":"-1","orderId":"12"})");
    reject("bitget.uta.account.fixed-loan.repay",R"({"coin":"USDT","amount":"1e-8","orderId":"12"})");
    reject("bitget.uta.trade.countdown-cancel-all",R"({"countdown":"4"})");
    reject("bitget.uta.trade.countdown-cancel-all",R"({"countdown":"61"})");
    reject("bitget.uta.cfd.trade.place-order",R"({"symbol":"XAUUSD","orderType":"limit","side":"buy","qty":"1"})");
    reject("bitget.uta.cfd.trade.place-order",R"({"symbol":"XAUUSD","orderType":"market","side":"buy","qty":"-1"})");
    reject("bitget.uta.cfd.trade.modify-order",R"({"orderId":"123"})");
    reject("bitget.uta.cfd.account.transfer",R"({"coin":"USDT","amount":"1","accountType":"uta","direction":"in","subUid":"102"})");
    reject("bitget.uta.copy.futures.copy-transfer",R"({"projectId":"123","coin":"USDT","amount":"1","type":"in","inAccountType":"funding,funding"})");
    reject("bitget.uta.copy.futures.follower-settings",R"({"projectId":"123","type":"fixed_ratio","amount":"49.9999"})");
    reject("bitget.uta.copy.futures.follower-settings",R"({"projectId":"123","type":"fixed_margin","amount":"50"})");
    reject("bitget.uta.copy.futures.modify-follower-settings",R"({"projectId":"123","leverage":"10.00001"})");
    reject("bitget.uta.copy.futures.unfollow",R"({"projectId":"123","closeType":"instant_close"})");
    reject("bitget.uta.loan.borrow",R"({"loanCoin":"BTC","pledgeCoin":"ETH","daily":"SEVEN","loanAmount":"1","pledgeAmount":"2"})");
    reject("bitget.uta.loan.repay",R"({"orderId":"123","repayAll":"no"})");
    reject("bitget.uta.loan.revise-pledge",R"({"orderId":"123","pledgeCoin":"USDT","amount":"1"})");
}

}
namespace {
void fixed_loan_reads(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    constexpr std::string_view prefix="bitget.uta.account.fixed-loan.";
    Temp tmp;auto admitted=policy(tmp);ac::SigningClock clock;
    const auto time=snapshot.resolve("bitget.uta.market.time");
    check(time&&clock.publish(time->operation->identity,{1700000000000LL,0,1ms,ex::Clock::now()}),"fixed-loan clock");
    for(const auto* leaf:{"rates","orders","history-orders","max-renewable"}){
        const auto id=std::string(prefix)+leaf, stem=std::string("private-account-fixed-loan-")+leaf;
        const auto op=snapshot.resolve(id);check(op.has_value(),"fixed-loan operation");
        const auto args=read(examples/(stem+".request.json"));
        for(const bool authorized:{true,false}){
            ac::PolicySlot slot(admitted);
            Fake transport(examples);if(!authorized)transport.permission="uta_trade";
            ex::RateLimiter limits;ac::PrivateExecutor exec(slot,clock,limits,transport,nullptr,{},0);
            const auto r=exec.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref","",args},contracts.at(id),{ex::Clock::now()+5s,{}});
            check(!r.command_state&&transport.posted==0U,"fixed-loan read never journals");
            if(!authorized){
                check(r.result.status==g::Status::access_denied&&transport.paths.size()==1U,"fixed-loan provider permission");
                continue;
            }
            const auto reply=read(examples/(stem+".success.json"));
            check(r.result.status==g::Status::ok&&r.result.payload&&r.result.payload->raw==reply&&transport.paths.size()==2U,"fixed-loan signed read exact RAW");
            if(std::string_view(leaf)=="history-orders"){
                const auto request=cat::prepare_private_http(*op->revision,id,args);
                const auto value=qxs::parse_json(reply);
                check(request&&value,"history cursor fixtures");
                const auto cursor=cat::read_next_cursor(*request,*value);
                check(cursor&&*cursor&&**cursor=="1234567890123456790","fixed-loan cursor keeps all digits");
                check(!cat::prepare_private_http(*op->revision,id,R"({"limit":"101"})"),"fixed-loan history limit");
            }
        }
    }
}

void r23_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    const auto test=[&](const std::string& id){
        const auto op=snapshot.resolve(id);check(op.has_value(),id+" resolve");const auto& c=contracts.at(id);check(c.matches(*op),id+" match");
        std::string stem="private-"+c.path.substr(8);std::ranges::replace(stem,'/','-');
        const auto args=read(examples/(stem+".request.json")),reply=read(examples/(stem+".success.json"));
        const bool cred=c.effect==g::Effect::credential,tax=c.effect==g::Effect::read;
        auto prepared=cat::prepare_private_http(*op->revision,id,args);check(prepared.has_value(),id+" prepare");
        check(!cat::prepare_public_http(*op->revision,id,args),id+" not public");
        for(int scenario=0;scenario<9;++scenario){
            // Ошибки полномочий, UID, target ACL, потеря ACK, ответ вне schema.
            if(scenario==3&&!cred&&!tax)continue;
            if(scenario==4&&tax)continue;
            if(scenario==5&&!cred)continue;
            if(scenario==7&&tax)continue;
            if(scenario==8&&!cred)continue;
            Temp tmp;const auto file=tmp.root/"credential";write_secret(file,material);
            const std::string effect=cred?"credential":tax?"read":c.effect==g::Effect::withdraw?"withdraw":"trade";
            bj::object grant{{"operation",id},{"account_ref","ref"},{"credential","key"},{"effect",effect}};
            auto params=qxs::parse_json(args);check(params&&params->is_object(),id+" args");
            const auto& obj=params->as_object();
            if(cred&&scenario!=5&&obj.if_contains("subUid"))grant["target_uids"]=bj::array{"101"};
            if(cred&&scenario!=5&&obj.if_contains("apiKey")){const auto hash=ac::digest("fixture-target-key");check(hash.has_value(),"key hash");grant["target_key_hashes"]=bj::array{*hash};}
            bj::array grants{bj::object{{"operation",info_id},{"account_ref","ref"},{"credential","key"},{"effect","read"}}};
            if(scenario!=1)grants.push_back(grant);
            bj::array effects{"read"};if(!tax)effects.emplace_back(effect);
            const bj::object config{
                {"accounts",bj::array{bj::object{{"id","master"},{"master","master"},{"exchange","bitget"},{"uid","100"},{"profile","uta-v3"},{"environment","live"}},bj::object{{"id","sub"},{"master","master"},{"exchange","bitget"},{"uid","101"},{"profile","uta-v3"},{"environment","live"}}}},
                {"account_refs",bj::array{bj::object{{"ref","ref"},{"account",cred?"master":"sub"}}}},
                {"credentials",bj::array{bj::object{{"id","key"},{"account",cred?"master":"sub"},{"generation",1},{"file",file.string()},{"effects",effects},{"tax_only",tax&&scenario!=3}}}},
                {"principals",bj::array{bj::object{{"id","reader"},{"uid",static_cast<std::uint32_t>(::geteuid())},{"admin",scenario!=3},{"grants",grants}}}}};
            const auto cfg=tmp.root/"policy.json";write_secret(cfg,bj::serialize(config));auto value=ac::Policy::load(cfg);check(value.has_value(),id+" policy");
            auto admitted=std::make_shared<const ac::Policy>(std::move(*value));ac::PolicySlot slot(admitted);ac::SigningClock clock;Fake transport(examples);
            transport.allow_post=true;transport.uid=cred?"100":"101";transport.parent=cred?"":"100";
            if(scenario==2)transport.uid="999";
            transport.permission=c.effect==g::Effect::withdraw?"withdraw":"uta_mgt";transport.perm_type=tax?"read-only":scenario==4?"read-only":"read-and-write";
            transport.external_path=c.path;transport.external_reply=scenario==7?"{}":reply;transport.lose_ack=scenario==6;
            // Официальные ответы используют независимые UID. Только fixture
            // успешного запроса связываем с тестовым UID и key.
            if(cred&&scenario!=7){auto v=qxs::parse_json(reply);auto* data=v->as_object().if_contains("data");
                if(data&&data->is_object()){auto& d=data->as_object();
                    if(d.if_contains("subUid")&&obj.if_contains("subUid"))d["subUid"]=scenario==8?"999":"101";
                    else if(scenario==8)continue;
                    if(d.if_contains("apiKey")&&obj.if_contains("apiKey"))d["apiKey"]="fixture-target-key";
                }else if(scenario==8)continue;
                transport.external_reply=bj::serialize(*v);
            }
            auto time=snapshot.resolve("bitget.uta.market.time");check(time&&clock.publish(time->operation->identity,ex::TimeSample{1700000000000LL,0,1ms,ex::Clock::now()}),"r23 clock");
            auto journal=ac::CommandJournal::open(tmp.root/"commands.sqlite");check(journal.has_value(),"r23 journal");
            const auto invoke=[&](){ex::RateLimiter limiter;ac::PrivateExecutor exec(slot,clock,limiter,transport,journal->get(),{},0);return exec.execute(ac::PrivateInvocation{*op,admitted,"reader","ref",tax?"":"r23-command",args},c,{ex::Clock::now()+5s,{}});};
            if(scenario==5&&!obj.if_contains("subUid")&&!obj.if_contains("apiKey"))continue;
            const auto result=invoke();const auto diag=id+" scenario "+std::to_string(scenario)+" status "+std::string(g::wire_name(result.result.status));
            if(scenario>=1&&scenario<=5){check(transport.posted==0U,diag+" denied dispatch");check(!result.result.payload,diag+" no payload");continue;}
            check(transport.posted==1U,diag+" one dispatch");
            if(scenario==0){check(bool(result.result.payload),diag+" accepted ACK");if(tax)check(result.result.status==g::Status::ok,diag+" read");else check(result.command_state==g::CommandState::unknown_outcome,diag+" no false terminal");}
            else check(!result.result.payload,diag+" no unsafe response");
            if(!tax){const auto repeat=invoke();check(transport.posted==1U&&!repeat.result.payload,diag+" no replay");}
            if(cred){for(const auto& entry:fs::directory_iterator(tmp.root))if(entry.path().filename().string().starts_with("commands.sqlite")){const auto bytes=read(entry.path());check(bytes.find("FixturePassphrase123")==std::string::npos&&bytes.find("12345678910d3")==std::string::npos,diag+" no journal secrets");}}
        }
    };
    for(const auto& row:bg::reviewed::external_credential)test(row.id);
    for(const auto& row:bg::reviewed::external_get_credential)test(row.id);
    for(const auto& row:bg::reviewed::external_query_write)test(row.id);
    for(const auto& row:bg::reviewed::external_query_withdraw)test(row.id);
    test("bitget.uta.tax.records");
}
}

void demo_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    const std::string demo_material="QXG-BITGET-DEMO-REST-1\nHMAC-SHA256\nfixture-key\nfixture-pass\nfixture-secret\n";
    const auto demo_id="bitget.uta.demo.account.assets";auto op=snapshot.resolve(demo_id);check(op.has_value(),"demo REST descriptor");
    auto request=cat::prepare_private_http(*op->revision,demo_id,"{}");check(request&&request->identity.environment==g::Environment::demo&&header(*request,"paptrading")=="1","demo REST isolation");
    auto signed_request=bg::sign_rest(*request,qxs::encoding::bytes(demo_material),{1700000000000LL,1ms});check(signed_request&&header(*signed_request,"paptrading")=="1"&&header(*signed_request,"ACCESS-KEY")=="fixture-key","demo REST signing");
    check(!bg::sign_rest(*request,qxs::encoding::bytes(material),{1700000000000LL,1ms}),"reject live secret for demo");
    auto live=snapshot.resolve(assets_id);auto live_request=cat::prepare_private_http(*live->revision,assets_id,"{}");check(live_request&&!bg::sign_rest(*live_request,qxs::encoding::bytes(demo_material),{1700000000000LL,1ms}),"reject demo secret for live");
    check(bg::sign_demo_ws_login(qxs::encoding::bytes(demo_material),{1700000000000LL,1ms},1).has_value()&&!bg::sign_demo_ws_login(qxs::encoding::bytes(material),{1700000000000LL,1ms},1),"demo WS signing isolation");
    check(!snapshot.resolve("bitget.uta.demo.account.withdrawal"),"no inferred demo withdrawals");
    Temp tmp;(void)policy(tmp,true,false,true);
    auto cfg=bj::parse(read(tmp.root/"policy.json")).as_object();
    for(auto& a:cfg.at("accounts").as_array()){auto& o=a.as_object();o["profile"]="uta-v3-demo";o["environment"]="demo";o["additional_profiles"]=bj::array{"uta-ws-private-demo"};}
    auto& grants=cfg.at("principals").as_array().at(0).as_object().at("grants").as_array();grants.clear();
    for(const auto* op_id:{"bitget.uta.demo.account.info","bitget.uta.demo.account.assets","bitget.uta.demo.trade.order-info","bitget.uta.demo.trade.place-order"})grants.push_back(bj::object{{"operation",op_id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect",std::string_view(op_id).ends_with("place-order")?"trade":"read"}});
    write_secret(tmp.root/"credential",demo_material);write_secret(tmp.root/"policy.json",bj::serialize(cfg));auto loaded=ac::Policy::load(tmp.root/"policy.json");check(loaded.has_value(),"demo policy");auto admitted=std::make_shared<const ac::Policy>(std::move(*loaded));
    ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limits;Fake transport(examples);transport.demo=true;transport.permission="combined";transport.perm_type="read-and-write";transport.allow_post=true;
    auto time=snapshot.resolve("bitget.uta.demo.market.instruments");check(time&&clock.publish(time->operation->identity,{1700000000000LL,0,1ms,ex::Clock::now()}),"demo clock");
    auto journal=ac::CommandJournal::open(tmp.root/"demo.sqlite");check(journal.has_value(),"demo journal");ac::PrivateExecutor exec(slot,clock,limits,transport,journal->get(),{},0);
    auto asset=exec.execute(ac::PrivateInvocation{*op,admitted,"reader","sub-ref",{},"{}"},contracts.at(demo_id),{ex::Clock::now()+5s,{}});check(asset.result.status==g::Status::ok&&transport.paths.size()==2,"demo proof and account read");
    auto place=snapshot.resolve("bitget.uta.demo.trade.place-order");check(place.has_value(),"demo order");auto order=exec.execute(ac::PrivateInvocation{*place,admitted,"reader","sub-ref","demo-command",read(examples/"private-trade-place-order.request.json")},contracts.at(place->operation->identity.id),{ex::Clock::now()+5s,{}});check(order.command_state&&transport.posted==1,"demo command through signed executor");
    auto denied=exec.execute(ac::PrivateInvocation{*live,admitted,"reader","sub-ref",{},"{}"},contracts.at(assets_id),{ex::Clock::now()+5s,{}});check(denied.result.status==g::Status::access_denied,"no demo to live fallback");
}
void rest_runtime_inventory(const cat::MultiRevision& snapshot,const fs::path& exchange,
                            const ac::PrivateContracts& contracts){
    const auto revision=snapshot.exchange("bitget");
    const auto examples=exchange/"examples";
    const auto manifest=qxs::parse_json(read(exchange/"manifest.json"));
    check(manifest&&manifest->is_object(),"REST inventory manifest");
    const auto now=ex::Clock::now();
    const auto wall=std::chrono::system_clock::now();
    const auto fixture=[&](std::string schema,std::string_view kind){
        const auto suffix="-"+std::string(kind)+".json";
        check(schema.ends_with(suffix),"REST fixture schema suffix");
        schema.resize(schema.size()-suffix.size());
        return examples/(schema+"."+std::string(kind)+".json");
    };
    const std::string_view demo_material="QXG-BITGET-DEMO-REST-1\nHMAC-SHA256\nfixture-key\nfixture-pass\nfixture-secret\n";
    std::set<std::string,std::less<>> seen;
    for(const auto& file:manifest->as_object().at("operations").as_array()){
        const auto descriptors=qxs::parse_json(read(exchange/std::string(file.as_string())));
        check(descriptors&&descriptors->is_array(),"REST descriptor file");
        for(const auto& desc:descriptors->as_array()){
            const std::string_view id=desc.as_object().at("id").as_string();
            const auto resolved=snapshot.resolve(id);
            check(resolved&&seen.emplace(id).second,id);
            const auto& op=*resolved->operation;
            const bool public_read=op.auth=="none";
            const auto prepare=public_read?cat::prepare_public_http:cat::prepare_private_http;
            const auto other_access=public_read?cat::prepare_private_http:cat::prepare_public_http;
            constexpr auto wire_limit=2U*1024U*1024U;
            const auto req_file=fixture(op.request_schema,"request");
            auto input=id=="bitget.uta.market.tickers"?std::string(R"({"category":"SPOT"})"):std::string("{}");
            if(fs::exists(req_file))input=read(req_file);
            auto request=prepare(*revision,id,input,wire_limit);
            check(request&&request->method==op.method&&request->path==op.path,id);
            check(!prepare(*revision,id,R"({"_unknown_parameter_":true})",wire_limit),id);
            check(!other_access(*revision,id,input,wire_limit),id);
            const auto* profile=revision->profile(op.identity.profile);
            check(profile&&request->origin==profile->origin&&!request->charges.empty(),id);
            for(const auto& charge:request->charges)
                check(charge.weight>0&&charge.weight<=charge.maximum&&charge.window>0ms,id);
            const auto inspect=[&](std::string raw){
                return ex::inspect_response(*resolved,ex::WireResponse{200,{},std::move(raw),0},
                    wire_limit,now,now,wall,wall).result;
            };
            const auto success=read(fixture(op.response_variants.at("success"),"success"));
            const auto response=inspect(success);
            check(response.status==g::Status::ok&&response.payload&&response.payload->raw==success,id);
            check(inspect(R"({"code":"00000","data":false})").status==g::Status::schema_mismatch,id);
            check(inspect(R"({"code":"40006","msg":"invalid access key","requestTime":1700000000000,"data":null})")
                .status==g::Status::auth_failed,id);
            if(public_read){
                check(!contracts.contains(id)&&std::ranges::any_of(bg::reviewed::public_reads,[&](const auto& row){
                    return row.id==id&&row.path==op.path;
                }),id);
                continue;
            }
            const auto found=contracts.find(id);
            check(found!=contracts.end()&&found->second.matches(*resolved),id);
            const auto& contract=found->second;
            check(contract.binding&&op.permissions.size()==1&&contract.binding->permission==op.permissions.front(),id);
            const auto proof=snapshot.resolve(contract.binding->read_operation);
            check(proof&&proof->operation->identity.profile==op.identity.profile&&
                proof->operation->identity.effect==g::Effect::read&&proof->operation->permissions==std::vector<std::string>{"signed-key"},id);
            if(op.identity.effect!=g::Effect::read)
                check(contract.bind_write&&bool(contract.reconciliation)!=contract.external_reconciliation,id);
            const bool demo=op.identity.environment==g::Environment::demo;
            const auto signed_fields=contract.sign(*request,qxs::encoding::bytes(demo?demo_material:material),
                {1700000000000LL,1ms});
            check(signed_fields&&header(*signed_fields,"ACCESS-KEY")=="fixture-key"&&
                !header(*signed_fields,"ACCESS-SIGN").empty()&&
                header(*signed_fields,"paptrading")== (demo?"1":""),id);
            check(!contract.sign(*request,qxs::encoding::bytes(demo?material:demo_material),
                {1700000000000LL,1ms}),id);
        }
    }
    check(seen.size()==revision->operation_count()&&seen.size()==bg::reviewed::descriptor_count,
        "every runtime REST descriptor audited");
}
int main(int argc,char** argv){
    try{
        check(argc==2,"exchanges directory required");const fs::path root=argv[1],examples=root/"bitget"/"examples";
        auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalogue load");
        const auto contracts=bg::private_rest_contracts();check(contracts&&contracts->size()==quaxis::gateway::bitget::reviewed::registered_private_count,"reviewed private contracts");
        rest_runtime_inventory(**snapshot,root/"bitget",*contracts);
        for(const auto& c:cases){auto op=(*snapshot)->resolve(c.id);check(op.has_value(),c.id);
            auto request=c.is_private?cat::prepare_private_http(*op->revision,c.id,c.params):cat::prepare_public_http(*op->revision,c.id,c.params);
            check(request&&request->target()==c.target&&request->body.empty(),c.id);
            bool quota=false,common=false;for(const auto& charge:request->charges){if(charge.group==c.id){check(charge.maximum==c.rate&&charge.weight==1&&charge.window==1s,"endpoint quota");quota=true;}if(charge.group=="bitget.common-ip"){check(charge.maximum==8000&&charge.weight==1&&charge.window==60s,"common quota");common=true;}}
            check(quota&&common,"both windows");
            const auto response=qxs::parse_json(read(examples/(std::string(c.stem)+".success.json")));check(response.has_value(),"fixture JSON");check(op->revision->validate_response(c.id,"success",*response)==cat::Verdict::valid,c.id);
            if(c.is_private){check(contracts->at(c.id).matches(*op),"private contract exact identity");check(!cat::prepare_public_http(*op->revision,c.id,c.params),"never public");}
            else check(!cat::prepare_private_http(*op->revision,c.id,c.params),"never private");
        }
        for(const auto& n:negatives){auto op=(*snapshot)->resolve(n.id);check(op.has_value(),n.id);auto result=n.is_private?cat::prepare_private_http(*op->revision,n.id,n.params):cat::prepare_public_http(*op->revision,n.id,n.params);check(!result,n.id);}
        auto fee=(*snapshot)->resolve(fee_id);check(fee.has_value(),"fee resolve");auto request=cat::prepare_private_http(*fee->revision,fee_id,R"({"category":"SPOT","symbol":"BTCUSDT"})");check(request.has_value(),"signer input");
        request->query="symbol=BTCUSDT&category=SPOT";auto signed_request=bg::sign_rest(*request,qxs::encoding::bytes(material),{1700000000000LL,1ms});check(signed_request.has_value(),"HMAC signature");
        check(signed_request->query=="category=SPOT&symbol=BTCUSDT"&&signed_request->headers.size()==4,"canonical query");
        const auto sig=std::ranges::find_if(signed_request->headers,[](const auto& h){return h.first=="ACCESS-SIGN";});
        check(sig!=signed_request->headers.end()&&sig->second=="eIYsMoJ72LleiGchJ2LXxMqBUSDFLvHl72q9oxkg9hI=","independent HMAC vector");
        const auto rsa_dir=root.parent_path()/"tests/unit/fixtures/bitget";
        const auto rsa_material=std::string("QXG-BITGET-REST-1\nRSA-SHA256\nfixture-key\nfixture-pass\n")+read(rsa_dir/"synthetic-rsa-test-only.txt");
        auto rsa_signature=bg::sign_rest(*request,qxs::encoding::bytes(rsa_material),{1700000000000LL,1ms});check(rsa_signature.has_value(),"RSA signature");
        auto expected_rsa=read(rsa_dir/"synthetic-rsa.signature");if(expected_rsa.ends_with('\n'))expected_rsa.pop_back();
        const auto rsa_header=std::ranges::find_if(rsa_signature->headers,[](const auto& h){return h.first=="ACCESS-SIGN";});
        check(rsa_header!=rsa_signature->headers.end()&&rsa_header->second==expected_rsa,"independent OpenSSL RSA vector");
        check(!bg::sign_rest(*request,qxs::encoding::bytes("bad"),{1700000000000LL,1ms}),"bad secret format");
        check(!bg::sign_rest(*request,qxs::encoding::bytes(material),{1700000000000LL,3s}),"clock uncertainty");
        request->query="symbol=BTCUSDT&symbol=ETHUSDT";check(!bg::sign_rest(*request,qxs::encoding::bytes(material),{1700000000000LL,1ms}),"duplicate query key");
        demo_cases(**snapshot,examples,*contracts);private_ws_cases(**snapshot,root,*contracts);private_ws_scheduler(*snapshot);trading_rpc_cases(*snapshot,examples,*contracts);
        fixed_loan_reads(**snapshot,examples,*contracts);
        for(int i=0;i<9;++i)executor_case(**snapshot,examples,*contracts,i);
        claim_cases(**snapshot,examples,*contracts);cursor_cases(**snapshot);replay_public_evidence(**snapshot,root);r10_response_negatives(**snapshot,root);r11_response_negatives(**snapshot,root);write_cases(**snapshot,examples,*contracts);r12_cases(**snapshot,root,examples,*contracts);r13_cases(**snapshot,examples,*contracts);r13_revision_replay(**snapshot,examples,*contracts);r14_cases(**snapshot,examples,*contracts);r15_cases(**snapshot,examples,*contracts);external_cases(**snapshot,examples,*contracts);r23_cases(**snapshot,examples,*contracts);
        std::cout<<"Bitget reviewed read contracts, signatures, account proof and denial tests passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<"BITGET TEST FAILED: "<<e.what()<<'\n';return 1;}
}
