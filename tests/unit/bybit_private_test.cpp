#include "exchanges/bybit/private_rest.hpp"
#include "exchanges/bybit/rest_signing.hpp"
#include "exchanges/http_policy.hpp"
#include "exchanges/registry.hpp"
#include <qxs/encoding.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
    namespace g=quaxis::gateway;
    namespace ac=g::access;
    namespace cat=g::catalog;
    namespace ex=g::execution;
    namespace bj=boost::json;
    namespace fs=std::filesystem;
    using namespace std::chrono_literals;
    constexpr auto marker="QXG-BYBIT-V5-LIVE-1\n";
    constexpr auto hmac="QXG-BYBIT-V5-LIVE-1\nHMAC-SHA256\nfixture-key\nfixture-secret\n";
    constexpr auto proof="bybit.v5.user.apikey-info";
    constexpr auto wallet="bybit.v5.account.wallet-balance";
    constexpr auto account_info="bybit.v5.account.account-info";
    constexpr auto params=R"({"coin":"USDT,USDC","accountType":"UNIFIED"})";
    constexpr auto query="accountType=UNIFIED&coin=USDT%2CUSDC";
    constexpr auto exact_body=R"({ "quantity": "0.0000000000000000001", "label":"A+B" })";

    void check(bool valid,const char* message){if(!valid)throw std::runtime_error(message);}
    std::string read(const fs::path& path) {
        std::ifstream input(path,std::ios::binary);
        check(input.is_open(),"open fixture");
        return {std::istreambuf_iterator<char>(input),{}};
    }

    struct Temp {
        fs::path path;
        Temp(){
            auto name=(fs::temp_directory_path()/"qxg-bybit-test-XXXXXX").string();
            const auto* dir=::mkdtemp(name.data());
            check(dir!=nullptr,"temporary policy directory");
            path=dir;
        }
        ~Temp(){std::error_code error;fs::remove_all(path,error);}
    };

    void put(const fs::path& path,std::string_view contents) {
        std::ofstream out(path);
        out<<contents;
        out.close();
        check(bool(out)&&::chmod(path.c_str(),0600)==0,"protected test file");
    }

    std::string_view header(const ac::SignedFields& fields,std::string_view name) {
        const auto found=std::ranges::find(fields.headers,name,[](const auto& pair){return std::string_view(pair.first);});
        check(found!=fields.headers.end(),"missing signing header");
        return found->second;
    }

    void vectors(const cat::MultiRevision& snapshot,const fs::path& rsa_file) {
        auto bybit=snapshot.exchange("bybit");
        auto get=cat::prepare_private_http(*bybit,wallet,params);
        check(get&&get->query==query&&get->body.empty(),"exact encoded GET query");
        check(!cat::prepare_public_http(*bybit,wallet,params),"unsigned private request denied");
        check(!cat::prepare_private_http(*bybit,wallet,R"({"accountType":"FUND"})"),"wallet account type");
        check(!cat::prepare_private_http(*bybit,wallet,R"({"accountType":"UNIFIED","coin":"BTC,,ETH"})"),"wallet invalid coin list");
        check(!cat::prepare_private_http(*bybit,wallet,R"({"accountType":"UNIFIED","uid":"42"})"),"unknown account selector");
        const auto signed_at=ac::SigningTime{1700000000000LL,1ms};

        auto post=*get;
        post.identity.id="bybit.v5.fixture.post-read";
        post.path="/v5/fixture";
        post.method=cat::Method::post;
        post.query.clear();
        post.body=exact_body;
        post.content_type="application/json";
        const auto rsa=std::string(marker)+"RSA-SHA256\nfixture-key\n"+read(rsa_file);

        // HMAC vectors from Python hmac; RSA vectors from OpenSSL dgst -sha256
        // over the same literal preimage using the existing synthetic RSA key.
        const auto verify=[&](const cat::PreparedHttp& request,std::string_view material,std::string_view expected) {
            const auto fields=g::bybit::sign_rest(request,qxs::encoding::bytes(material),signed_at);
            check(fields&&fields->query==request.query&&fields->body==request.body&&fields->headers.size()==4,
                  "signer changes no wire bytes");
            check(header(*fields,"X-BAPI-SIGN")==expected&&header(*fields,"X-BAPI-API-KEY")=="fixture-key"&&
                  header(*fields,"X-BAPI-RECV-WINDOW")=="5000"&&header(*fields,"X-BAPI-TIMESTAMP")=="1700000000000",
                  "independent Bybit signature vector");
        };
        verify(*get,hmac,"b960405fac1fc8779526e20b3ef67c341b9c37cbcb84f827d5da06cf3609bda1");
        verify(post,hmac,"2ee6dea750f156a649f2cbf8e44f2d92f7145be5a5cafcc7b91a51e965516337");
        verify(*get,rsa,"UVViAgOKpuIRHbyaXo6Wzdj81vYnrJCiloF/g/Jo+ao1TxGJVht6aDfNmzTpm/ZA6Mo+ZJT/UaXL7ZcrhEjVxzes9AKIMiVZXFi1NXr91jOAYy+p268oJWqS7s6YJcp3qChFJepZE7czH7X1nc1ao4CRM/onQwwC7hE5U2hUAFQpPLKLwyhvAwqr/jocRrKECQeavhU1oj49ulVd5pPj5z/aZsqW0BqhVd3wx2Lj5Mbtu0tziiynnzw5Le5G4Q4rsn6aOryGnIcazqgDiXC2HrDyN56Rgi+3MslMYymhtcWl14nvIUhaD+S8S9IHqK/gApqa7dCjWNe8cPRy+C0zAg==");
        verify(post,rsa,"d8BQNJLfPUXKt+6CNNU9eCt++lISr7NMzpFthG3j4JoodV7i04DWMRBbKoimCLR2VP7ewOX7sVpSDw0VYvGhZuT22aTnmb+LmgMirWmsYg/NssEAfb90RWxX4EyWnP32WiEAEfIaK5tAAPBzR1QF4vHhyHRt6l/8y6kNMgX1PdPBy5caKVWv5N+nMa9K4xPnf/HlXF4qyT9pA6o1+n+cZ1LAE8jdf5BOSkYfB5ZgsGPcf7ZROIfaiJUA13SGj25Zuubhj2vH4M0XkRRl6T4FIovRxWMj/N5jA/THyVwttIwq3GaUD3RiWz9DGSYSwwEKpKdNMcr4YNBbgixB7DVZwg==");
        get->query.clear();
        verify(*get,hmac,"d1f4071ee0e10d7d1f69322c9a922444d32257979a8092f96de5bd33aa3e9b7b");
        check(!g::bybit::sign_rest(*get,qxs::encoding::bytes(hmac),{signed_at.timestamp_ms,501ms}),"uncertain time fails closed");
        get->origin="https://api-testnet.bybit.com";
        check(!g::bybit::sign_rest(*get,qxs::encoding::bytes(hmac),signed_at),"no testnet fallback");
        post.identity.effect=g::Effect::write;
        check(!g::bybit::sign_rest(post,qxs::encoding::bytes(hmac),signed_at),"no write signing");
    }

    std::shared_ptr<const ac::Policy> policy(const Temp& temp,bool different_proof_key) {
        const auto secret=temp.path/"fixture.txt";
        put(secret,hmac);
        const auto credentials=[&](const char* id){
            return bj::object{{"id",id},{"account","master"},{"file",secret.string()},{"generation",1},{"effects",bj::array{"read"}}};
        };
        const auto grant=[](const char* operation,const char* key){
            return bj::object{{"operation",operation},{"account_ref","main"},{"credential",key},{"effect","read"}};
        };
        const bj::object data{
            {"accounts",bj::array{bj::object{{"id","master"},{"uid","9007199254740993"},{"master","master"},
                {"exchange","bybit"},{"profile","v5"},{"environment","live"}}}},
            {"account_refs",bj::array{bj::object{{"ref","main"},{"account","master"}}}},
            {"credentials",bj::array{credentials("primary"),credentials("other")}},
            {"principals",bj::array{bj::object{{"id","operator"},{"uid",::geteuid()},
                {"grants",bj::array{grant(wallet,"primary"),grant(account_info,"primary"),
                    grant(proof,different_proof_key?"other":"primary")}}}}}
        };
        const auto file=temp.path/"access.json";
        put(file,bj::serialize(data));
        auto loaded=ac::Policy::load(file);
        check(loaded.has_value(),"load protected Bybit policy");
        return std::make_shared<const ac::Policy>(std::move(*loaded));
    }

    struct Fake final:ex::Transport {
        std::string proof_raw,account_raw,wallet_raw;
        unsigned proofs=0,reads=0;
        void request_stop()noexcept override{}
        std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& request,ex::Clock::time_point,
            std::stop_token,Completion completion)override {
            check(request.origin=="https://api.bybit.com"&&request.method==cat::Method::get&&request.body.empty(),"trusted signed read");
            const ac::SignedFields wire{request.query,request.body,request.headers};
            check(header(wire,"X-BAPI-API-KEY")=="fixture-key"&&header(wire,"X-BAPI-SIGN").size()==64,"same synthetic read key");
            const std::string* raw=nullptr;
            if(request.path=="/v5/user/query-api"){
                check(request.query.empty(),"internal proof route");
                ++proofs;raw=&proof_raw;
            }else if(request.path=="/v5/account/info"){
                check(request.query.empty(),"account state route");
                ++reads;raw=&account_raw;
            }else{
                check(request.path=="/v5/account/wallet-balance"&&request.query==query,"wallet exact request");
                ++reads;raw=&wallet_raw;
            }
            completion(ex::WireResponse{200,{{"Content-Type","application/json"}},*raw,0});
            return {};
        }
    };

    void execution(const cat::MultiRevision& snapshot,const fs::path& examples) {
        const auto endpoint=snapshot.resolve(wallet);
        const auto state=snapshot.resolve(account_info);
        const auto time=snapshot.resolve("bybit.v5.market.time");
        check(endpoint&&state&&time,"catalog signed runtime");
        ac::PrivateContracts contracts;
        g::bybit::register_private_rest(contracts);
        check(contracts.size()==2&&!contracts.contains(proof)&&!contracts.contains("bybit.v5.order.create"),"closed private allowlist");

        const auto time_doc=bj::parse(R"({"result":{"timeNano":"1700000000000123456"}})");
        const auto sample=g::exchanges::server_time_ms(time->operation->identity,time_doc,{});
        check(sample==1700000000000LL,"clock uses exact exchange ns");
        ac::SigningClock clock;
        check(clock.publish(time->operation->identity,{*sample,0,1ms,ex::Clock::now()}),"publish live clock sample");
        auto demo=time->operation->identity;
        demo.environment=g::Environment::demo;
        check(!clock.estimate(demo,"v5",20s,500ms),"clock environment isolation");

        Temp temp;
        Fake upstream;
        upstream.account_raw=read(examples/"account-info.success.json");
        upstream.wallet_raw=read(examples/"wallet-balance.success.json");
        const auto proof_raw=read(examples/"apikey-info.success.json");
        upstream.proof_raw=proof_raw;
        ex::RateLimiter limits;
        const auto run=[&](std::shared_ptr<const ac::Policy> local,const cat::ResolvedOperation& operation,
            std::string_view request,std::string_view ref="main") {
            ac::PolicySlot slot(local);
            ac::PrivateExecutor executor(slot,clock,limits,upstream,nullptr,{},0);
            return executor.execute({operation,local,"operator",std::string(ref),{},std::string(request)},
                contracts.at(operation.operation->identity.id),{ex::Clock::now()+2s,{}});
        };
        auto matching=policy(temp,false);
        auto mismatch=policy(temp,true);
        check(run(mismatch,*endpoint,params).result.status==g::Status::access_denied&&upstream.proofs==0,
              "grant with different credential denied before network");
        check(run(matching,*endpoint,params,"foreign").result.status==g::Status::access_denied&&upstream.proofs==0,
              "foreign alias rejected");
        auto result=run(matching,*endpoint,params).result;
        check(result.status==g::Status::ok&&result.payload&&result.payload->raw==upstream.wallet_raw&&upstream.proofs==1&&upstream.reads==1,
              "UID proof and exact wallet RAW");
        result=run(matching,*state,"{}").result;
        check(result.status==g::Status::ok&&result.payload&&result.payload->raw==upstream.account_raw&&upstream.proofs==2&&upstream.reads==2,
              "signed account state");
        auto bad=bj::parse(proof_raw).as_object();
        bad.at("result").as_object()["userID"]=9007199254740992LL;
        upstream.proof_raw=bj::serialize(bad);
        result=run(matching,*endpoint,params).result;
        check(result.status==g::Status::access_denied&&!result.payload&&upstream.reads==2,"wrong exact UID does not disclose proof or wallet");
        bad=bj::parse(proof_raw).as_object();
        bad.at("result").as_object()["readOnly"]=0;
        upstream.proof_raw=bj::serialize(bad);
        result=run(matching,*endpoint,params).result;
        check(result.status!=g::Status::ok&&!result.payload&&upstream.reads==2,"read-write key rejected before wallet");
        upstream.proof_raw=R"({"retCode":10002,"retMsg":"time window"})";
        result=run(matching,*endpoint,params).result;
        check(result.status==g::Status::auth_failed&&!result.payload&&upstream.reads==2,"time-window error fail closed");
        upstream.proof_raw=proof_raw;
        upstream.wallet_raw=R"({"retCode":10005,"retMsg":"permission denied"})";
        result=run(matching,*endpoint,params).result;
        check(result.status==g::Status::access_denied&&result.attempts==1&&upstream.reads==3,"exchange permission error not retried");
    }
}

int main(int argc,char** argv){
    try {
        check(argc==3,"expected catalog root and synthetic RSA fixture");
        auto registry=g::exchanges::builtin_registry();
        check(registry.has_value(),"builtin registry");
        cat::MultiStore store(std::move(*registry));
        const auto snapshot=store.initialize(argv[1]);
        check(snapshot.has_value(),"compiled catalog");
        vectors(**snapshot,argv[2]);
        execution(**snapshot,fs::path(argv[1])/"bybit/examples");
        std::cout<<"Bybit exact HMAC/RSA, clock, account proof and private read contracts passed\n";
        return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
