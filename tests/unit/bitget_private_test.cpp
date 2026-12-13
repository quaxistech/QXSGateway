#include "exchanges/bitget/private_rest.hpp"
#include "exchanges/registry.hpp"
#include "catalog/http_contract.hpp"
#include <qxs/encoding.hpp>
#include <qxs/json.hpp>
#include <algorithm>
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

std::shared_ptr<const ac::Policy> policy(const Temp& tmp,bool with_info=true,bool master=false,bool writes_enabled=false,bool recovery_enabled=true){
    const auto key=tmp.root/"credential";write_secret(key,material);
    bj::array grants;
    for(auto op:{assets_id,funding_id,fee_id,"bitget.uta.user.sub-list","bitget.uta.position.current-position","bitget.uta.position.adl-rank","bitget.uta.position.history-position","bitget.uta.account.move-position-history"})grants.push_back(bj::object{{"operation",op},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    for(const auto* op:{"bitget.uta.affiliate.customer-asset","bitget.uta.p2p.balance","bitget.uta.account.max-open-available","bitget.uta.trade.grid.validate","bitget.uta.trade.grid.validate-neutral"})
        grants.push_back(bj::object{{"operation",op},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    if(with_info)grants.push_back(bj::object{{"operation",info_id},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    if(writes_enabled){
        for(const auto* op:{"bitget.uta.trade.place-order","bitget.uta.trade.cancel-order"})grants.push_back(bj::object{{"operation",op},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","trade"}});
        if(recovery_enabled)grants.push_back(bj::object{{"operation","bitget.uta.trade.order-info"},{"account_ref","sub-ref"},{"credential","sub-key"},{"effect","read"}});
    }
    const bj::object config{
        {"accounts",bj::array{bj::object{{"id","master"},{"master","master"},{"exchange","bitget"},{"uid","100"},{"profile","uta-v3"},{"environment","live"}},bj::object{{"id","sub"},{"master","master"},{"exchange","bitget"},{"uid","101"},{"profile","uta-v3"},{"environment","live"}}}},
        {"account_refs",bj::array{bj::object{{"ref","sub-ref"},{"account",master?"master":"sub"}}}},
        {"credentials",bj::array{bj::object{{"id","sub-key"},{"account",master?"master":"sub"},{"generation",1},{"file",key.string()},{"effects",writes_enabled?bj::array{"read","trade"}:bj::array{"read"}}}}},
        {"principals",bj::array{bj::object{{"id","reader"},{"uid",static_cast<std::uint32_t>(::geteuid())},{"grants",std::move(grants)}}}}
    };
    const auto cfg=tmp.root/"policy.json";write_secret(cfg,bj::serialize(config));auto value=ac::Policy::load(cfg);check(value.has_value(),"policy load");return std::make_shared<const ac::Policy>(std::move(*value));
}
std::string header(const cat::PreparedHttp& p,std::string_view name){for(const auto& [n,v]:p.headers)if(n==name)return v;return {};}
class Fake final:public ex::Transport {
public:
    explicit Fake(const fs::path& root):root_(root){}
    std::string uid="101",parent="100",permission="uta_mgt",perm_type="read-only";
    std::vector<std::string> paths;
    bool allow_post=false,lose_ack=false,wrong_echo=false;
    std::size_t posted=0;
    std::string placed_oid,order_status="live";
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& p,ex::Clock::time_point,std::stop_token,Completion done)override{
        const bool post=p.method==cat::Method::post;
        check((p.method==cat::Method::get&&p.body.empty())||(allow_post&&post&&p.content_type=="application/json"&&!p.body.empty()),"reviewed transport method");
        const auto timestamp=header(p,"ACCESS-TIMESTAMP");
        check(header(p,"ACCESS-KEY")=="fixture-key"&&header(p,"ACCESS-PASSPHRASE")=="fixture-pass"&&!timestamp.empty(),"credential binding");
        const auto preimage=timestamp+(post?"POST":"GET")+p.target()+p.body;
        const auto signature=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,qxs::encoding::bytes("fixture-secret"),qxs::encoding::bytes(preimage));
        check(signature.has_value(),"reference MAC");const auto encoded=qxs::encoding::base64_encode(*signature);
        check(encoded&&*encoded==header(p,"ACCESS-SIGN"),"exact wire MAC");
        paths.push_back(p.path);
        std::string body;
        if(post&&p.identity.effect==g::Effect::read){
            ++posted;
            check(p.query.empty(),"read POST query empty");
            if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            if(p.path=="/api/v3/account/max-open-available")body=read(root_/"private-account-max-open-available.success.json");
            else if(p.path=="/api/v3/trade/grid/validate")body=read(root_/"private-trade-grid-validate.success.json");
            else if(p.path=="/api/v3/trade/grid/validate-neutral")body=read(root_/"private-trade-grid-validate-neutral.success.json");
            else throw std::runtime_error("unexpected read POST");
        }else if(post){
            ++posted;
            const auto payload=qxs::parse_json(p.body);check(payload&&payload->is_object(),"write JSON");
            if(p.path=="/api/v3/trade/place-order"){
                const auto& oid=payload->as_object().at("clientOid").as_string();placed_oid.assign(oid.data(),oid.size());
                check(placed_oid.size()==32U,"stable clientOid");
            }else check(p.path=="/api/v3/trade/cancel-order","exact cancel path");
            if(lose_ack){done(std::unexpected(ex::WireFailure{g::Status::timeout,g::DeliveryState::possibly_sent,{},true}));return {};}
            body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",bj::object{{"orderId","111111111111111111"},{"clientOid",placed_oid}}}});
        }else if(p.path=="/api/v3/trade/order-info"){
            body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",bj::object{{"orderId","111111111111111111"},{"clientOid",wrong_echo?"other":placed_oid},{"category","SPOT"},{"orderStatus",order_status}}}});
        }else if(p.path=="/api/v3/account/info")body=bj::serialize(bj::object{{"code","00000"},{"msg","success"},{"requestTime",1700000000000LL},{"data",bj::object{{"userId",uid},{"parentId",parent},{"permType",perm_type},{"permissions",bj::array{permission}}}}});
        else if(p.path=="/api/v3/account/assets")body=read(root_/"private-account-assets.success.json");
        else if(p.path=="/api/v3/account/funding-assets")body=read(root_/"private-account-funding-assets.success.json");
        else if(p.path=="/api/v3/user/sub-list")body=read(root_/"private-user-sub-list.success.json");
        else if(p.path=="/api/v3/position/current-position")body=read(root_/"private-position-current-position.success.json");
        else if(p.path=="/api/v3/position/history-position")body=read(root_/"private-position-history-position.success.json");
        else if(p.path=="/api/v3/position/adlRank")body=read(root_/"private-position-adl-rank.success.json");
        else if(p.path=="/api/v3/account/move-position-history")body=read(root_/"private-account-move-position-history.success.json");
        else if(p.path=="/api/v3/affiliate/customer-asset")body=read(root_/"private-affiliate-customer-asset.success.json");
        else if(p.path=="/api/v3/p2p/balance")body=read(root_/"private-p2p-balance.success.json");
        else throw std::runtime_error("unexpected private operation");
        done(ex::WireResponse{200,{{"Content-Type","application/json"}},std::move(body),0L});return {};
    }
    void request_stop()noexcept override{}
private:fs::path root_;
};
void executor_case(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts,int scenario){
    Temp tmp;auto admitted=policy(tmp,scenario!=4);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
    if(scenario==1||scenario==5)transport.uid="999";
    if(scenario==2)transport.parent="999";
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
    }else{
        check(result.result.status==g::Status::access_denied&&!result.result.payload,"fail closed without payload");
        check(transport.paths.size()==(scenario==4?0U:1U),"no operation sent without verified proof");
    }
}
// Дополнительные права должны проверяться и при cache hit, а не только
// при первом proof. Ни один synthetic test не использует реальные ключи.
void claim_cases(const cat::MultiRevision& snapshot,const fs::path& examples,const ac::PrivateContracts& contracts){
    for(int scenario=0;scenario<6;++scenario){
        const bool master=scenario==1||scenario==5;
        Temp tmp;auto admitted=policy(tmp,true,master);ac::PolicySlot slot(admitted);ac::SigningClock clock;ex::RateLimiter limiter;Fake transport(examples);
        if(master){transport.uid="100";transport.parent="";}
        if(scenario>=2)transport.permission="uta_trade";
        if(scenario==3)transport.perm_type="read-and-write";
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
        auto repeated=invoke(place,"place-command",params);check(repeated.command_state==g::CommandState::confirmed&&transport.posted==1U,"same command never replays POST");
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

}
int main(int argc,char** argv){
    try{
        check(argc==2,"exchanges directory required");const fs::path root=argv[1],examples=root/"bitget"/"examples";
        auto registry=g::exchanges::builtin_registry();check(registry.has_value(),"registry");cat::MultiStore store(std::move(*registry));auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalogue load");
        const auto contracts=bg::private_rest_contracts();check(contracts&&contracts->size()==162,"162 static private contracts");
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
        for(int i=0;i<7;++i)executor_case(**snapshot,examples,*contracts,i);
        claim_cases(**snapshot,examples,*contracts);cursor_cases(**snapshot);replay_public_evidence(**snapshot,root);r10_response_negatives(**snapshot,root);r11_response_negatives(**snapshot,root);write_cases(**snapshot,examples,*contracts);r12_cases(**snapshot,root,examples,*contracts);
        std::cout<<"Bitget reviewed read contracts, signatures, account proof and denial tests passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<"BITGET TEST FAILED: "<<e.what()<<'\n';return 1;}
}
