#include "exchanges/bitget/reviewed_rest.hpp"
#include "catalog/catalog.hpp"
#include "exchanges/bitget/catalog_policy.hpp"
#include <qxs/json.hpp>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <unistd.h>

namespace
{
    namespace cat=quaxis::gateway::catalog;
    namespace bg=quaxis::gateway::bitget;
    namespace fs=std::filesystem;
    namespace bj=boost::json;
    constexpr std::string_view uta="bitget.uta.market.time";
    constexpr std::string_view unregistered="bitget.unregistered.operation";
    constexpr std::string_view rpi="bitget.uta.market.rpi-symbols";
    constexpr std::string_view tickers="bitget.uta.market.tickers";
    const fs::path uta_file="rest/uta-v3/market.json";
    void check(bool ok,const char* label) { if (!ok) throw std::runtime_error(label); }
    struct Temp {
        fs::path path;
        Temp() {
            auto name=(fs::temp_directory_path()/"qxs-catalog-XXXXXX").string();
            char* made=::mkdtemp(name.data());
            if (!made) throw std::runtime_error("mkdtemp failed");
            path=made;
        }
        ~Temp() { std::error_code ec; fs::remove_all(path,ec); }
        Temp(const Temp&)=delete;
        Temp& operator=(const Temp&)=delete;
    };
    bj::value read(const fs::path& path) {
        auto result=qxs::load_json(path); check(result.has_value(),"fixture read"); return std::move(*result);
    }
    void write(const fs::path& path,const bj::value& value) {
        std::ofstream out(path,std::ios::binary|std::ios::trunc);
        out << bj::serialize(value) << '\n'; out.close(); check(static_cast<bool>(out),"fixture write");
    }
    void raw_write(const fs::path& path,std::string_view value) {
        std::ofstream out(path,std::ios::binary|std::ios::trunc);
        out.write(value.data(),static_cast<std::streamsize>(value.size())); out.close(); check(static_cast<bool>(out),"raw fixture write");
    }
    void copy_fixture(const fs::path& source,const fs::path& destination) {
        // Исследовательский corpus не нужен для runtime теста. Копируем
        // только используемые declared directories и базовые документы.
        fs::create_directories(destination);
        for (const char* name : {"manifest.json","profiles.json","coverage.json","errors.json","protocols.json"})
            fs::copy_file(source/name,destination/name);
        for (const char* name : {"schemas","rest","examples"})
            fs::copy(source/name,destination/name,fs::copy_options::recursive);
    }
    template<class Change> void mutate(const fs::path& path,Change change) {
        auto document=read(path); change(document); write(path,document);
    }
    void set_revision(const fs::path& path,std::string_view revision) {
        mutate(path/"manifest.json",[&](bj::value& doc){ doc.as_object()["revision"]=std::string(revision); });
    }
    void test(const fs::path& source) {
        using V=cat::Verdict;
        const auto trust=bg::catalog_trust();
        auto loaded=cat::Revision::load(source,trust); check(loaded.has_value(),"load baseline");
        auto first=*loaded; check(first->operation_count()==quaxis::gateway::bitget::reviewed::descriptor_count,"descriptor count");
        const auto* op=first->find(uta); check(op && op->path=="/api/v3/market/time" && op->coverage==cat::Coverage::live_verified,"UTA time");
        check(op->rate_limits.size()==1 && op->rate_limits.front().maximum==20,"UTA rate");
        const auto* rpi_op=first->find(rpi);
        check(rpi_op && !rpi_op->rate_limits.empty() && rpi_op->rate_limits.front().maximum==10,"RPI rate");
        const auto* profile=first->profile("uta-v3");
        check(profile && !profile->rate_limits.empty() && profile->rate_limits.front().maximum==8000,"common quota");
        check(!first->find(unregistered) && !first->profile("unapproved-profile"),"unapproved profile excluded");
        const auto* ticker_op=first->find(tickers);
        check(ticker_op && ticker_op->parameters.size()==2,"query mapping");
        check(first->find("not-registered")==nullptr,"unknown operation");
        check(first->coverage_record(uta) && first->coverage_record(uta)->status==cat::Coverage::live_verified,"coverage");
        check(first->error("uta-v3","40009") && !first->error("uta-v3","40009")->retryable_read,"auth error");
        check(first->error("uta-v3","never") == nullptr,"unknown error");
        check(first->validate_request(uta,bj::object{})==V::valid,"empty params");
        check(first->validate_request(uta,bj::object{{"url","https://example.com"}})==V::invalid,"unknown params");
        check(first->validate_request(uta,bj::array{})==V::invalid,"object required");
        check(first->validate_request(tickers,bj::object{{"category","SPOT"}})==V::valid,"required query parameter");
        check(first->validate_request(tickers,bj::object{{"category","SPOT"},{"symbol","BTCUSDT"}})==V::valid,"optional query parameter");
        check(first->validate_request(tickers,bj::object{})==V::invalid,"missing category");
        check(first->validate_request(tickers,bj::object{{"category","spot"}})==V::invalid,"wrong enum case");
        check(first->validate_response(tickers,"success",read(source/"examples/uta-tickers.success.json"))==V::valid,"ticker example");
        check(first->validate_response(uta,"success",read(source/"examples/uta-time.success.json"))==V::valid,"UTA example");
        check(first->validate_response(unregistered,"success",bj::object{})==V::indeterminate,"unregistered response");
        check(first->validate_response(rpi,"success",read(source/"examples/uta-rpi-symbols.success.json"))==V::valid,"RPI example");
        check(first->validate_response(uta,"success",bj::parse(R"({"code":"00000","msg":"success","requestTime":1,"data":{"serverTime":"1"}})"))==V::invalid,"UTA microseconds required");
        check(first->validate_response(uta,"exchange_error",bj::parse(R"({"code":"40017","msg":"error"})"))==V::valid,"synthetic error");
        check(first->validate_response(uta,"exchange_error",read(source/"examples/uta-time.success.json"))==V::invalid,"success not an error");
        check(first->validate_response(uta,"unknown",bj::object{})==V::indeterminate,"unknown variant");
        Temp tmp;
        // Ни один отрицательный тест не редактирует исходный каталог.
        auto rejects=[&](auto change,const char* reason) {
            auto path=tmp.path/"bad"; copy_fixture(source,path); change(path);
            auto bad=cat::Revision::load(path,trust); check(!bad,reason); fs::remove_all(path);
        };
        rejects([](const fs::path& p){ mutate(p/"profiles.json",[](bj::value& d){d.as_array()[0].as_object()["origin"]="https://evil.example";}); },"origin allowlist");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["path"]="/api/v3/../b";}); },"dot segments");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["path"]="/api/v2/public/time";}); },"obsolete path in UTA");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["path"]="/api/v30/market/time";}); },"prefix boundary");
        rejects([](const fs::path& p){ mutate(p/"profiles.json",[](bj::value& d){auto extra=d.as_array()[0]; extra.as_object()["id"]="unapproved-profile"; d.as_array().push_back(std::move(extra));}); },"unapproved profile");
        rejects([](const fs::path& p){ mutate(p/"profiles.json",[](bj::value& d){d.as_array()[0].as_object()["environment"]="demo";}); },"live origin cannot be relabelled demo");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["path"]="/a?x=1";}); },"query in path");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){auto& a=d.as_array(); auto duplicate=a[0]; duplicate.as_object()["path"]="/api/v3/synthetic/duplicate-id"; a.push_back(std::move(duplicate));}); },"duplicate ID");
        rejects([](const fs::path& p){
            // Два разных ID и две корректные записи coverage не должны
            // позволять зарегистрировать один внешний method/path дважды.
            mutate(p/uta_file,[](bj::value& d){auto duplicate=d.as_array()[0];
                duplicate.as_object()["id"]="bitget.uta.synthetic.alias";
                d.as_array().push_back(std::move(duplicate));});
            mutate(p/"coverage.json",[](bj::value& d){auto duplicate=d.as_array()[0];
                duplicate.as_object()["id"]="bitget.uta.synthetic.alias";
                d.as_array().push_back(std::move(duplicate));});
        },"duplicate external endpoint");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["kind"]="mcp";}); },"unsupported kind");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["effect"]="withdraw";}); },"anonymous side effect");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["auth"]="unknown";}); },"unknown auth");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["request_schema"]="missing.json";}); },"missing schema");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["parameters"]=bj::array{bj::object{{"name","x"},{"in","query"}}};}); },"mapping mismatch");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["rate_limits"].as_array()[0].as_object()["weight"]=21;}); },"invalid weight");
        // Wire array разрешён только для одного required array body field.
        rejects([](const fs::path& p){mutate(p/"schemas/private-trade-place-batch-request.json",[](bj::value& d){d.as_object().at("properties").as_object()["orders"]=bj::object{{"type","string"}};});},"array body schema required");
        rejects([](const fs::path& p){mutate(p/"schemas/private-trade-place-batch-request.json",[](bj::value& d){d.as_object().at("properties").as_object().at("orders").as_object()["minItems"]=0;});},"nonempty array body schema required");
        rejects([](const fs::path& p){mutate(p/"rest/uta-v3/private-rest-r13.json",[](bj::value& d){d.as_array()[0].as_object().at("parameters").as_array()[0].as_object()["in"]="query";});},"array body mapping cannot become query");
        rejects([](const fs::path& p){ mutate(p/uta_file,[](bj::value& d){
            auto& a=d.as_array(); auto& first_rate=a[0].as_object()["rate_limits"].as_array()[0].as_object();
            auto& next_rate=a[1].as_object()["rate_limits"].as_array()[0].as_object();
            next_rate["group"]=first_rate.at("group");
        }); },"shared quota mismatch");
        rejects([](const fs::path& p){ mutate(p/"coverage.json",[](bj::value& d){d.as_array()[0].as_object()["status"]="READY";}); },"unverified readiness");
        rejects([](const fs::path& p){ mutate(p/"coverage.json",[](bj::value& d){d.as_array().pop_back();}); },"missing coverage");
        rejects([](const fs::path& p){ mutate(p/"manifest.json",[](bj::value& d){d.as_object()["profiles"]="../profiles.json";}); },"path traversal");
        rejects([](const fs::path& p){ mutate(p/"manifest.json",[](bj::value& d){d.as_object()["schema_version"]=2;}); },"version mismatch");
        rejects([](const fs::path& p){ raw_write(p/"manifest.json",R"({"schema_version":1,"schema_version":1})"); },"duplicate JSON key");
        rejects([&](const fs::path& p){fs::remove(p/"profiles.json"); fs::create_symlink(fs::absolute(source/"profiles.json"),p/"profiles.json");},"symlink");
        auto changed=tmp.path/"changed"; copy_fixture(source,changed); set_revision(changed,"r2");
        // Синтетическая смена пути только в test fixture, не endpoint Bitget.
        rejects([](const fs::path& p){mutate(p/uta_file,[](bj::value& d){d.as_array()[0].as_object()["path"]="/api/v3/synthetic/test-only";});},"reviewed route cannot change without approval");
        rejects([](const fs::path& p){mutate(p/"schemas/private-account-transfer-request.json",[](bj::value& d){d.as_object().at("properties").as_object().at("amount").as_object()["maxLength"]=999;});},"reviewed schema cannot change without approval");
        cat::Store store; check(!store.snapshot(),"new store empty");
        check(store.reload(source,trust).has_value(),"initial load");
        auto held=store.snapshot(); const auto* borrowed=held->find(uta);
        auto invalid=tmp.path/"invalid"; copy_fixture(changed,invalid); raw_write(invalid/"manifest.json","invalid");
        check(!store.reload(invalid,trust) && store.snapshot()==held,"failed reload retains old");
        check(!store.reload(source,trust),"same revision cannot change");
        std::atomic<bool> stop=false, failure=false;
        std::atomic<std::uint64_t> observations=0;
        std::vector<std::jthread> readers;
        for (int i=0;i<8;++i) readers.emplace_back([&](std::stop_token token){
            while (!token.stop_requested() && !stop.load()) {
                auto snap=store.snapshot(); const auto* operation=snap?snap->find(uta):nullptr;
                if (!operation || operation->identity.catalog_revision!=snap->id() ||
                    operation->path!="/api/v3/market/time") failure=true;
                ++observations;
            }
        });
        // Не используем sleep в качестве условия успешности concurrency.
        // Время ожидания ограничено, jthread в destructor отменяет читателей.
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (observations.load()<100 && std::chrono::steady_clock::now()<until) std::this_thread::yield();
        const auto next=store.reload(changed,trust);
        stop=true; readers.clear();
        check(next && !failure && observations>=100,"concurrent snapshot");
        check(store.snapshot()->id()=="r2" && borrowed->path=="/api/v3/market/time","old revision lifetime");
        auto incompatible=tmp.path/"incompatible"; copy_fixture(changed,incompatible); set_revision(incompatible,"r3");
        // Несовместимая смена метода под тем же operation ID остаётся
        // структурно валидной, но Store обязан отказать в публикации.
        mutate(incompatible/uta_file,[](bj::value& d){ auto& changed_operation=d.as_array()[0].as_object(); changed_operation["method"]="POST"; changed_operation["retry"]="none"; });
        check(!cat::Revision::load(incompatible,trust),"incompatible candidate lacks new review");
        check(!store.reload(incompatible,trust) && store.snapshot()->id()=="r2","incompatible identity");
        check(store.reload(source,trust).has_value() && store.snapshot()->id()==held->id(),"explicit rollback");
    }
}
int main(int argc,char** argv) {
    try { check(argc==2,"catalog path required"); test(argv[1]); std::cout<<"Catalog checks passed\n"; return EXIT_SUCCESS; }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return EXIT_FAILURE; }
}
