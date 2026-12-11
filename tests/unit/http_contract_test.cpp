#include "catalog/http_contract.hpp"
#include "exchanges/registry.hpp"
#include <qxs/json.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace
{
    namespace cat=quaxis::gateway::catalog;
    namespace ex=quaxis::gateway::exchanges;
    namespace bj=boost::json;
    namespace fs=std::filesystem;
    using namespace std::chrono_literals;
    using E=cat::PrepareIssue;
    void check(bool result,const char* label) {if (!result) throw std::runtime_error(label);}
    struct Temp {
        fs::path path;
        Temp() {auto s=(fs::temp_directory_path()/"qxs-http-contract-XXXXXX").string();
            const auto* p=::mkdtemp(s.data());check(p!=nullptr,"mkdtemp");path=p;}
        ~Temp(){std::error_code ec;fs::remove_all(path,ec);}
        Temp(const Temp&)=delete;
        Temp& operator=(const Temp&)=delete;
    };
    bj::value read(const fs::path& path) {
        auto value=qxs::load_json(path);check(value.has_value(),"read fixture");return std::move(*value);
    }
    void write(const fs::path& path,const bj::value& value) {
        std::ofstream out(path,std::ios::binary|std::ios::trunc);out<<bj::serialize(value)<<'\n';
        out.close();check(static_cast<bool>(out),"write fixture");
    }
    cat::PreparedHttp prepare(const cat::MultiRevision& snapshot,std::string_view id,std::string_view raw) {
        auto resolved=snapshot.resolve(id);check(resolved.has_value(),"resolve descriptor");
        auto result=cat::prepare_public_http(*resolved->revision,id,raw);
        if (!result) throw std::runtime_error("prepare failed: "+std::string(id)+" issue="+std::to_string(static_cast<int>(result.error())));
        return std::move(*result);
    }
    void reject(const cat::MultiRevision& snapshot,std::string_view id,std::string_view raw,E issue=E::invalid_parameters) {
        auto resolved=snapshot.resolve(id);check(resolved.has_value(),"resolve for rejection");
        auto result=cat::prepare_public_http(*resolved->revision,id,raw);
        check(!result && result.error()==issue,"request must be rejected");
    }
    void weight(const cat::PreparedHttp& req,std::uint64_t expected) {
        unsigned windows=0;
        for (const auto& charge:req.charges) if (charge.group=="local.binance.spot.request-weight") {
            check(charge.weight==expected,"calculated weight");
            check((charge.window==1s && charge.maximum==100) || (charge.window==60s && charge.maximum==1200),"quota window");
            ++windows;
        }
        check(windows==2,"both quota windows");
    }
    void fixtures(const fs::path& root,const cat::MultiRevision& snapshot) {
        // Все объявленные runtime descriptors, а не только отдельные
        // примеры: проверяем запрос и success fixture для каждой новой операции.
        for (const char* exchange:{"bitget","binance","bingx","bybit","gate"}) {
            const auto dir=root/exchange;
            const auto manifest=read(dir/"manifest.json");
            for (const auto& name:manifest.as_object().at("operations").as_array()) {
                const auto operations=read(dir/std::string(name.as_string().data(),name.as_string().size()));
                for (const auto& descriptor:operations.as_array()) {
                    const auto& d=descriptor.as_object();
                    const auto id=std::string(d.at("id").as_string().c_str());
                    const auto last=id.substr(id.rfind('.')+1);
                    const auto request=dir/"examples"/(last+".request.json");
                    const auto success=dir/"examples"/(last+".success.json");
                    if (!fs::exists(request)) continue; // прежние time/UTA fixtures проверяются отдельно
                    const auto params=read(request);
                    (void)prepare(snapshot,id,bj::serialize(params));
                    const auto resolved=snapshot.resolve(id);check(resolved.has_value(),"fixture resolve");
                    check(resolved->revision->validate_response(id,"success",read(success))==cat::Verdict::valid,"new success fixture");
                }
            }
        }
    }
    void synthetic(const fs::path& source,const cat::Registry& registry) {
        // Проверяем общий serializer и deny-by-default header policy без
        // выдуманного внешнего API. Только временный локальный fixture.
        Temp tmp;
        const auto dir=tmp.path/"binance";fs::create_directories(dir);
        for (const char* file:{"manifest.json","profiles.json","coverage.json","errors.json","protocols.json"})
            fs::copy_file(source/"binance"/file,dir/file);
        for (const char* sub:{"schemas","rest"}) fs::copy(source/"binance"/sub,dir/sub,fs::copy_options::recursive);
        const auto file=dir/"rest/spot-v3/market.json";
        auto operations=read(file);
        auto& op=operations.as_array()[0].as_object();
        op["method"]="POST";op["retry"]="none";op["body_format"]="form";
        op["parameters"]=bj::parse(R"([{"name":"values","in":"query","serialization":"repeated"},{"name":"list","in":"query","serialization":"comma_separated"},{"name":"memo","in":"body"},{"name":"x-example","in":"header"}])");
        write(dir/"schemas/empty-request.json",bj::parse(R"({"type":"object","properties":{"values":{"type":"array","items":{"type":"string"}},"list":{"type":"array","items":{"type":"string"}},"memo":{"type":"string"},"x-example":{"type":"string"}},"required":["values","list","memo","x-example"],"additionalProperties":false})"));
        write(file,operations);
        const auto* adapter=registry.find("binance");check(adapter!=nullptr,"test adapter");
        auto trust=adapter->trust;
        check(!cat::Revision::load(dir,trust),"untrusted custom header");
        trust.rest_profiles.at("spot-v3").parameter_headers.insert("x-example");
        auto loaded=cat::Revision::load(dir,trust);check(loaded.has_value(),"synthetic form descriptor");
        constexpr auto id="binance.spot.market.time";
        auto form=cat::prepare_public_http(**loaded,id,R"({"memo":"a + b&c","x-example":"test","values":["a+b","x&y"],"list":["a","b"]})");
        check(form && form->query=="values=a%2Bb&values=x%26y&list=a%2Cb" &&
            form->body=="memo=a+%2B+b%26c" && form->content_type=="application/x-www-form-urlencoded" &&
            form->headers.size()==1 && form->headers[0].first=="x-example" && form->headers[0].second=="test","form/repeat/CSV/header wire bytes");
        auto injection=cat::prepare_public_http(**loaded,id,R"({"memo":"ok","x-example":"bad\r\nHost: evil","values":["a"],"list":["b"]})");
        check(!injection,"header CRLF injection");
        auto comma=cat::prepare_public_http(**loaded,id,R"({"memo":"ok","x-example":"ok","values":["a"],"list":["a,b"]})");
        check(!comma,"ambiguous CSV");
        // Один и тот же schema/request в JSON body: никаких form bytes.
        op["body_format"]="json";
        write(file,operations);loaded=cat::Revision::load(dir,trust);check(loaded.has_value(),"synthetic JSON descriptor");
        auto body=cat::prepare_public_http(**loaded,id,R"({"memo":"0.000000000000000000123","x-example":"ok","values":["a"],"list":["b"]})");
        check(body && body->body==R"({"memo":"0.000000000000000000123"})" && body->content_type=="application/json","exact decimal string body");
        // Policy не имеет права разрешить транспортный Host даже явно.
        trust.rest_profiles.at("spot-v3").parameter_headers.insert("host");
        check(!cat::Revision::load(dir,trust),"transport header forbidden");
    }
    void test(const fs::path& root) {
        auto registry=ex::builtin_registry();check(registry.has_value(),"registry");
        cat::MultiStore store(*registry);auto snapshot=store.initialize(root);check(snapshot.has_value(),"catalog set");
        const auto& s=**snapshot;
        constexpr auto price="binance.spot.market.price-ticker",rules="binance.spot.market.execution-rules";
        auto one=prepare(s,price,R"({"symbol":"BTCUSDT"})");
        check(one.target()=="/api/v3/ticker/price?symbol=BTCUSDT" && one.origin=="https://api.binance.com" && one.body.empty(),"single ticker wire");weight(one,2);
        auto several=prepare(s,price,R"({"symbols":["BTCUSDT","ETHUSDT"]})");
        check(several.query=="symbols=%5B%22BTCUSDT%22%2C%22ETHUSDT%22%5D","JSON array in query");weight(several,4);
        weight(prepare(s,price,"{}"),4);
        weight(prepare(s,rules,R"({"symbols":["BTCUSDT","ETHUSDT","SOLUSDT"]})"),6);
        weight(prepare(s,rules,"{}"),40);
        reject(s,price,R"({"symbol":"BTCUSDT","symbols":["ETHUSDT"]})");
        reject(s,price,R"({"symbol":"BTCUSDT","symbol":"ETHUSDT"})");
        reject(s,price,R"({"symbol":1.25})",E::indeterminate_precision);
        reject(s,price,R"({"url":"https://evil.example"})");
        auto limited=cat::prepare_public_http(*s.exchange("binance"),price,R"({"symbol":"BTCUSDT"})",4);
        check(!limited && limited.error()==E::resource_limit,"bounded request input");
        constexpr auto pair="gate.v4.spot.currency-pair";
        auto path=prepare(s,pair,R"({"currency_pair":"BTC_USDT"})");
        check(path.path=="/api/v4/spot/currency_pairs/BTC_USDT" && path.query.empty(),"path substitution");
        for (auto raw:{R"({"currency_pair":".."})",R"({"currency_pair":"BTC/USDT"})",R"({"currency_pair":"%2F"})",R"({"currency_pair":"https://evil"})",R"({})"}) reject(s,pair,raw);
        auto bingx=prepare(s,"bingx.swap.market.ticker",R"({"symbol":"BTC-USDT"})");
        check(bingx.target()=="/openApi/swap/v2/quote/ticker?symbol=BTC-USDT","BingX query");
        auto bitget=prepare(s,"bitget.uta.market.instruments",R"({"symbol":"BTCUSDT","category":"SPOT"})");
        check(bitget.query=="category=SPOT&symbol=BTCUSDT","descriptor order, not JSON input order");
        constexpr auto instruments="bybit.v5.market.instruments";
        auto page=prepare(s,instruments,R"({"category":"linear","limit":200,"cursor":"next+page="})");
        check(page.query=="category=linear&limit=200&cursor=next%2Bpage%3D" && page.cursor.has_value(),"cursor query");
        auto token=cat::read_next_cursor(page,bj::parse(R"({"result":{"nextPageCursor":"next+page="}})"));
        check(token && *token && **token=="next+page=","opaque next page");
        auto last=cat::read_next_cursor(page,bj::parse(R"({"result":{"nextPageCursor":""}})"));
        check(last && !*last,"terminal page");
        check(!cat::read_next_cursor(page,bj::object{}),"missing cursor not terminal");
        check(!cat::read_next_cursor(page,bj::parse(R"({"result":{"nextPageCursor":"abc"}})"),2),"cursor bound");
        auto spot=prepare(s,instruments,R"({"category":"spot"})");
        check(!spot.cursor && !cat::read_next_cursor(spot,bj::object{}),"spot has no cursor pagination");
        reject(s,instruments,R"({"category":"spot","cursor":"abc"})");
        reject(s,instruments,R"({"category":"spot","limit":100})");
        fixtures(root,s);synthetic(root,*registry);
    }
}
int main(int argc,char** argv) {
    try {check(argc==2,"exchange root required");test(argv[1]);std::cout<<"HTTP contract checks passed\n";return EXIT_SUCCESS;}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return EXIT_FAILURE;}
}
