#include "exchanges/bitget/reviewed_rest.hpp"
#include "exchanges/registry.hpp"
#include <qxs/json.hpp>
#include <array>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace
{
    namespace cat = quaxis::gateway::catalog;
    namespace ex = quaxis::gateway::exchanges;
    namespace fs = std::filesystem;
    namespace bj = boost::json;
    using quaxis::gateway::Environment;
    using quaxis::gateway::Access;
    using quaxis::gateway::Effect;
    using quaxis::gateway::OperationKind;
    constexpr std::string_view bitget_id = "bitget.uta.market.time";
    constexpr std::string_view binance_id = "binance.spot.market.time";
    constexpr std::array<std::string_view,5> names{"bitget","binance","bingx","bybit","gate"};
    struct Case {
        std::string_view exchange, id, profile, origin, path, success_file, error_file, code;
        cat::EnvelopeRule envelope;
        unsigned error_http;
    };
    const std::array cases{
        Case{"bitget",bitget_id,"uta-v3","https://api.bitget.com","/api/v3/market/time",
            "uta-time.success.json","","40017",{"code",cat::CodeType::string,"00000"},200},
        Case{"binance",binance_id,"spot-v3","https://api.binance.com","/api/v3/time",
            "time.success.json","time.error.json","-1003",{"code",cat::CodeType::integer,std::nullopt},429},
        Case{"bingx","bingx.swap.market.time","swap-v2","https://open-api.bingx.com","/openApi/swap/v2/server/time",
            "time.success.json","time.error.json","100410",{"code",cat::CodeType::integer,"0"},200},
        Case{"bybit","bybit.v5.market.time","v5","https://api.bybit.com","/v5/market/time",
            "time.success.json","time.error.json","10006",{"retCode",cat::CodeType::integer,"0"},200},
        Case{"gate","gate.v4.spot.time","v4","https://api.gateio.ws","/api/v4/spot/time",
            "time.success.json","time.error.json","TOO_MANY_REQUESTS",{"label",cat::CodeType::string,std::nullopt},429}
    };
    void check(bool ok, const char* message) {
        if (!ok) throw std::runtime_error(message);
    }
    struct Temp {
        fs::path path;
        Temp() {
            auto name=(fs::temp_directory_path()/"qxs-multi-catalog-XXXXXX").string();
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
    template<class Change> void mutate(const fs::path& path,Change change) {
        auto document=read(path); change(document); write(path,document);
    }
    void set_revision(const fs::path& path,std::string_view revision) {
        mutate(path/"manifest.json",[&](bj::value& doc){ doc.as_object()["revision"]=std::string(revision); });
    }
    void copy_fixture(const fs::path& source,const fs::path& destination) {
        // Никакой копии research corpus. Только declared runtime fixtures.
        fs::create_directories(destination);
        for (const char* name : {"manifest.json","profiles.json","coverage.json","errors.json","protocols.json"})
            fs::copy_file(source/name,destination/name);
        for (const char* name : {"schemas","rest","examples"})
            fs::copy(source/name,destination/name,fs::copy_options::recursive);
    }
    void check_contracts(const fs::path& source,const cat::MultiRevision& snapshot) {
        using V=cat::Verdict;
        using R=cat::ResponseKind;
        for (const auto& c : cases) {
            const auto resolved=snapshot.resolve(c.id);
            check(resolved.has_value(),"registered operation resolves");
            const auto& op=*resolved->operation;
            const auto* profile=resolved->revision->profile(c.profile);
            check(profile && profile->origin==c.origin && profile->environment==Environment::live,"trusted profile");
            check(op.identity.exchange==c.exchange && op.identity.profile==c.profile &&
                op.identity.environment==Environment::live && op.identity.kind==OperationKind::rest &&
                op.identity.access==Access::public_data && op.identity.effect==Effect::read &&
                op.identity.catalog_revision==resolved->revision->id(),"operation identity");
            auto expected_coverage=cat::Coverage::documented;
            if(c.exchange=="bitget"||c.exchange=="bingx"||c.exchange=="bybit")expected_coverage=cat::Coverage::live_verified;
            check(op.path==c.path && op.method==cat::Method::get && op.auth=="none" &&
                op.permissions.empty() && op.coverage==expected_coverage && !op.cache_ttl,
                "public time descriptor");
            check(resolved->envelope==c.envelope,"profile envelope isolation");
            check(resolved->revision->validate_request(c.id,bj::object{})==V::valid,"empty request");
            check(resolved->revision->validate_request(c.id,bj::object{{"host","evil"}})==V::invalid,"unknown param");
            const auto dir=source/std::string(c.exchange)/"examples";
            auto success=read(dir/std::string(c.success_file));
            auto error=c.error_file.empty()?bj::parse(R"({"code":"40017","msg":"error"})"):
                read(dir/std::string(c.error_file));
            check(resolved->revision->validate_response(c.id,"success",success)==V::valid,"success schema");
            check(resolved->revision->validate_response(c.id,"exchange_error",error)==V::valid,"error schema");
            check(resolved->revision->validate_response(c.id,"success",error)==V::invalid,"error not success schema");
            check(resolved->revision->validate_response(c.id,"exchange_error",success)==V::invalid,"success not error schema");
            auto classification=cat::classify_response(c.envelope,200,&success);
            check(classification.kind==R::success,"success envelope");
            classification=cat::classify_response(c.envelope,c.error_http,&error);
            check(classification.kind==(c.error_http==200?R::exchange_error:R::http_error) &&
                classification.exchange_code==c.code,"exchange error classification");
            check(cat::classify_response(c.envelope,429,&success).kind==R::http_error,"HTTP status has precedence");
            check(cat::classify_response(c.envelope,200,nullptr).kind==R::malformed,"invalid JSON cannot succeed");
            check(cat::classify_response(c.envelope,503,nullptr).kind==R::http_error,"non-JSON HTTP error");
        }
        auto wrong=bj::parse(R"({"code":0,"retCode":"0"})");
        check(cat::classify_response({"code",cat::CodeType::string,"00000"},200,&wrong).kind==R::malformed,"Bitget code string");
        check(cat::classify_response({"retCode",cat::CodeType::integer,"0"},200,&wrong).kind==R::malformed,"Bybit retCode integer");
        wrong=bj::parse(R"({"code":0.0})");
        check(cat::classify_response({"code",cat::CodeType::integer,"0"},200,&wrong).kind==R::malformed,"no floating code coercion");
        check(!snapshot.resolve("bitget.spot.market.time") && !snapshot.resolve("binance.uta.market.time") &&
            !snapshot.resolve("../bitget") && !snapshot.resolve("not-registered"),"unregistered IDs fail closed");
    }
    void check_extension(const fs::path& source,const cat::Registry& registry,const fs::path& root) {
        const auto* adapter=registry.find("binance"); check(adapter!=nullptr,"Binance registered");
        check(!cat::Registry::create({*adapter,*adapter}),"duplicate exchange");
        auto synthetic=*adapter;
        synthetic.trust.protocol_trust={};
        synthetic.trust.exchange="../synthetic";
        check(!cat::Registry::create({synthetic}),"invalid exchange directory");
        synthetic.trust.exchange="synthetic";
        auto broken=synthetic; broken.envelopes.clear();
        check(!cat::Registry::create({broken}),"missing profile envelope");
        // Это исключительно тестовый адаптер. Данные и trust используются
        // только для offline unit test, production registry не меняется.
        const auto dir=root/"synthetic"; copy_fixture(source/"binance",dir);
        mutate(dir/"manifest.json",[](bj::value& d){d.as_object().erase("protocols");d.as_object()["exchange"]="synthetic";d.as_object()["revision"]="synthetic-r1";});
        mutate(dir/"coverage.json",[](bj::value& d){auto& array=d.as_array(); while (array.size()>1) array.pop_back(); array[0].as_object()["id"]="synthetic.spot.market.time";});
        mutate(dir/"rest/spot-v3/market.json",[](bj::value& d){auto& array=d.as_array(); while (array.size()>1) array.pop_back(); array[0].as_object()["id"]="synthetic.spot.market.time";});
        std::vector<cat::AdapterDefinition> definitions;
        for (const auto& [name,definition] : registry.entries()) { (void)name; definitions.push_back(definition); }
        definitions.push_back(std::move(synthetic));
        auto test_registry=cat::Registry::create(std::move(definitions));
        check(test_registry.has_value(),"static extension point");
        cat::MultiStore test_store(std::move(*test_registry));
        auto loaded=test_store.initialize(root);
        check(loaded && (*loaded)->exchange_count()==6 && (*loaded)->resolve("synthetic.spot.market.time") && (*loaded)->resolve(binance_id),"test adapter without core changes");
        check(!registry.find("synthetic"),"synthetic not in production registry");
    }
    void test(const fs::path& source) {
        auto registry=ex::builtin_registry(); check(registry.has_value(),"builtin registry");
        check(registry->entries().size()==names.size(),"all mandatory exchanges");
        for (const auto name : names) {
            const auto* adapter=registry->find(name);
            check(adapter,"adapter available");
            if(name=="bitget"||name=="bingx")
                check(adapter->trust.signed_auth==std::set<std::string,std::less<>>{std::string(name)+"-rest-v1"},"exact private auth contract");
            else if(name=="bybit")
                check(adapter->trust.signed_auth==std::set<std::string,std::less<>>{"bybit-rest-v5"},"exact Bybit private auth contract");
            else check(adapter->trust.signed_auth.empty(),"no private auth for deferred adapters");
        }
        Temp tmp;
        cat::MultiStore store(*registry);
        check(!store.snapshot() && !store.initialize(tmp.path) && !store.snapshot(),"missing catalog set not published");
        for (const auto name : names) copy_fixture(source/std::string(name),tmp.path/std::string(name));
        auto loaded=store.initialize(tmp.path);
        check(loaded && (*loaded)->exchange_count()==5 && (*loaded)->operation_count()==quaxis::gateway::bitget::reviewed::descriptor_count+51,"all five loaded atomically");
        const auto first=store.snapshot();
        check(first==*loaded && !store.initialize(tmp.path),"initial publication once");
        check_contracts(source,*first);
        const auto held=first->resolve(bitget_id); check(held.has_value(),"held operation");
        constexpr std::array<std::string_view,1> unknown{"unregistered"};
        constexpr std::array<std::string_view,2> duplicate{"bitget","bitget"};
        constexpr std::array<std::string_view,2> changed{"bitget","binance"};
        check(!store.reload(tmp.path,unknown) && !store.reload(tmp.path,duplicate) &&
            !store.reload(tmp.path,changed) && store.snapshot()==first,"reject unknown duplicate unchanged revisions");
        set_revision(tmp.path/"bitget","bitget-test-r3");
        set_revision(tmp.path/"binance","binance-test-r2");
        mutate(tmp.path/"binance/profiles.json",[](bj::value& d){d.as_array()[0].as_object()["origin"]="https://api.bybit.com";});
        check(!store.reload(tmp.path,changed) && store.snapshot()==first,"one bad exchange rejects entire transaction");
        mutate(tmp.path/"binance/profiles.json",[](bj::value& d){d.as_array()[0].as_object()["origin"]="https://api.binance.com";});
        const auto held_stream=first->resolve_stream("binance.spot.ws.book-ticker");
        check(held_stream.has_value(),"held stream");
        mutate(tmp.path/"binance/protocols.json",[](bj::value& d){d.as_object()["streams"].as_array()[0].as_object()["channel"]="invalid";});
        check(!store.reload(tmp.path,changed) && store.snapshot()==first,"bad protocol rejects all changes");
        mutate(tmp.path/"binance/protocols.json",[](bj::value& d){d.as_object()["streams"].as_array()[0].as_object()["channel"]="bookTicker";});
        // Синтетическая смена пути — только в временном test fixture.
        mutate(tmp.path/"bitget/rest/uta-v3/market.json",[](bj::value& d){d.as_array()[0].as_object()["path"]="/api/v3/synthetic/time";});
        check(!store.reload(tmp.path,changed) && store.snapshot()==first,"unreviewed route rejects atomic reload");
        mutate(tmp.path/"bitget/rest/uta-v3/market.json",[](bj::value& d){d.as_array()[0].as_object()["path"]="/api/v3/market/time";});
        std::atomic<bool> failed=false;
        std::atomic<unsigned> observations=0;
        std::vector<std::jthread> readers;
        for (int i=0;i<4;++i) readers.emplace_back([&](std::stop_token token){
            while (!token.stop_requested()) {
                auto snap=store.snapshot();
                auto bg=snap->resolve(bitget_id), bn=snap->resolve(binance_id);
                if (!bg || !bn) { failed=true; continue; }
                const bool new_bg=bg->revision->id()=="bitget-test-r3";
                const bool new_bn=bn->revision->id()=="binance-test-r2";
                if (new_bg!=new_bn || (new_bg && bg->operation->path!="/api/v3/market/time") ||
                    (!new_bg && bg->operation->path!="/api/v3/market/time")) failed=true;
                ++observations;
            }
        });
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while (observations.load()<100 && std::chrono::steady_clock::now()<until) std::this_thread::yield();
        auto next=store.reload(tmp.path,changed);
        readers.clear();
        check(next && !failed && observations>=100,"coherent multi-exchange snapshots");
        check(store.snapshot()==*next && (*next)->exchange("bybit")==first->exchange("bybit") &&
            (*next)->exchange("gate")==first->exchange("gate"),"unchanged revision ownership");
        check(held->operation->path=="/api/v3/market/time" && held->revision->id()==first->exchange("bitget")->id(),"old resolved operation survives reload");
        const auto new_stream=(*next)->resolve_stream("binance.spot.ws.book-ticker");
        check(new_stream && held_stream->descriptor->identity.catalog_revision==held_stream->revision->id() &&
            new_stream->descriptor->identity.catalog_revision==new_stream->revision->id() &&
            held_stream->revision!=new_stream->revision,"old stream survives reload");
        // Два concurrent reload одной новой ревизии не могут оба пройти.
        set_revision(tmp.path/"binance","binance-test-r3");
        constexpr std::array<std::string_view,1> bn_only{"binance"};
        std::atomic<unsigned> published=0;
        std::atomic<bool> unexpected_error=false;
        auto concurrent=[&]{
            auto result=store.reload(tmp.path,bn_only);
            if (result) ++published;
            else if (result.error().issue!=cat::Issue::concurrent_reload &&
                result.error().issue!=cat::Issue::incompatible_revision) unexpected_error=true;
        };
        std::jthread a(concurrent), b(concurrent); a.join(); b.join();
        check(published==1 && !unexpected_error && store.snapshot()->exchange("binance")->id()=="binance-test-r3","one winner concurrent reload");
        check_extension(source,*registry,tmp.path);
    }
}
int main(int argc,char** argv) {
    try { check(argc==2,"exchanges root required"); test(argv[1]); std::cout<<"Multi-exchange catalog checks passed\n"; return EXIT_SUCCESS; }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return EXIT_FAILURE; }
}
