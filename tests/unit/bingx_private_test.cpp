#include "exchanges/bingx/private_rest.hpp"
#include "exchanges/bingx/reviewed_rest.hpp"
#include "exchanges/registry.hpp"
#include <qxs/encoding.hpp>
#include <qxs/json.hpp>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
namespace g = quaxis::gateway;
namespace ac = g::access;
namespace cat = g::catalog;
namespace ex = g::execution;
namespace bx = g::bingx;
namespace bj = boost::json;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
constexpr std::int64_t timestamp=1797415178380;
constexpr std::string_view live_key="QXG-BINGX-SWAP-REST-1\nfixture-bingx-key\nfixture-bingx-secret\n";
constexpr std::string_view demo_key="QXG-BINGX-SWAP-VST-1\nfixture-bingx-key\nfixture-bingx-secret\n";

void check(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

std::string read(const fs::path& path) {
    std::ifstream in(path,std::ios::binary);
    check(in.is_open(),"fixture file");
    return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};
}

struct Temp {
    fs::path path;
    Temp() {
        auto name=(fs::temp_directory_path()/"qxs-bingx-XXXXXX").string();
        const auto* created=::mkdtemp(name.data());
        check(created!=nullptr,"temporary directory");
        path=created;
    }
    ~Temp(){std::error_code error;fs::remove_all(path,error);}
};

std::shared_ptr<const ac::Policy> policy(const Temp& temp, bool demo, bool proof_grant) {
    const auto key=temp.path/"credential";
    std::ofstream(key) << (demo ? demo_key : live_key);
    check(::chmod(key.c_str(),0600)==0,"protected credential file");
    const auto profile=demo ? "swap-account-vst" : "swap-account";
    const auto proof=demo ? "bingx.vst.account.uid" : "bingx.swap.account.uid";
    bj::array grants;
    for (const auto& row : bx::signed_reads) {
        const auto id=std::string_view(row.id);
        if (id.starts_with("bingx.vst.")==demo&&(id!=proof||proof_grant))
            grants.push_back(bj::object{{"operation",id},{"effect","read"},{"account_ref","ref"},{"credential","key"}});
    }
    bj::object config{
        {"accounts",bj::array{bj::object{{"id","own"},{"master","own"},{"uid","10000001"},{"exchange","bingx"},
            {"profile",profile},{"environment",demo ? "demo" : "live"}}}},
        {"account_refs",bj::array{bj::object{{"ref","ref"},{"account","own"}}}},
        {"credentials",bj::array{bj::object{{"id","key"},{"account","own"},{"generation",1},
            {"file",key.string()},{"effects",bj::array{"read"}}}}},
        {"principals",bj::array{bj::object{{"id","reader"},{"uid",static_cast<std::uint32_t>(::geteuid())},{"grants",std::move(grants)}}}}
    };
    const auto cfg=temp.path/"access.json";
    std::ofstream(cfg) << bj::serialize(config);
    check(::chmod(cfg.c_str(),0600)==0,"protected policy file");
    auto parsed=ac::Policy::load(cfg);
    check(parsed.has_value(),"BingX policy load");
    return std::make_shared<const ac::Policy>(std::move(*parsed));
}

std::string fixture_stem(std::string_view id) {
    auto stem=std::string(id.substr(6));
    std::ranges::replace(stem,'.','-');
    return stem;
}

class Fixture : public ex::Transport {
public:
    Fixture(fs::path examples,bool demo):examples_(std::move(examples)),demo_(demo){}
    std::string proof_override;
    std::vector<std::string> paths;
    std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& request,ex::Clock::time_point,
                                            std::stop_token,Completion deliver) override {
        check(request.method==cat::Method::get&&request.body.empty(),"read-only dispatch");
        check(request.origin==(demo_?"https://open-api-vst.bingx.com":"https://open-api.bingx.com"),"exact origin");
        check(request.headers==std::vector<std::pair<std::string,std::string>>{{"X-BX-APIKEY","fixture-bingx-key"}},"header binding");
        const auto split=request.query.rfind("&signature=");
        check(split!=std::string::npos,"signature wire suffix");
        auto signed_part=std::string_view(request.query).substr(0,split);
        auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,qxs::encoding::bytes("fixture-bingx-secret"),qxs::encoding::bytes(signed_part));
        check(mac.has_value(),"reference MAC");
        auto hex=qxs::encoding::hex_encode(*mac);
        check(hex&&request.query.substr(split+11)==*hex,"wire matches HMAC bytes");
        paths.push_back(request.path);
        auto body=read(examples_/(fixture_stem(request.identity.id)+".success.json"));
        if (!proof_override.empty()) body=proof_override;
        deliver(ex::WireResponse{200,{{"Content-Type","application/json"}},std::move(body),0});
        return {};
    }
    void request_stop() noexcept override {}
