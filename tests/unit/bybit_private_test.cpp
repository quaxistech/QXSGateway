#include "exchanges/bybit/private_rest.hpp"
#include "exchanges/bybit/account_inspection.hpp"
#include "exchanges/bybit/reviewed_rest.hpp"
#include "exchanges/bybit/rest_signing.hpp"
#include "exchanges/http_policy.hpp"
#include "exchanges/registry.hpp"
#include "execution/http_response.hpp"
#include <qxs/encoding.hpp>
#include <algorithm>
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
    constexpr auto safe_balance="bybit.v5.asset.balance.account-coin-balance";
    constexpr auto transfer_records="bybit.v5.asset.transfer.unitransfer-list";
    constexpr auto validate_grid="bybit.v5.bot.futures-grid.validate-input";
    constexpr auto detail_grid="bybit.v5.bot.futures-grid.get-detail";
    constexpr auto wallet="bybit.v5.account.wallet-balance";
    constexpr auto account_info="bybit.v5.account.account-info";
    constexpr auto position_info="bybit.v5.position.position";
    constexpr auto open_order="bybit.v5.order.open-order";
    constexpr auto order_history="bybit.v5.order.order-list";
    constexpr auto execution_list="bybit.v5.order.execution";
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

    void market(const cat::MultiRevision& snapshot,const fs::path& examples) {
        const auto bybit=snapshot.exchange("bybit");
        check(bybit&&std::size(g::bybit::public_reads)==23,"three legacy plus 23 compiled market reads");
        for (const auto id:g::bybit::public_reads) {
            const auto leaf=std::string(id.substr(id.rfind('.')+1));
            const auto request=read(examples/(leaf+".request.json"));
            const auto wire=cat::prepare_public_http(*bybit,id,request);
            check(wire&&wire->origin=="https://api.bybit.com"&&wire->path.starts_with("/v5/market/")&&
                  wire->body.empty()&&wire->headers.empty(),"unsigned market fixture");
            check(std::ranges::any_of(wire->charges,[](const auto& charge) {
                return charge.group=="bybit.common-ip"&&charge.maximum==600&&charge.window==5s;
            })&&std::ranges::any_of(wire->charges,[&](const auto& charge) {
                return charge.group=="local."+std::string(id)&&charge.maximum==10&&charge.window==1s;
            }),"shared IP and per-read local limits");
            auto input=bj::parse(request);
            input.as_object()["uid"]="other";
            check(!cat::prepare_public_http(*bybit,id,bj::serialize(input)),"closed public request");
            auto response=bj::parse(read(examples/(leaf+".success.json")));
            check(bybit->validate_response(id,"success",response)==cat::Verdict::valid,
                  "market success fixture");
            if (wire->cursor) {
                check(cat::read_next_cursor(*wire,response).has_value(),"market cursor fixture");
                auto missing=response;
                missing.at("result").as_object().erase("nextPageCursor");
                check(!cat::read_next_cursor(*wire,missing),"missing cursor is not terminal");
            }
            if(leaf=="corporate-action"){
                auto& row=response.at("result").at("list").as_array().front().as_object();
                for(const auto* action:{"ForwardSplit","ReverseSplit"})
                    for(const auto* direction:{"FORWARD","REVERSE"}){
                        row["actionType"]=action;
                        row.at("details").as_object()["splitType"]=direction;
                        check((bybit->validate_response(id,"success",response)==cat::Verdict::valid)==
                              (action[0]==direction[0]),"split direction matches action");
                    }
            }
            response.as_object()["result"]=nullptr;
            check(bybit->validate_response(id,"success",response)!=cat::Verdict::valid,
                  "retCode zero cannot replace a market result");
        }
        const auto prepare=[&](const char* name,std::string_view input) {
            return cat::prepare_public_http(*bybit,std::string("bybit.v5.market.")+name,input);
        };
        check(prepare("instruments",R"({"category":"spot"})")&&
              prepare("instruments",R"({"category":"spot","status":"Trading"})")&&
              !prepare("instruments",R"({"category":"spot","status":"PreLaunch"})")&&
              prepare("instruments",R"({"category":"linear","status":"PreLaunch"})"),"spot trading only");
        check(prepare("mark-kline",R"({"category":"option","symbol":"BTC-25DEC26-90000-C-USDT","interval":"1","limit":500})")&&
              !prepare("mark-kline",R"({"category":"option","symbol":"BTC-25DEC26-90000-C-USDT","interval":"1","limit":501})")&&
              prepare("mark-kline",R"({"symbol":"BTCUSDT","interval":"1","limit":1000})"),
              "mark candle category caps and omitted category");
        check(!prepare("premium-index-kline",R"({"category":"inverse","symbol":"BTCUSD","interval":"1"})")&&
              !prepare("index-kline",R"({"symbol":"BTCUSDT","interval":"1","start":2,"end":1})")&&
              !prepare("delivery-price",R"({"category":"linear","baseCoin":"BTC"})")&&
              !prepare("risk-limit",R"({"category":"inverse","cursor":"a"})"),
              "category and range restrictions");
        check(!prepare("history-fund-rate",R"({"category":"linear","symbol":"BTCUSDT","startTime":1})")&&
              prepare("history-fund-rate",R"({"category":"linear","symbol":"BTCUSDT","endTime":1})")&&
              !prepare("iv",R"({"category":"option","endTime":1})")&&
              prepare("iv",R"({"category":"option","startTime":1700000000000,"endTime":1702592000000})")&&
              !prepare("iv",R"({"category":"option","startTime":1700000000000,"endTime":1702592000001})"),
              "funding and volatility timestamp pairs");
        check(!prepare("long-short-ratio",R"({"category":"linear","symbol":"BTCUSDT","period":"1h","startTime":"18446744073709551616"})")&&
              !prepare("long-short-ratio",R"({"category":"linear","symbol":"BTCUSDT","period":"1h","endTime":"123x"})"),
              "ratio decimal timestamp parsing");
        const auto types=prepare("option-base-coins",R"({"underlyingType":"0,2"})");
        check(types&&types->query=="underlyingType=0%2C2"&&
              !prepare("option-base-coins",R"({"underlyingType":"1,,2"})")&&
              !prepare("option-base-coins",R"({"underlyingType":"5"})"),"option underlying list");
        auto book=bj::parse(read(examples/"rpi-orderbook.success.json"));
        book.at("result").at("a").as_array().front().as_array().pop_back();
        check(bybit->validate_response("bybit.v5.market.rpi-orderbook","success",book)!=cat::Verdict::valid,
              "ordinary price-size pair cannot stand in for an RPI level");
    }

    void vectors(const cat::MultiRevision& snapshot,const fs::path& rsa_file) {
        auto bybit=snapshot.exchange("bybit");
        auto get=cat::prepare_private_http(*bybit,wallet,params);
        check(get&&get->query==query&&get->body.empty(),"exact encoded GET query");
        check(!cat::prepare_public_http(*bybit,wallet,params),"unsigned private request denied");
        check(!cat::prepare_private_http(*bybit,wallet,R"({"accountType":"FUND"})"),"wallet account type");
        check(!cat::prepare_private_http(*bybit,wallet,R"({"accountType":"UNIFIED","coin":"BTC,,ETH"})"),"wallet invalid coin list");
        check(!cat::prepare_private_http(*bybit,wallet,R"({"accountType":"UNIFIED","uid":"42"})"),"unknown account selector");
        check(!cat::prepare_public_http(*bybit,position_info,R"({"category":"linear","symbol":"BTCUSDT"})"),"unsigned position denied");
        check(!cat::prepare_private_http(*bybit,position_info,R"({"category":"linear"})"),"linear position requires symbol or settleCoin");
        check(!cat::prepare_private_http(*bybit,position_info,R"({"category":"linear","symbol":"BTCUSDT","baseCoin":"BTC"})"),"linear position rejects baseCoin");
        check(!cat::prepare_private_http(*bybit,position_info,R"({"category":"inverse","baseCoin":"BTC"})"),"inverse position rejects baseCoin");
        const auto pos=cat::prepare_private_http(*bybit,position_info,R"({"category":"linear","symbol":"BTCUSDT","limit":50})");
        check(pos&&pos->query=="category=linear&symbol=BTCUSDT&limit=50"&&pos->pagination_mode==cat::PaginationMode::cursor,"position exact query and cursor");
        check(!cat::prepare_public_http(*bybit,open_order,R"({"category":"spot"})"),"unsigned open order denied");
        check(!cat::prepare_private_http(*bybit,open_order,R"({"category":"spot","settleCoin":"USDT"})"),"spot open order rejects settleCoin");
        check(!cat::prepare_private_http(*bybit,open_order,R"({"category":"linear"})"),"linear open order requires filter");
        check(cat::prepare_private_http(*bybit,open_order,R"({"category":"option","settleCoin":"USDC"})")&&
              cat::prepare_private_http(*bybit,open_order,R"({"category":"option","settleCoin":"USDT"})")&&
              cat::prepare_private_http(*bybit,execution_list,R"({"category":"linear","settleCoin":"USDT"})"),
              "supported settlement filters");
        const auto open=cat::prepare_private_http(*bybit,open_order,R"({"category":"linear","symbol":"BTCUSDT","openOnly":0,"limit":20})");
        check(open&&open->query=="category=linear&symbol=BTCUSDT&openOnly=0&limit=20"&&open->pagination_mode==cat::PaginationMode::cursor,"open order exact query and cursor");
        check(!cat::prepare_public_http(*bybit,order_history,R"({"category":"linear"})"),"unsigned order history denied");
        for(const auto* id:{open_order,order_history}){
            for(std::string_view category:{"spot","linear","inverse","option"}){
                for(std::string_view filter:{"Order","StopOrder","tpslOrder","OcoOrder","BidirectionalTpslOrder"}){
                    const bj::object input{{"category",category},{"orderFilter",filter},{"symbol","BTCUSDT"}};
                    const bool allowed=category=="spot"||filter=="Order"||
                        (filter=="StopOrder"&&category!="option");
                    check(cat::prepare_private_http(*bybit,id,bj::serialize(input)).has_value()==allowed,
                          "order filter matches product category");
                }
            }
        }
        check(!cat::prepare_private_http(*bybit,order_history,R"({"category":"linear","orderStatus":"Filled,,Cancelled"})"),"invalid orderStatus list");
        check(!cat::prepare_private_http(*bybit,order_history,R"({"category":"linear","startTime":1700000001000,"endTime":1700000000000})"),"order history reversed window");
        check(!cat::prepare_private_http(*bybit,order_history,R"({"category":"linear","startTime":1700000000000,"endTime":1700604800001})"),"order history window exceeds 7 days");
        const auto hist=cat::prepare_private_http(*bybit,order_history,R"({"category":"linear","symbol":"BTCUSDT","orderStatus":"Filled,Cancelled","limit":20})");
        check(hist&&hist->query=="category=linear&symbol=BTCUSDT&orderStatus=Filled%2CCancelled&limit=20"&&hist->pagination_mode==cat::PaginationMode::cursor,"order history exact query and cursor");
        check(!cat::prepare_public_http(*bybit,execution_list,R"({"category":"linear"})"),"unsigned execution list denied");
        check(!cat::prepare_private_http(*bybit,execution_list,R"({"category":"linear","startTime":1700000000000,"endTime":1700604800001})"),"execution list window exceeds 7 days");
        check(!cat::prepare_private_http(*bybit,execution_list,R"({"category":"linear","orderLinkId":"bad id!"})"),"execution list invalid orderLinkId");
        const auto execs=cat::prepare_private_http(*bybit,execution_list,R"({"category":"linear","symbol":"BTCUSDT","limit":50})");
        check(execs&&execs->query=="category=linear&symbol=BTCUSDT&limit=50"&&execs->pagination_mode==cat::PaginationMode::cursor,"execution list exact query and cursor");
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
        check(g::bybit::sign_rest(*get,qxs::encoding::bytes(hmac),{signed_at.timestamp_ms,1500ms}).has_value(),"slow time sample remains signable");
        check(!g::bybit::sign_rest(*get,qxs::encoding::bytes(hmac),{signed_at.timestamp_ms,5001ms}),"uncertain time fails closed");
        get->origin="https://api-testnet.bybit.com";
        check(!g::bybit::sign_rest(*get,qxs::encoding::bytes(hmac),signed_at),"no testnet fallback");
        post.identity.effect=g::Effect::write;
        check(!g::bybit::sign_rest(post,qxs::encoding::bytes(hmac),signed_at),"no write signing");
    }

    std::shared_ptr<const ac::Policy> policy(const Temp& temp,bool different_proof_key,bool child=false,
        std::string_view bot_id={}) {
        const auto secret=temp.path/"fixture.txt";
        put(secret,hmac);
        const auto credentials=[&](const char* id){
            return bj::object{{"id",id},{"account",child?"child":"master"},{"file",secret.string()},{"generation",1},{"effects",bj::array{"read"}}};
        };
        const auto grant=[](const char* operation,const char* key){
            return bj::object{{"operation",operation},{"account_ref","main"},{"credential",key},{"effect","read"}};
        };
        bj::object data{
            {"accounts",bj::array{bj::object{{"id","master"},{"uid",child?"10001":"9007199254740993"},{"master","master"},
                {"exchange","bybit"},{"profile","v5"},{"environment","live"}}}},
            {"account_refs",bj::array{bj::object{{"ref","main"},{"account",child?"child":"master"}}}},
            {"credentials",bj::array{credentials("primary"),credentials("other")}},
            {"principals",bj::array{bj::object{{"id","operator"},{"uid",::geteuid()},
                {"grants",bj::array{grant(wallet,"primary"),grant(account_info,"primary"),
                    grant(position_info,"primary"),grant(open_order,"primary"),
                    grant(order_history,"primary"),grant(execution_list,"primary"),
                    grant(safe_balance,"primary"),grant(transfer_records,"primary"),grant(validate_grid,"primary"),
                    grant(proof,different_proof_key?"other":"primary")}}}}}
        };
        if (child) data.at("accounts").as_array().emplace_back(bj::object{{"id","child"},{"uid","20002"},
            {"master","master"},{"exchange","bybit"},{"profile","v5"},{"environment","live"}});
        if (!bot_id.empty()) {
            auto detail=grant(detail_grid,"primary");
            detail["bybit_bot_ids"]=bj::array{bot_id};
            data.at("principals").as_array().front().as_object().at("grants").as_array().push_back(std::move(detail));
        }
        const auto file=temp.path/"access.json";
        put(file,bj::serialize(data));
        auto loaded=ac::Policy::load(file);
        check(loaded.has_value(),"load protected Bybit policy");
        return std::make_shared<const ac::Policy>(std::move(*loaded));
    }

    struct Fake final:ex::Transport {
        std::string time_raw;
        std::string proof_raw,account_raw,wallet_raw,position_raw,open_order_raw,order_list_raw,execution_raw;
        std::string safe_balance_raw,transfer_records_raw;
        std::string validate_raw,detail_raw;
        unsigned proof_http_status=200;
        unsigned wallet_http_status=200;
        bool provisioning_reads=false;
        unsigned proofs=0,reads=0;
        void request_stop()noexcept override{}
        std::expected<void,ex::WireFailure> send(const cat::PreparedHttp& request,ex::Clock::time_point,
            std::stop_token,Completion completion)override {
            if(request.path=="/v5/market/time"){
                check(request.origin=="https://api.bybit.com"&&request.method==cat::Method::get&&
                    request.headers.empty()&&request.query.empty(),"public signing clock request");
                completion(ex::WireResponse{200,{{"Content-Type","application/json"}},time_raw,0});
                return {};
            }
            const bool validation=request.path=="/v5/fgridbot/validate";
            const bool detail=request.path=="/v5/fgridbot/detail";
            check(request.origin=="https://api.bybit.com"&&request.identity.effect==g::Effect::read&&
                  ((validation||detail)?(request.method==cat::Method::post&&request.query.empty()):(
                    request.method==cat::Method::get&&request.body.empty())),"trusted signed read");
            const ac::SignedFields wire{request.query,request.body,request.headers};
            check(header(wire,"X-BAPI-API-KEY")=="fixture-key"&&header(wire,"X-BAPI-SIGN").size()==64,"same synthetic read key");
            const std::string* raw=nullptr;
            if(request.path=="/v5/user/query-api"){
                check(request.query.empty(),"internal proof route");
                ++proofs;raw=&proof_raw;
            }else if(request.path=="/v5/account/info"){
                check(request.query.empty(),"account state route");
                ++reads;raw=&account_raw;
            }else if(request.path=="/v5/position/list"){
                check(request.query==(provisioning_reads?"category=linear&settleCoin=USDT&limit=50":
                      "category=linear&symbol=BTCUSDT"),"position exact request");
                ++reads;raw=&position_raw;
            }else if(request.path=="/v5/order/realtime"){
                check(request.query==(provisioning_reads?"category=linear&settleCoin=USDT&openOnly=0&limit=20":
                      "category=linear&symbol=BTCUSDT&openOnly=0&limit=20"),"open order exact request");
                ++reads;raw=&open_order_raw;
            }else if(request.path=="/v5/order/history"){
                check(request.query==(provisioning_reads?"category=linear&settleCoin=USDT&limit=20":
                      "category=linear&symbol=BTCUSDT&orderStatus=Filled%2CCancelled&limit=20"),"order history exact request");
                ++reads;raw=&order_list_raw;
            }else if(request.path=="/v5/execution/list"){
                check(request.query==(provisioning_reads?"category=linear&settleCoin=USDT&limit=20":
                      "category=linear&symbol=BTCUSDT&limit=50"),"execution exact request");
                ++reads;raw=&execution_raw;
            }else if(request.path=="/v5/asset/transfer/query-account-coin-balance"){
                check(request.query==(provisioning_reads?
                      "toMemberId=10001&accountType=UNIFIED&toAccountType=FUND&coin=USDT&withTransferSafeAmount=1":
                      "memberId=20002&toMemberId=10001&accountType=UNIFIED&toAccountType=FUND&coin=USDT&withTransferSafeAmount=1"),
                      "safe balance exact scoped request");
                ++reads;raw=&safe_balance_raw;
            }else if(request.path=="/v5/asset/transfer/query-universal-transfer-list"){
                check(request.query=="transferId=a09d8fd1-1b72-456b-9ba7-fb66d76c8d02&coin=USDT&startTime=1699999999000&endTime=1700000001000&fromMemberId=20002&toMemberId=10001&limit=10",
                      "transfer records exact scoped request");
                ++reads;raw=&transfer_records_raw;
            }else if(validation){
                check(request.body==R"({"symbol":"BTCUSDT","cell_number":20,"min_price":"85000.1","max_price":"95000.0","leverage":"3","grid_type":1,"grid_mode":1,"init_margin":"300"})",
                      "exact native validation body");
                ++reads;raw=&validate_raw;
            }else if(detail){
                check(request.body==R"({"bot_id":"9007199254740993"})","exact approved native bot ID");
                ++reads;raw=&detail_raw;
            }else{
                check(request.path=="/v5/account/wallet-balance"&&
                    request.query==(provisioning_reads?"accountType=UNIFIED&coin=USDT":query),"wallet exact request");
                ++reads;raw=&wallet_raw;
            }
            const unsigned status=request.path=="/v5/user/query-api"?proof_http_status:
                request.path=="/v5/account/wallet-balance"?wallet_http_status:200U;
            completion(ex::WireResponse{status,{{"Content-Type","application/json"}},*raw,0});
            return {};
        }
    };

    void provisioning(const cat::MultiRevision& snapshot,const fs::path& examples) {
        Fake upstream;
        upstream.time_raw=read(examples/"time.success.json");
        auto envelope=bj::parse(read(examples/"apikey-info.success.json")).as_object();
        auto& payload=envelope.at("result").as_object();
        payload["readOnly"]=0;
        payload["isMaster"]=false;
        payload["parentUid"]="10001";
        payload["permissions"]=bj::object{{"ContractTrade",bj::array{"Order","Position"}},
            {"Wallet",bj::array{"SubMemberTransferList"}}};
        payload["apiKey"]="provider-echo-must-not-be-returned";
        upstream.proof_raw=bj::serialize(envelope);
        const auto evidence=g::bybit::inspect_subaccount(snapshot,upstream,qxs::encoding::bytes(hmac));
        check(evidence&&evidence->uid=="9007199254740993"&&evidence->parent_uid=="10001"&&
            !evidence->read_only&&evidence->orders&&evidence->positions&&evidence->submember_transfer&&
            !evidence->withdraw&&upstream.proofs==1&&upstream.reads==0,"exact isolated subaccount identity");
        const auto wrong=g::bybit::inspect_subaccount(snapshot,upstream,qxs::encoding::bytes(hmac),
            g::bybit::AccountScope{"9007199254740993","10002"});
        check(!wrong&&wrong.error()==g::Status::access_denied&&upstream.reads==0,"unapproved parent never receives reads");
        upstream.provisioning_reads=true;
        auto account_fixture=bj::parse(read(examples/"account-info.success.json")).as_object();
        account_fixture.erase("retExtInfo");
        account_fixture.erase("time");
        upstream.account_raw=bj::serialize(account_fixture);
        upstream.wallet_raw=read(examples/"wallet-balance.success.json");
        upstream.position_raw=read(examples/"position.success.json");
        upstream.open_order_raw=read(examples/"open-order.success.json");
        upstream.order_list_raw=read(examples/"order-list.success.json");
        upstream.execution_raw=read(examples/"execution.success.json");
        auto balance=bj::parse(read(examples/"account-coin-balance.success.json")).as_object();
        balance.at("result").as_object()["memberId"]="9007199254740993";
        upstream.safe_balance_raw=bj::serialize(balance);
        const g::bybit::AccountScope approved{"9007199254740993","10001"};
        const auto verified=g::bybit::inspect_subaccount(snapshot,upstream,qxs::encoding::bytes(hmac),approved);
        check(verified&&verified->reads.size()==7&&upstream.reads==7&&
            std::ranges::all_of(verified->reads,[](const auto& read){return read.status==g::Status::ok;}),
            "provisioning scoped reads only");
        upstream.wallet_http_status=429;
        upstream.wallet_raw=R"({"retCode":10006,"retMsg":"Too many visits"})";
        const auto throttled=g::bybit::inspect_subaccount(snapshot,upstream,qxs::encoding::bytes(hmac),approved);
        check(throttled&&throttled->reads.size()==7&&upstream.reads==9&&
            throttled->reads.back().status==g::Status::rate_limited&&throttled->reads.back().http_status==0,
            "no additional send after throttling");
        payload["isMaster"]=true;
        upstream.proof_raw=bj::serialize(envelope);
        const auto master=g::bybit::inspect_subaccount(snapshot,upstream,qxs::encoding::bytes(hmac));
        check(!master&&master.error()==g::Status::access_denied,"master account cannot be provisioned");
        const auto before=upstream.proofs;
        const auto invalid=g::bybit::inspect_subaccount(snapshot,upstream,qxs::encoding::bytes("invalid"));
        check(!invalid&&upstream.proofs==before,"invalid key never sends a signed request");
    }

    void execution(const cat::MultiRevision& snapshot,const fs::path& examples) {
        const auto endpoint=snapshot.resolve(wallet);
        const auto state=snapshot.resolve(account_info);
        const auto position=snapshot.resolve(position_info);
        const auto open=snapshot.resolve(open_order);
        const auto history=snapshot.resolve(order_history);
        const auto execs=snapshot.resolve(execution_list);
        const auto time=snapshot.resolve("bybit.v5.market.time");
        check(endpoint&&state&&position&&open&&history&&execs&&time,"catalog signed runtime");
        const auto now=ex::Clock::now();
        const auto wall=std::chrono::system_clock::now();
        const auto oversized=ex::inspect_response(*time,ex::WireResponse{403,{},"oversize",0},
            1,now,now,wall,wall);
        check(oversized.banned&&oversized.cooldown==10min&&!oversized.result.payload&&!oversized.retry,
              "oversized Bybit 403 still bans egress without returning body");
        const auto truncated=ex::inspect_response(*time,std::unexpected(ex::WireFailure{
            g::Status::overloaded,g::DeliveryState::possibly_sent,{},false,true}),1,now,now,wall,wall);
        check(truncated.banned&&truncated.cooldown==10min&&!truncated.result.payload&&!truncated.retry&&
              truncated.result.status==g::Status::overloaded&&truncated.result.http_status==0,
              "unknown status on transport overrun fails closed");
        const auto truncated_200=ex::inspect_response(*time,std::unexpected(ex::WireFailure{
            g::Status::overloaded,g::DeliveryState::possibly_sent,{},false,true,200}),1,now,now,wall,wall);
        check(!truncated_200.banned&&!truncated_200.cooldown&&!truncated_200.retry&&
              truncated_200.result.status==g::Status::overloaded&&truncated_200.result.http_status==200,
              "known 200 on transport overrun does not quarantine Bybit");
        const auto truncated_429=ex::inspect_response(*time,std::unexpected(ex::WireFailure{
            g::Status::overloaded,g::DeliveryState::possibly_sent,{},false,true,429}),1,now,now,wall,wall);
        check(!truncated_429.banned&&truncated_429.cooldown==60s&&!truncated_429.retry&&
              truncated_429.result.status==g::Status::overloaded&&truncated_429.result.http_status==429,
              "known 429 on transport overrun cools down without pool ban");
        const auto truncated_403=ex::inspect_response(*time,std::unexpected(ex::WireFailure{
            g::Status::overloaded,g::DeliveryState::possibly_sent,{},false,true,403}),1,now,now,wall,wall);
        check(truncated_403.banned&&truncated_403.cooldown==10min&&!truncated_403.retry&&
              truncated_403.result.status==g::Status::overloaded&&truncated_403.result.http_status==403,
              "known 403 on transport overrun bans Bybit");
        const auto binance=snapshot.resolve("binance.spot.market.time");
        check(binance.has_value(),"Binance clock");
        const auto truncated_418=ex::inspect_response(*binance,std::unexpected(ex::WireFailure{
            g::Status::overloaded,g::DeliveryState::possibly_sent,{},false,true,418}),1,now,now,wall,wall);
        check(truncated_418.banned&&truncated_418.cooldown==72h&&!truncated_418.retry&&
              truncated_418.result.status==g::Status::overloaded&&truncated_418.result.http_status==418,
              "known 418 on transport overrun applies Binance 72h ban");
        const auto ban=ex::inspect_response(*binance,ex::WireResponse{418,{},"large",0},
            1,now,now,wall,wall);
        check(ban.banned&&ban.cooldown==72h&&!ban.result.payload,"oversized Binance ban");
        for(unsigned status:{429U,403U}){
            const auto limited=ex::inspect_response(*time,
                ex::WireResponse{status,{{"Retry-After","900"}},"large",0},1,now,now,wall,wall);
            check(limited.banned==(status==403)&&limited.cooldown==900s&&!limited.result.payload&&
                  !limited.retry,"oversized response preserves header cooldown");
        }
        ac::PrivateContracts contracts;
        g::bybit::register_private_rest(contracts);
        check(contracts.size()==10&&!contracts.contains(proof)&&!contracts.contains("bybit.v5.order.create")&&
              !contracts.contains("bybit.v5.bot.futures-grid.create")&&!contracts.contains("bybit.v5.asset.transfer.unitransfer"),
              "closed private allowlist");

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
        upstream.position_raw=read(examples/"position.success.json");
        upstream.open_order_raw=read(examples/"open-order.success.json");
        upstream.order_list_raw=read(examples/"order-list.success.json");
        upstream.execution_raw=read(examples/"execution.success.json");
        const auto bybit=snapshot.exchange("bybit");
        const auto check_page=[&](const char* id,const std::string& raw){
            auto response=bj::parse(raw);
            auto& page=response.at("result").as_object();
            check(bybit->validate_response(id,"success",response)==cat::Verdict::valid,
                  "signed page fixture");
            page.erase("nextPageCursor");
            check(bybit->validate_response(id,"success",response)!=cat::Verdict::valid,
                  "signed page requires a cursor even on the last page");
            page["nextPageCursor"]=nullptr;
            check(bybit->validate_response(id,"success",response)!=cat::Verdict::valid,
                  "signed page rejects null cursor");
        };
        check_page(position_info,upstream.position_raw);
        check_page(open_order,upstream.open_order_raw);
        check_page(order_history,upstream.order_list_raw);
        check_page(execution_list,upstream.execution_raw);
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
        check(run(matching,*execs,R"({"category":"spot","settleCoin":"USDT"})").result.status==g::Status::invalid_request&&
              run(matching,*open,R"({"category":"option","settleCoin":"BTC"})").result.status==g::Status::invalid_request&&
              upstream.proofs==0&&upstream.reads==0,"unsupported settlement denied before proof");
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
        result=run(matching,*position,R"({"category":"linear","symbol":"BTCUSDT"})").result;
        check(result.status==g::Status::ok&&result.payload&&result.payload->raw==upstream.position_raw&&upstream.proofs==3&&upstream.reads==3,
              "signed position list");
        result=run(matching,*open,R"({"category":"linear","symbol":"BTCUSDT","openOnly":0,"limit":20})").result;
        check(result.status==g::Status::ok&&result.payload&&result.payload->raw==upstream.open_order_raw&&upstream.proofs==4&&upstream.reads==4,
              "signed open orders");
        result=run(matching,*history,R"({"category":"linear","symbol":"BTCUSDT","orderStatus":"Filled,Cancelled","limit":20})").result;
        check(result.status==g::Status::ok&&result.payload&&result.payload->raw==upstream.order_list_raw&&upstream.proofs==5&&upstream.reads==5,
              "signed order history");
        result=run(matching,*execs,R"({"category":"linear","symbol":"BTCUSDT","limit":50})").result;
        check(result.status==g::Status::ok&&result.payload&&result.payload->raw==upstream.execution_raw&&upstream.proofs==6&&upstream.reads==6,
              "signed execution list");
        // Отдельный RateLimiter: у /v5/user/query-api лимит 10/с на UID,
        // а сценарии ошибок ниже проверяют контракты доказательства, не квоту.
        ex::RateLimiter proof_limits;
        const auto run_proof=[&](std::shared_ptr<const ac::Policy> local,const cat::ResolvedOperation& operation,
            std::string_view request,std::string_view ref="main") {
            ac::PolicySlot slot(local);
            ac::PrivateExecutor executor(slot,clock,proof_limits,upstream,nullptr,{},0);
            return executor.execute({operation,local,"operator",std::string(ref),{},std::string(request)},
                contracts.at(operation.operation->identity.id),{ex::Clock::now()+2s,{}});
        };
        auto bad=bj::parse(proof_raw).as_object();
        bad.at("result").as_object()["userID"]=9007199254740992LL;
        upstream.proof_raw=bj::serialize(bad);
        result=run_proof(matching,*endpoint,params).result;
        check(result.status==g::Status::access_denied&&!result.payload&&upstream.proofs==7&&upstream.reads==6,"wrong exact UID does not disclose proof or wallet");
        bad=bj::parse(proof_raw).as_object();
        bad.at("result").as_object()["readOnly"]=0;
        upstream.proof_raw=bj::serialize(bad);
        result=run_proof(matching,*endpoint,params).result;
        check(result.status==g::Status::access_denied&&!result.payload&&upstream.proofs==8&&upstream.reads==6,"read-write key rejected before wallet");
        bad.at("result").as_object()["readOnly"]=2;
        upstream.proof_raw=bj::serialize(bad);
        result=run_proof(matching,*endpoint,params).result;
        check(result.status!=g::Status::ok&&!result.payload&&upstream.proofs==9&&upstream.reads==6,"unknown key mode rejected before wallet");
        upstream.proof_raw=R"({"retCode":10002,"retMsg":"time window"})";
        result=run_proof(matching,*endpoint,params).result;
        check(result.status==g::Status::auth_failed&&!result.payload&&upstream.proofs==10&&upstream.reads==6,"time-window error fail closed");
        upstream.proof_raw=proof_raw;
        upstream.wallet_raw=R"({"retCode":10005,"retMsg":"permission denied"})";
        result=run_proof(matching,*endpoint,params).result;
        check(result.status==g::Status::access_denied&&result.attempts==1&&upstream.proofs==11&&upstream.reads==7,"exchange permission error not retried");
        bad=bj::parse(proof_raw).as_object();
        bad.at("result").as_object()["parentUid"]="123";
        upstream.proof_raw=bj::serialize(bad);
        result=run_proof(matching,*endpoint,params).result;
        check(result.status!=g::Status::ok&&!result.payload&&upstream.reads==7,"wrong parent hides proof and prevents read");
        upstream.proof_raw=proof_raw;
        upstream.wallet_raw=R"({"retCode":10006,"retMsg":"Too many visits"})";
        result=run_proof(matching,*endpoint,params).result;
        check(result.status==g::Status::rate_limited&&upstream.reads==8,"wallet UID throttled");
        result=run_proof(matching,*state,"{}").result;
        check(result.status==g::Status::ok&&upstream.reads==9,"wallet cooldown does not block proof or account info");
        result=run_proof(matching,*endpoint,params).result;
        check(result.status==g::Status::rate_limited&&upstream.reads==9,"wallet cooldown enforced before send");
        ac::PolicySlot shared_slot(matching);
        ex::RateLimiter cache_limits;
        ac::PrivateExecutor cached(shared_slot,clock,cache_limits,upstream,nullptr,{},0);
        auto bound=contracts.at(account_info);
        const auto cached_read=[&]{
            return cached.execute({*state,matching,"operator","main",{},"{}"},bound,
                {ex::Clock::now()+2s,{}});
        };
        check(cached_read().result.status==g::Status::ok,"prime same-key proof cache");
        const auto before=upstream.proofs;
        bound.binding->read_path="/v5/account/info";
        result=cached_read().result;
        check(result.status==g::Status::config_error&&!result.payload&&upstream.proofs==before&&
              upstream.reads==10,"cached proof cannot bypass route validation");
        // Verify HTTP 429 on proof propagates http_status without disclosing proof RAW.
        ex::RateLimiter p429_limits;
        ac::PolicySlot p429_slot(matching);
        ac::PrivateExecutor p429_exec(p429_slot,clock,p429_limits,upstream,nullptr,{},0);
        upstream.proof_http_status=429;
        upstream.proof_raw=R"({"retCode":10006,"retMsg":"Too many visits"})";
        const auto p429=p429_exec.execute({*endpoint,matching,"operator","main",{},std::string(params)},
            contracts.at(wallet),{ex::Clock::now()+2s,{}}).result;
        upstream.proof_http_status=200;
        upstream.proof_raw=proof_raw;
        check(p429.status==g::Status::rate_limited&&p429.http_status==429&&!p429.payload,
              "proof HTTP 429 preserves http_status without disclosing proof body");

        auto balance=snapshot.resolve(safe_balance);
        auto records=snapshot.resolve(transfer_records);
        check(balance&&records,"scoped asset read routes");
        auto child=policy(temp,false,true);
        ac::PolicySlot transfer_slot(child);
        ex::RateLimiter transfer_limits;
        auto child_proof=bj::parse(proof_raw).as_object();
        auto& identity=child_proof.at("result").as_object();
        identity["userID"]=20002;
        identity["parentUid"]="10001";
        identity["isMaster"]=false;
        identity["permissions"]=bj::object{{"Wallet",bj::array{}}};
        upstream.proof_raw=bj::serialize(child_proof);
        upstream.safe_balance_raw=read(examples/"account-coin-balance.success.json");
        upstream.transfer_records_raw=read(examples/"unitransfer-list.success.json");
        auto balance_params=bj::parse(read(examples/"account-coin-balance.request.json")).as_object();
        const auto records_params=read(examples/"unitransfer-list.request.json");
        ac::PrivateExecutor no_wallet(transfer_slot,clock,transfer_limits,upstream,nullptr,{},0);
        const auto invoke=[&](ac::PrivateExecutor& executor,const cat::ResolvedOperation& operation,std::string request) {
            return executor.execute({operation,child,"operator","main",{},std::move(request)},
                contracts.at(operation.operation->identity.id),{ex::Clock::now()+2s,{}}).result;
        };
        const auto calls_before=upstream.proofs+upstream.reads;
        auto wrong=balance_params;
        wrong["toMemberId"]="10002";
        check(invoke(no_wallet,*balance,bj::serialize(wrong)).status==g::Status::access_denied&&
              upstream.proofs+upstream.reads==calls_before,"unregistered parent rejected before network");
        check(invoke(no_wallet,*balance,bj::serialize(balance_params)).status==g::Status::ok,
              "proved child safe balance");
        const auto before_missing_claim=upstream.reads;
        check(invoke(no_wallet,*records,records_params).status==g::Status::access_denied&&
              upstream.reads==before_missing_claim,"cached proof lacks wallet permission");
        identity["permissions"]=bj::object{{"Wallet",bj::array{"SubMemberTransferList"}}};
        upstream.proof_raw=bj::serialize(child_proof);
        ac::PolicySlot wallet_slot(child);
        ac::PrivateExecutor with_wallet(wallet_slot,clock,transfer_limits,upstream,nullptr,{},0);
        check(invoke(with_wallet,*balance,bj::serialize(balance_params)).status==g::Status::ok&&
              invoke(with_wallet,*records,records_params).status==g::Status::ok,
              "cached proof preserves wallet claim");
        auto wrong_records=bj::parse(upstream.transfer_records_raw).as_object();
        wrong_records.at("result").as_object().at("list").as_array().front().as_object()["fromMemberId"]="999";
        upstream.transfer_records_raw=bj::serialize(wrong_records);
        auto wrong_record=invoke(with_wallet,*records,records_params);
        check(wrong_record.status==g::Status::schema_mismatch&&!wrong_record.payload,
              "foreign transfer result never disclosed");
        auto bad_balance=bj::parse(upstream.safe_balance_raw).as_object();
        bad_balance.at("result").as_object().at("balance").as_object()["walletBalance"]="unknown";
        upstream.safe_balance_raw=bj::serialize(bad_balance);
        const auto invalid_balance=invoke(with_wallet,*balance,bj::serialize(balance_params));
        check(invalid_balance.status==g::Status::schema_mismatch&&!invalid_balance.payload,
              "malformed wallet balance never disclosed");
        upstream.safe_balance_raw=R"({"retCode":10005,"retMsg":"private provider message"})";
        const auto withheld=invoke(with_wallet,*balance,bj::serialize(balance_params));
        check(withheld.status==g::Status::access_denied&&!withheld.payload,
              "unverified provider error is withheld");
        const auto validate=snapshot.resolve(validate_grid);
        check(validate.has_value(),"native Grid validation descriptor");
        const auto validate_params=read(examples/"validate-input.request.json");
        upstream.validate_raw=read(examples/"validate-input.success.json");
        check(invoke(with_wallet,*validate,validate_params).status==g::Status::ok,"documented native validation");
        auto ambiguous=bj::parse(upstream.validate_raw).as_object();
        ambiguous.at("result").as_object()["status_code"]=200;
        upstream.validate_raw=bj::serialize(ambiguous);
        const auto unexpected=invoke(with_wallet,*validate,validate_params);
        check(unexpected.status==g::Status::schema_mismatch&&!unexpected.payload,"ambiguous nested success denied");
        const auto invalid_range=[&](std::string_view key,std::string_view from,std::string_view to) {
            auto response=bj::parse(read(examples/"validate-input.success.json")).as_object();
            response.at("result").as_object()[key]=bj::object{{"from",from},{"to",to}};
            upstream.validate_raw=bj::serialize(response);
            const auto outcome=invoke(with_wallet,*validate,validate_params);
            return outcome.status==g::Status::schema_mismatch&&!outcome.payload;
        };
        check(invalid_range("investment","100.01","100.001")&&invalid_range("cell_number","2.5","50"),
              "inverted Decimal and fractional cell ranges denied");
        auto protections=bj::parse(validate_params).as_object();
        protections["trailing_stop_per"]="5";
        const auto before_protection=upstream.reads;
        check(invoke(with_wallet,*validate,bj::serialize(protections)).status==g::Status::access_denied&&
              upstream.reads==before_protection,"unconfirmed protection units denied before upstream");
        protections.erase("trailing_stop_per");
        protections["min_price"]="095000.000";
        check(invoke(with_wallet,*validate,bj::serialize(protections)).status==g::Status::access_denied&&
              upstream.reads==before_protection,"numerically equal price bounds denied before upstream");

        const auto detail=snapshot.resolve(detail_grid);
        check(detail.has_value(),"native Grid detail descriptor");
        auto approved_bot=policy(temp,false,true,"9007199254740993");
        auto other_bot=policy(temp,false,true,"9007199254740994");
        ac::PolicySlot detail_slot(approved_bot);
        ex::RateLimiter detail_limits;
        ac::PrivateExecutor reader(detail_slot,clock,detail_limits,upstream,nullptr,{},0);
        const auto detail_request=read(examples/"get-detail.request.json");
        upstream.detail_raw=read(examples/"get-detail.success.json");
        const auto read_detail=[&](std::string request) {
            return reader.execute({*detail,approved_bot,"operator","main",{},std::move(request)},
                contracts.at(detail_grid),{ex::Clock::now()+2s,{}}).result;
        };
        const auto before_detail=upstream.proofs+upstream.reads;
        check(read_detail(R"({"bot_id":"9007199254740994"})").status==g::Status::access_denied&&
            upstream.proofs+upstream.reads==before_detail,"foreign bot denied before proof");
        check(read_detail(detail_request).status==g::Status::ok,"approved bot detail");
        auto wrong_bot=bj::parse(upstream.detail_raw).as_object();
        wrong_bot.at("result").as_object().at("detail").as_object()["bot_id"]="9007199254740994";
        upstream.detail_raw=bj::serialize(wrong_bot);
        const auto mismatched=read_detail(detail_request);
        check(mismatched.status==g::Status::schema_mismatch&&!mismatched.payload,"foreign detail concealed");
        check(!detail_slot.can_publish(approved_bot,*other_bot)&&detail_slot.publish(approved_bot,child),
            "bot grants require restart to widen and allow revocation");
        check(read_detail(detail_request).status==g::Status::access_denied,"detail denied after revocation");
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
        market(**snapshot,fs::path(argv[1])/"bybit/examples");
        vectors(**snapshot,argv[2]);
        provisioning(**snapshot,fs::path(argv[1])/"bybit/examples");
        execution(**snapshot,fs::path(argv[1])/"bybit/examples");
        std::cout<<"Bybit exact HMAC/RSA, clock, account proof and private read contracts passed\n";
        return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