private:
    fs::path examples_;
    bool demo_;
};

void test(const cat::MultiRevision& snapshot, const fs::path& examples, bool demo) {
    ac::PrivateContracts contracts;
    bx::register_private_rest(contracts);
    const auto positions=demo ? "bingx.vst.account.positions" : "bingx.swap.account.positions";
    const auto time=snapshot.resolve(demo ? "bingx.vst.market.time" : "bingx.swap.market.time");
    check(time.has_value(),"isolated clock binding");
    ac::SigningClock clock;
    check(clock.publish(time->operation->identity,{timestamp,0,1ms,ex::Clock::now()}),"clock seed");
    const auto resolved=snapshot.resolve(positions);
    check(resolved.has_value(),"position route");
    const auto request=cat::prepare_private_http(*resolved->revision,positions,R"({"symbol":"BTC-USDT"})");
    check(request.has_value(),"position wire");
    const auto sign=[&](std::string_view cred){return contracts.at(positions).sign(*request,qxs::encoding::bytes(cred),{timestamp,1ms});};
    const auto signed_request=sign(demo ? demo_key : live_key);
    check(signed_request&&signed_request->query==(demo ?
        "currency=VST&symbol=BTC-USDT&timestamp=1797415178380&signature=d59544e7815a1bd771e5a4885a7aaa23ad317b9261882dc459caf45aff3fd622":
        "currency=USDT&symbol=BTC-USDT&timestamp=1797415178380&signature=4dcb4804ce54385216622bfc095061954522e7f296d99994007bccb42dcf820e"),"independent signature vector");
    check(!sign(demo ? live_key : demo_key),"reject cross-environment credentials");
    for(const auto* raw : {R"({"timestamp":1797415178380})",R"({"signature":"externally-signed"})",
                           R"({"symbol":"BTCUSDT"})",R"({"symbol":"BTC-USDC"})",R"({"recvWindow":60000})"})
        check(!cat::prepare_private_http(*resolved->revision,positions,raw),"invalid position parameters");
    check(!cat::prepare_private_http(*resolved->revision,positions,demo ? R"({"currency":"USDT"})" :
          R"({"currency":"VST"})"),"reject wrong settlement currency");
    if (!demo) {
        const auto order=cat::prepare_private_http(*resolved->revision,"bingx.swap.trade.order-info",
            R"({"symbol":"BTC-USDT","orderId":"1800000000000000001"})");
        check(order.has_value(),"exact order ID request");
        const auto signed_order=contracts.at("bingx.swap.trade.order-info").sign(*order,qxs::encoding::bytes(live_key),
            {timestamp,1ms});
        check(signed_order&&signed_order->query==
            "orderId=1800000000000000001&symbol=BTC-USDT&timestamp=1797415178380&signature=b9e718e031b6396bfe61eedfa59c1c751c1a987d6c1948f3f482539f1a720d61",
            "exact order ID HMAC vector");
        for (const auto& [id,raw] : std::initializer_list<std::pair<const char*,const char*>>{
            {"bingx.swap.trade.order-info",R"({"symbol":"BTC-USDT","orderId":"9223372036854775808"})"},
            {"bingx.swap.trade.order-info",R"({"symbol":"BTC-USDT","orderId":"1&timestamp=0"})"},
            {"bingx.swap.trade.order-info",R"({"symbol":"BTC-USDT","orderId":"1","clientOrderId":"last"})"},
            {"bingx.swap.trade.fill-history",R"({"startTs":1797400000000,"endTs":1797410000000,"pageIndex":0})"},
            {"bingx.swap.trade.fill-history",R"({"startTs":1797400000000,"endTs":1799410000000})"},
            {"bingx.swap.trade.position-history",R"({"symbol":"BTC-USDT","startTime":1797400000001,"endTime":1797400000000})"},
            {"bingx.swap.trade.all-fill-orders",R"({"symbol":"BTC-USDT","startTs":1797400000000,"endTs":1797410000000,"tradingUnit":"INVALID"})"}
        }) check(!cat::prepare_private_http(*resolved->revision,id,raw),"invalid ID, pagination or time window");
    }
    Temp temp;
    auto admitted=policy(temp,demo,true);
    for (const auto& [id,contract] : contracts) {
        if (contract.environment!=(demo ? g::Environment::demo : g::Environment::live)) continue;
        const auto op=snapshot.resolve(id);
        check(op&&contract.matches(*op),"trusted runtime binding");
        const auto stem=fixture_stem(id), args=read(examples/(stem+".request.json"));
        const auto p=cat::prepare_private_http(*op->revision,id,args);
        check(p&&!cat::prepare_public_http(*op->revision,id,args),"not a public route");
        check(std::ranges::any_of(p->charges,[](const auto& c){return c.scope==cat::Scope::uid;}) &&
              std::ranges::any_of(p->charges,[](const auto& c){return c.group=="local.bingx.public.requests"&&
                  c.scope==cat::Scope::ip&&c.maximum==10&&c.weight==1;}),"documented UID quota and local shared IP cap");
        ac::PolicySlot slot(admitted);
        ex::RateLimiter limiter;
        Fixture transport(examples,demo);
        ac::PrivateExecutor exec(slot,clock,limiter,transport,nullptr,{},0);
        const auto result=exec.execute({*op,admitted,"reader","ref","",args},contract,{ex::Clock::now()+5s,{}});
        check(result.result.status==g::Status::ok&&result.result.payload&&
              result.result.payload->raw==read(examples/(stem+".success.json"))&&!result.command_state,id);
        if (id!=contract.binding->read_operation) check(transport.paths.size()==2&&
            transport.paths.front()==contract.binding->read_path,"same-key proof before dispatch");
    }
    const auto proof=read(examples/(fixture_stem(contracts.at(positions).binding->read_operation)+".success.json"));
    auto wrong_uid=proof;
    const auto uid_offset=wrong_uid.rfind("10000001");
    check(uid_offset!=std::string::npos,"proof fixture UID");
    wrong_uid.replace(uid_offset,8,"10000002");
    for (const auto& [grant,body,expected] : std::initializer_list<std::tuple<bool,std::string,g::Status>>{
        {false,wrong_uid,g::Status::access_denied},
        {true,wrong_uid,g::Status::access_denied},
        {true,R"({"code":100001,"msg":"Signature verification failed"})",g::Status::auth_failed},
        {true,R"({"code":0,"data":{"uid":"100***001"}})",g::Status::schema_mismatch},
        {true,R"({"code":0,"data":[]})",g::Status::schema_mismatch}
    }) {
        Temp blocked;
        auto access=policy(blocked,demo,grant);
        ac::PolicySlot slot(access);
        ex::RateLimiter limiter;
        Fixture transport(examples,demo);
        transport.proof_override=body;
        ac::PrivateExecutor exec(slot,clock,limiter,transport,nullptr,{},0);
        const auto result=exec.execute({*resolved,access,"reader","ref","","{}"},contracts.at(positions),{ex::Clock::now()+5s,{}});
        check(result.result.status==expected&&!result.result.payload&&
              transport.paths.size()==(grant?1U:0U),"failed proof never dispatches position read");
    }
}
}

int main(int argc,char** argv){
    try {
        check(argc==2,"exchanges root required");
        const fs::path root=argv[1];
        auto registry=g::exchanges::builtin_registry();
        check(registry.has_value(),"registry");
        cat::MultiStore store(std::move(*registry));
        const auto loaded=store.initialize(root);
        check(loaded.has_value(),"catalogs");
        for(bool demo:{false,true})test(**loaded,root/"bingx"/"examples",demo);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "BingX contract regression: " << e.what() << '\n';
        return 1;
    }
}
