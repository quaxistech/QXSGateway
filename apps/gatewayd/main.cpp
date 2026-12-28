#include "core/application.hpp"
#include "access/service.hpp"
#include "access/mcp_access.hpp"
#include "core/config.hpp"
#include "exchanges/registry.hpp"
#include <quaxis/gateway/http.hpp>
#include <quaxis/gateway/websocket.hpp>
#include "execution/bingx_probe_capture.hpp"
#include "execution/ws_codec.hpp"
#include "execution/qxs_http_transport.hpp"
#include "exchanges/bitget/agent_hub.hpp"
#include "exchanges/bybit/account_inspection.hpp"
#include <qxs/json.hpp>
#include <qxs/secrets.hpp>
#include <qxs/encoding.hpp>
#include <openssl/crypto.h>
#include <thread>
#include <qxs/cli.hpp>
#include <qxs/log.hpp>
#include <qxs/process.hpp>
#include <qxs/version.hpp>
#include <CLI/CLI.hpp>
#include <boost/json.hpp>
#include <array>
#include <algorithm>
#include <vector>
#include <iostream>

namespace
{
    using namespace quaxis::gateway;
    // Только контролируемые поля, без пути config, request body, argv,
    // секретов или содержимого исключений. stdout — локальная диагностика,
    // не входящий /v1/status. Логи идут через QXSLib на stderr.
    std::string phase(qxs::health::Phase p)
    {
        switch (p) {
        case qxs::health::Phase::starting: return "STARTING";
        case qxs::health::Phase::running: return "RUNNING";
        case qxs::health::Phase::stopping: return "STOPPING";
        case qxs::health::Phase::stopped: return "STOPPED";
        case qxs::health::Phase::failed: return "FAILED";
        }
        return "FAILED";
    }
    void print_diagnostics(const Diagnostics& d)
    {
        boost::json::object out;
        out["version"] = QXS_GATEWAY_VERSION;
        out["qxslib_version"] = std::string(qxs::version());
        out["phase"] = phase(d.health.phase);
        out["live"] = d.health.live;
        out["ready"] = d.health.ready;
        out["catalog_revision"] = nullptr;
        out["listener_active"] = false;
        out["uptime_ms"] = d.uptime.count();
        out["worker_queued"] = d.workers.queued;
        out["worker_running"] = d.workers.running;
        out["worker_accepted"] = d.workers.accepted;
        out["worker_rejected"] = d.workers.rejected;
        out["schedules"] = d.scheduler.registered;
        out["budget_open"] = d.resources.accepting;
        out["clients"] = d.resources.used.clients;
        out["pending_requests"] = d.resources.used.pending;
        out["buffer_bytes"] = d.resources.used.bytes;
        out["max_clients"] = d.resources.capacity.clients;
        out["max_pending_requests"] = d.resources.capacity.pending;
        out["max_buffer_bytes"] = d.resources.capacity.bytes;
        boost::json::array blocked;
        for (const auto& dep : d.health.dependencies) {
            if (dep.status != qxs::health::Status::healthy || dep.stale)
                blocked.emplace_back(dep.dependency.name);
        }
        out["unready_dependencies"] = std::move(blocked);
        std::cout << boost::json::serialize(out) << std::endl;
    }
    int fail(const char* message)
    {
        std::cerr << message << '\n'; return 1;
    }
    int reject_catalog(const catalog::LoadError& error)
    {
        // Не печатаем путь, содержимое документа и произвольный what().
        std::cerr << "Catalog rejected: " << catalog::issue_name(error.issue) << '\n';
        return 1;
    }
    boost::json::object inspection(const catalog::Revision& revision)
    {
        boost::json::object result;
        result["catalog_revision"] = revision.id();
        result["documented_operations"] = revision.operation_count();
        result["live_verified_operations"] = revision.coverage_count(catalog::Coverage::live_verified);
        result["ready_operations"] = revision.coverage_count(catalog::Coverage::ready);
        result["access_required_operations"] = revision.coverage_count(catalog::Coverage::access_required);
        result["documented_only_operations"] = revision.coverage_count(catalog::Coverage::documented);
        result["documented_rpc"] = revision.protocols().rpc_count();
        result["documented_streams"] = revision.protocols().stream_count();
        result["protocol_profiles"] = revision.protocols().profile_count();
        result["executable_operations"] = 0;
        result["activated"] = false;
        return result;
    }
    int check_catalog(const std::string& directory,const std::string& exchange)
    {
        auto registry=exchanges::builtin_registry();
        if (!registry) return reject_catalog(registry.error());
        const auto* adapter=registry->find(exchange);
        if (!adapter) return fail("Unknown catalog exchange");
        auto revision=catalog::Revision::load(directory,adapter->trust);
        if (!revision) return reject_catalog(revision.error());
        std::cout << boost::json::serialize(inspection(**revision)) << '\n';
        return std::cout ? 0 : 1;
    }
    int check_catalog_set(const std::string& directory)
    {
        auto registry=exchanges::builtin_registry();
        if (!registry) return reject_catalog(registry.error());
        // Store локален этой диагностике; его snapshot не подключён к Runtime.
        // Даже успешная проверка не активирует внешний transport или ACL.
        catalog::MultiStore store(*registry);
        auto loaded=store.initialize(directory);
        if (!loaded) return reject_catalog(loaded.error());
        boost::json::array details;
        std::size_t live_verified=0,ready=0,access_required=0,documented_only=0;
        for (const auto& [name,adapter] : registry->entries()) {
            (void)adapter;
            const auto revision=(*loaded)->exchange(name);
            if (!revision) return fail("Catalog set invariant failed");
            live_verified+=revision->coverage_count(catalog::Coverage::live_verified);
            ready+=revision->coverage_count(catalog::Coverage::ready);
            access_required+=revision->coverage_count(catalog::Coverage::access_required);
            documented_only+=revision->coverage_count(catalog::Coverage::documented);
            auto detail=inspection(*revision);
            detail["exchange"]=name;
            details.emplace_back(std::move(detail));
        }
        boost::json::object result;
        result["exchange_count"]=(*loaded)->exchange_count();
        result["documented_operations"]=(*loaded)->operation_count();
        result["live_verified_operations"]=live_verified;
        result["ready_operations"]=ready;
        result["access_required_operations"]=access_required;
        result["documented_only_operations"]=documented_only;
        result["documented_rpc"]= (*loaded)->rpc_count();
        result["documented_streams"]=(*loaded)->stream_count();
        result["protocol_profiles"]=(*loaded)->protocol_profile_count();
        result["executable_operations"]=0;
        result["activated"]=false;
        result["exchanges"]=std::move(details);
        std::cout << boost::json::serialize(result) << '\n';
        return std::cout ? 0 : 1;
    }
    int inspect_bybit_key(const std::string& file,const std::string& directory,std::optional<bybit::AccountScope> scope) {
        namespace bj=boost::json;
        auto registry=exchanges::builtin_registry();
        if (!registry) return fail("Catalog registry unavailable");
        catalog::MultiStore store(std::move(*registry));
        auto catalogs=store.initialize(directory);
        if (!catalogs) return reject_catalog(catalogs.error());
        auto raw=qxs::read_secret_file(file,16384);
        if (!raw) return fail("Invalid protected credential file");
        auto credential=qxs::crypto::Secret::copy(qxs::encoding::bytes(*raw));
        OPENSSL_cleanse(raw->data(),raw->size());
        if (!credential) return fail("Credential unavailable");
        auto transport=execution::make_public_transport();
        if (!transport) return fail("Transport unavailable");
        const auto evidence=bybit::inspect_subaccount(**catalogs,**transport,credential->view(),scope);
        if (!evidence) {
            std::cout<<bj::serialize(bj::object{{"status",std::string(wire_name(evidence.error()))}})<<'\n';
            return 1;
        }
        bj::array reads;
        for (const auto& read:evidence->reads) {
            bj::array fields;
            for (const auto& field:read.incompatible_fields) fields.emplace_back(field);
            reads.emplace_back(bj::object{{"operation",read.operation},{"status",std::string(wire_name(read.status))},
                {"http_status",read.http_status},{"exchange_code",read.exchange_code},{"incompatible_fields",std::move(fields)}});
        }
        const bool verified=!evidence->reads.empty()&&std::ranges::all_of(evidence->reads,
            [](const auto& read){return read.status==Status::ok;});
        std::cout<<bj::serialize(bj::object{{"status","OK"},{"uid",evidence->uid},{"parent_uid",evidence->parent_uid},
            {"read_only",evidence->read_only},{"orders",evidence->orders},{"positions",evidence->positions},
            {"submember_transfer",evidence->submember_transfer},{"withdraw",evidence->withdraw},
            {"read_verification",scope?(verified?"VERIFIED":"INCOMPLETE"):"NOT_REQUESTED"},{"reads",std::move(reads)}})<<'\n';
        return std::cout&&(!scope||verified)?0:1;
    }

    int probe_mcp(const std::string& token_file,const std::string& oauth_file){
        namespace ex=execution;namespace bj=boost::json;
        auto transport=ex::make_public_transport();
        if(!transport)return fail("MCP transport initialization failed");
        ex::McpClient client(bitget::agent_hub_profile(),**transport,std::make_shared<ex::RateLimiter>(),"default-egress");
        const auto end=ex::Clock::now()+std::chrono::seconds(60);
        if(!oauth_file.empty()){
            auto raw=qxs::read_secret_file(oauth_file,16384);if(!raw)return fail("Invalid protected MCP OAuth file");
            auto token=access::agent_bearer(qxs::encoding::bytes(*raw),{},{},end);OPENSSL_cleanse(raw->data(),raw->size());
            if(!token||!client.set_bearer(std::move(*token)))return fail("Invalid MCP OAuth bundle");
        }
        if(!token_file.empty()){
            auto raw=qxs::read_secret_file(token_file,8192);if(!raw)return fail("Invalid protected MCP token file");
            auto token=qxs::crypto::Secret::copy(qxs::encoding::bytes(*raw));OPENSSL_cleanse(raw->data(),raw->size());
            if(!token||!client.set_bearer(std::move(*token)))return fail("Invalid MCP bearer");
        }
        auto version=client.initialize(end);
        auto report=[](const ex::McpFailure& e){std::cout<<bj::serialize(bj::object{{"status",std::string(wire_name(e.status))},{"http_status",e.http_status}})<<'\n';return 1;};
        if(!version)return report(version.error());
        auto tools=client.discover(end);auto closed=client.close(end);
        if(!tools)return report(tools.error());
        if(!closed)return report(closed.error());
        bj::array data;for(auto& t:*tools)data.push_back(std::move(t));
        std::cout<<bj::serialize(bj::object{{"status","OK"},{"version",*version},{"tools",std::move(data)}})<<'\n';return 0;
    }
    int probe_http(const std::string& directory)
    {
        namespace ex=execution;
        using namespace std::chrono_literals;
        // Явная локальная диагностика. Не запускает listener, не принимает
        // ключи, не разрешает произвольный URL/метод. Одна engine и один
        // connection cache для всей серии запросов всех пяти бирж.
        struct Probe {const char* id;const char* params;bool variant=false;};
        const std::array probes{
            Probe{"bitget.uta.market.time","{}"},
            Probe{"bitget.uta.market.instruments",R"({"category":"SPOT","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.tickers",R"({"category":"SPOT","symbol":"BTCUSDT"})"},
            Probe{"binance.spot.market.time","{}"},
            Probe{"binance.spot.market.exchange-info",R"({"symbol":"BTCUSDT"})"},
            Probe{"binance.spot.market.price-ticker",R"({"symbol":"BTCUSDT"})"},
            Probe{"bingx.swap.market.time","{}"},
            Probe{"bingx.swap.market.contracts","{}"},
            Probe{"bingx.swap.market.ticker",R"({"symbol":"BTC-USDT"})"},
            Probe{"bybit.v5.market.time","{}"},
            Probe{"bybit.v5.market.instruments",R"({"category":"spot","symbol":"BTCUSDT"})"},
            Probe{"bybit.v5.market.tickers",R"({"category":"spot","symbol":"BTCUSDT"})"},
            Probe{"gate.v4.spot.time","{}"},
            Probe{"gate.v4.spot.currency-pair",R"({"currency_pair":"BTC_USDT"})"},
            Probe{"gate.v4.spot.tickers",R"({"currency_pair":"BTC_USDT"})"},
            Probe{"bybit.v5.market.kline",R"({"category":"spot","symbol":"BTCUSDT","interval":"1","limit":1})"},
            Probe{"bybit.v5.market.orderbook",R"({"category":"spot","symbol":"BTCUSDT","limit":1})"},
            Probe{"bybit.v5.market.recent-trade",R"({"category":"spot","symbol":"BTCUSDT","limit":1})"},
            Probe{"bybit.v5.market.adl-alert",R"({"symbol":"BTCUSDT"})"},
            Probe{"bybit.v5.market.corporate-action",R"({"category":"option","baseCoin":"AAPL"})"},
            Probe{"bybit.v5.market.delivery-price",R"({"category":"option","baseCoin":"BTC","limit":1})"},
            Probe{"bybit.v5.market.fee-group-info",R"({"productType":"contract","groupId":"1"})"},
            Probe{"bybit.v5.market.full-ob",R"({"category":"spot","symbol":"BTCUSDT"})"},
            Probe{"bybit.v5.market.history-fund-rate",R"({"category":"linear","symbol":"BTCUSDT","limit":1})"},
            Probe{"bybit.v5.market.index-components",R"({"indexName":"BTCUSDT"})"},
            Probe{"bybit.v5.market.index-kline",R"({"category":"linear","symbol":"BTCUSDT","interval":"1","limit":1})"},
            Probe{"bybit.v5.market.instrument-summary",R"({"category":"linear","limit":1})"},
            Probe{"bybit.v5.market.insurance",R"({"coin":"USDT"})"},
            Probe{"bybit.v5.market.iv",R"({"category":"option","baseCoin":"ETH","period":30})"},
            Probe{"bybit.v5.market.long-short-ratio",R"({"category":"linear","symbol":"BTCUSDT","period":"1h","limit":1})"},
            Probe{"bybit.v5.market.mark-kline",R"({"category":"linear","symbol":"BTCUSDT","interval":"1","limit":1})"},
            Probe{"bybit.v5.market.new-delivery-price",R"({"category":"option","baseCoin":"BTC"})"},
            Probe{"bybit.v5.market.open-interest",R"({"category":"linear","symbol":"BTCUSDT","intervalTime":"1h","limit":1})"},
            Probe{"bybit.v5.market.option-base-coins",R"({"underlyingType":"0,2"})"},
            Probe{"bybit.v5.market.order-price-limit",R"({"category":"linear","symbol":"BTCUSDT"})"},
            Probe{"bybit.v5.market.premium-index-kline",R"({"category":"linear","symbol":"BTCUSDT","interval":"1","limit":1})"},
            Probe{"bybit.v5.market.risk-limit",R"({"category":"inverse","symbol":"BTCUSD"})"},
            Probe{"bybit.v5.market.rpi-orderbook",R"({"category":"spot","symbol":"BTCUSDT","limit":1})"},
            Probe{"bitget.uta.demo.market.instruments",R"({"category":"SPOT","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.futures-account-long-short",R"({"symbol":"BTCUSDT","period":"5m"})"},
            Probe{"bitget.uta.market.futures-active-buy-sell",R"({"symbol":"BTCUSDT","period":"1d"})"},
            Probe{"bitget.uta.market.futures-long-short",R"({"symbol":"BTCUSDT","period":"1Dutc"})"},
            Probe{"bitget.uta.market.futures-position-long-short",R"({"symbol":"BTCUSDT","period":"5m"})"},
            Probe{"bitget.uta.market.margin-isolated-borrow",R"({"symbol":"BTCUSDT","period":"30d"})"},
            Probe{"bitget.uta.market.margin-loan-growth",R"({"symbol":"BTCUSDT","period":"30d","coin":"BTC"})"},
            Probe{"bitget.uta.market.margin-long-short",R"({"symbol":"BTCUSDT","period":"30d","coin":"BTC"})"},
            Probe{"bitget.uta.market.spot-fund-flow",R"({"symbol":"BTCUSDT","period":"1d"})"},
            Probe{"bitget.uta.market.spot-net-flow",R"({"symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.spot-whale-flow",R"({"symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.current-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.history-fund-rate",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","cursor":"1","limit":"2"})"},
            Probe{"bitget.uta.market.index-components",R"({"symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.liquidations",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT","limit":"2"})"},
            Probe{"bitget.uta.market.open-interest",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.open-interest-history",R"({"symbol":"BTCUSDT","period":"5m"})"},
            Probe{"bitget.uta.market.candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1m","limit":"5"})"},
            Probe{"bitget.uta.market.coins",R"({"coin":"BTC"})"},
            Probe{"bitget.uta.market.fills",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})"},
            Probe{"bitget.uta.market.history-candles",R"({"category":"SPOT","symbol":"BTCUSDT","interval":"1D","startTime":"1687708800000","endTime":"1688313600000","limit":"5"})"},
            Probe{"bitget.uta.market.orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})"},
            Probe{"bitget.uta.market.rpi-orderbook",R"({"category":"SPOT","symbol":"BTCUSDT","limit":"5"})"},
            Probe{"bitget.uta.market.cash-dividend-records",R"({"symbol":"AAPLUSDT","type":"paid","cursor":"1","limit":"2"})"},
            Probe{"bitget.uta.market.fee-group",R"({"category":"SPOT","group":"GROUP_A"})"},
            Probe{"bitget.uta.market.proof-of-reserves",R"({})"},
            Probe{"bitget.uta.market.score-weights",R"({"category":"SPOT"})"},
            Probe{"bitget.uta.market.split-records",R"({})"},
            Probe{"bitget.uta.public.annoucements",R"({"annType":"api_trading","limit":"2","language":"en_US"})"},
            Probe{"bitget.uta.market.discount-rate",R"({})"},
            Probe{"bitget.uta.market.margin-loans",R"({"coin":"BTC","level":"vip0"})"},
            Probe{"bitget.uta.market.margin-loans-all",R"({"coin":"BTC","level":"vip0"})"},
            Probe{"bitget.uta.market.oi-limit",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.position-tier",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.risk-reserve",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.risk-reserve-all",R"({"category":"USDT-FUTURES"})"},
            Probe{"bitget.uta.market.risk-reserve-hour",R"({"category":"USDT-FUTURES","symbol":"BTCUSDT"})"},
            Probe{"bitget.uta.market.rpi-symbols","{}"},
            Probe{"bitget.uta.reality.company-overview",R"({"code":"MU"})"},
            Probe{"bitget.uta.reality.dividends",R"({"code":"MU","limit":"2"})"},
            Probe{"bitget.uta.reality.earnings-forecast",R"({"code":"MU"})"},
            Probe{"bitget.uta.reality.executive-shareholdings",R"({"code":"MU","limit":"2"})"},
            Probe{"bitget.uta.reality.inner-trades",R"({"code":"MU","limit":"2"})"},
            Probe{"bitget.uta.reality.share-capital-change",R"({"code":"MU"})"},
            Probe{"bitget.uta.reality.sharehold-detail",R"({"code":"MU","limit":"2"})"},
            Probe{"bitget.uta.reality.suspension-resumption-info",R"({"code":"MU"})"},
            Probe{"bitget.uta.reality.valuation-indicators",R"({"code":"MU"})"},
            Probe{"bitget.uta.reality.calendar",R"({})"},
            Probe{"bitget.uta.reality.states",R"({})"},
            Probe{"bitget.uta.reality.stock-info",R"({"symbol":"RAAPLUSDT"})"}
        };
        auto registry=exchanges::builtin_registry();
        if(!registry)return reject_catalog(registry.error());
        catalog::MultiStore store(std::move(*registry));auto snapshot=store.initialize(directory);
        if(!snapshot)return reject_catalog(snapshot.error());
        ex::HttpOptions options;
        for(const auto& probe:probes)options.enabled_operations.emplace(probe.id);
        auto transport=ex::make_public_transport();
        if(!transport)return fail("HTTP transport initialization failed");
        auto engine=ex::HttpEngine::create(*snapshot,options,std::make_shared<ex::RateLimiter>(),std::move(*transport));
        if(!engine)return fail("HTTP engine initialization failed");
        // По одному запросу на origin; пять бирж параллельно, не очередь из
        // пятнадцати запросов к одной бирже. Engine решает quota/cancellation.
        std::size_t passed=0,variants_passed=0;
        constexpr std::size_t variant_count=0;
        for(std::size_t phase_index=0;phase_index<3+probes.size()-15;++phase_index){
            const std::size_t width=phase_index<3?5U:1U;
            const auto index=[phase_index](std::size_t e){return phase_index<3?e*3+phase_index:15+phase_index-3;};
            std::array<std::optional<std::future<ex::HttpResult>>,5> futures;
            const auto deadline=ex::Clock::now()+15s;
            for(std::size_t e=0;e<width;++e){
                const auto& probe=probes[index(e)];
                auto submitted=(*engine)->submit(probe.id,probe.params,{"operator-probe",deadline});
                if(submitted)futures[e].emplace(std::move(*submitted));
                else {
                    boost::json::object out;out["operation"]=probe.id;
                    out["status"]=std::string(wire_name(submitted.error()));out["admitted"]=false;
                    out["variant"]=probe.variant;out["public_probe_params"]=probe.params;
                    std::cout<<boost::json::serialize(out)<<std::endl;
                }
            }
            for(std::size_t e=0;e<width;++e){
                if(!futures[e])continue;
                const auto& probe=probes[index(e)];
                auto r=futures[e]->get();boost::json::object out;
                const bool missing_demo_clock=r.status==Status::ok&&std::string_view(probe.id)=="bitget.uta.demo.market.instruments"&&
                    (!r.payload||!r.payload->server_time);
                const auto status=missing_demo_clock?Status::schema_mismatch:r.status;
                out["operation"]=probe.id;out["status"]=std::string(wire_name(status));
                out["variant"]=probe.variant;out["public_probe_params"]=probe.params;
                out["delivery"]=std::string(wire_name(r.delivery));out["attempts"]=r.attempts;
                if(r.payload){
                    out["http_status"]=r.payload->http_status;out["raw_bytes"]=r.payload->raw.size();
                    if(r.payload->exchange_code)out["exchange_code"]=*r.payload->exchange_code;
                    // Только ограниченное поле msg публичного Bitget probe при ошибке; не RAW.
                    if(r.status!=Status::ok && std::string_view(probe.id).starts_with("bitget.") && r.payload->raw.size()<=16384U){
                        qxs::JsonLimits limits;limits.max_bytes=16384U;limits.max_depth=8;
                        const auto decoded=qxs::parse_json(r.payload->raw,limits);
                        if(decoded && decoded->is_object()){
                            const auto* msg=decoded->as_object().if_contains("msg");
                            if(msg && msg->is_string() && msg->as_string().size()<=512U)out["exchange_message"]=*msg;
                        }
                    }
                    if(r.payload->retry_after)out["retry_after_ms"]=r.payload->retry_after->count();
                    if(r.payload->new_connections)out["new_connections"]=*r.payload->new_connections;
                    if(r.payload->server_time){out["server_time_ms"]=r.payload->server_time->server_ms;
                        out["clock_offset_ms"]=r.payload->server_time->offset_ms;
                        out["uncertainty_ms"]=r.payload->server_time->uncertainty.count();}
                }
                if(r.cause){out["error_category"]=r.cause.category().name();out["error_value"]=r.cause.value();}
                if(status==Status::ok){if(probe.variant)++variants_passed;else ++passed;}
                std::cout<<boost::json::serialize(out)<<std::endl;
            }
        }
        (*engine)->shutdown();const auto stats=(*engine)->statistics();
        boost::json::object result;result["probe_passed"]=passed;result["probe_total"]=probes.size()-variant_count;
        result["diagnostic_passed"]=variants_passed;result["diagnostic_total"]=variant_count;
        result["dispatches"]=stats.dispatches;result["retries"]=stats.retries;
        result["pending"]=stats.pending;result["active"]=stats.active;result["listener_active"]=false;
        std::cout<<boost::json::serialize(result)<<std::endl;
        return passed==probes.size()-variant_count&&variants_passed==variant_count&&stats.pending==0&&stats.active==0&&std::cout?0:1;
    }
    std::string_view ws_stage_name(execution::WsTransportStage stage) noexcept
    {
        using S=execution::WsTransportStage;
        switch(stage){
        case S::none:return "none";
        case S::dns:return "dns";
        case S::tcp:return "tcp";
        case S::tls:return "tls";
        case S::upgrade:return "upgrade";
        case S::read:return "read";
        case S::write:return "write";
        case S::close:return "close";
        case S::callback:return "callback";
        }
        return "none";
    }
    // JSON строка сохраняет исходные лексемы; для непарсируемого кадра
    // выдаём точные байты в hex, а не пытаемся исправлять UTF-8/JSON.
    void print_bingx_capture(const execution::BingxProbeLog& capture)
    {
        namespace ex=execution;
        constexpr std::string_view digits="0123456789abcdef";
        for(const auto& frame:capture.frames){
            boost::json::object line;
            line["type"]="bingx_public_frame";
            line["direction"]=frame.received?"rx":"tx_attempt";
            line["session"]=frame.session;
            line[frame.received?"generation":"send_token"]=frame.token;
            line["text"]=frame.text;line["wire_bytes"]=frame.wire_bytes;
            if(!frame.bytes){line["capture_status"]="WIRE_LIMIT";}
            else {
                std::string decoded;
                bool decoded_ok=true;
                if(frame.text)decoded=*frame.bytes;
                else {
                    auto result=ex::gunzip_message(*frame.bytes,ex::BingxProbeLog::max_bytes);
                    if(result)decoded=std::move(*result);
                    else decoded_ok=false;
                }
                const auto& bytes=decoded_ok?decoded:*frame.bytes;
                qxs::JsonLimits limits;limits.max_bytes=ex::BingxProbeLog::max_bytes;
                // Не сериализуем DOM обратно: RAW содержит исходные числа.
                if(decoded_ok&&(bytes=="Ping"||bytes=="Pong"||qxs::parse_json(bytes,limits))){
                    line["capture_status"]="DECODED";line["raw"]=bytes;
                }else {
                    std::string hex;hex.reserve(bytes.size()*2);
                    for(char byte:bytes){const auto b=static_cast<unsigned char>(byte);
                        hex.push_back(digits[b>>4U]);hex.push_back(digits[b&15U]);}
                    line["capture_status"]=decoded_ok?"DECODED_HEX":"WIRE_HEX";
                    line["hex"]=std::move(hex);
                }
            }
            std::cout<<boost::json::serialize(line)<<std::endl;
        }
        boost::json::object summary;summary["type"]="bingx_public_capture_summary";
        summary["frames"]=capture.frames.size();summary["limit"]=ex::BingxProbeLog::max_frames;
        summary["allocation_failed"]=capture.allocation_failed;
        std::cout<<boost::json::serialize(summary)<<std::endl;
    }
    // Dated option symbols expire. Select a quoted instrument from the same
    // reviewed public origin instead of pinning a contract past its expiry.
    std::optional<std::string> option_probe_params(execution::HttpEngine& engine)
    {
        namespace ex=execution;
        using namespace std::chrono_literals;
        constexpr auto operation="bybit.v5.market.tickers";
        auto request=engine.submit(operation,R"({"category":"option","baseCoin":"BTC"})",
                                      {"operator-probe",ex::Clock::now()+15s});
        if(!request)return {};
        const auto result=request->get();
        if(result.status!=Status::ok||!result.payload)return {};
        auto parsed=qxs::parse_json(result.payload->raw);
        if(!parsed||!parsed->is_object())return {};
        const auto* data=parsed->as_object().if_contains("result");
        if(!data||!data->is_object()||data->as_object().if_contains("category")==nullptr||
           data->as_object().at("category")!="option")return {};
        const auto* list=data->as_object().if_contains("list");
        if(!list||!list->is_array())return {};
        for(const auto& item:list->as_array()){
            if(!item.is_object())continue;
            const auto& row=item.as_object();
            const auto* symbol=row.if_contains("symbol");
            if(!symbol||!symbol->is_string()||!std::string_view(symbol->as_string()).starts_with("BTC-"))continue;
            const auto quoted=[&](const char* key){
                const auto* v=row.if_contains(key);
                return v&&v->is_string()&&!v->as_string().empty()&&*v!="0";
            };
            if(quoted("ask1Price")&&quoted("bid1Price")&&quoted("volume24h"))
                return boost::json::serialize(boost::json::object{{"symbol",*symbol}});
        }
        return {};
    }
    int probe_ws(const std::string& directory,bool bingx_only=false,bool capture_frames=false)
    {
        namespace ex=execution;
        using namespace std::chrono_literals;
        auto registry=exchanges::builtin_registry();if(!registry)return reject_catalog(registry.error());
        catalog::MultiStore store(std::move(*registry));auto snapshot=store.initialize(directory);
        if(!snapshot)return reject_catalog(snapshot.error());
        struct Probe {std::string id,params;std::uint64_t a=0,b=0;std::optional<ex::WsPacket> first,second;bool done=false;bool binary=false;};
        std::vector<Probe> probes{
            {"bitget.uta.ws.ticker",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bitget.uta.ws.books",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.books1",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.books5",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.books50",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.public-trade",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.kline",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures","interval":"1m"})",0,0,{},{},false},
            {"bitget.uta.ws.funding-rate",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            // ETHUSDT указан для usdt-futures в публичном GET /api/v3/market/rpi-symbols.
            {"bitget.uta.ws.rpi-books",R"({"symbol":"ETHUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.rpi-books1",R"({"symbol":"ETHUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.rpi-books5",R"({"symbol":"ETHUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.rpi-books50",R"({"symbol":"ETHUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.open-interest-limit",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"bitget.uta.ws.margin-coins",R"({"coin":"BTC"})",0,0,{},{},false},
            {"bitget.uta.ws.margin-loan",R"({"coin":"BTC"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.ticker",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.books",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.books1",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.books5",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.books50",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.kline",R"({"symbol":"BTCUSDT","instrument_type":"spot","interval":"1m"})",0,0,{},{},false},
            {"bitget.uta.demo.ws.funding-rate",R"({"symbol":"BTCUSDT","instrument_type":"usdt-futures"})",0,0,{},{},false},
            {"binance.spot.ws.book-ticker",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bingx.swap.ws.depth5",R"({"symbol":"BTC-USDT"})",0,0,{},{},false},
            {"bingx.swap.ws.book-ticker",R"({"symbol":"BTC-USDT"})",0,0,{},{},false},
            {"bingx.swap.ws.ticker",R"({"symbol":"BTC-USDT"})",0,0,{},{},false},
            {"bingx.swap.ws.trade",R"({"symbol":"BTC-USDT"})",0,0,{},{},false},
            {"bingx.swap.ws.kline",R"({"symbol":"BTC-USDT","interval":"1m"})",0,0,{},{},false},
            {"bingx.swap.ws.mark-price",R"({"symbol":"BTC-USDT"})",0,0,{},{},false},
            {"bingx.swap.ws.last-price",R"({"symbol":"BTC-USDT"})",0,0,{},{},false},
            {"bybit.spot.ws.ticker",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bybit.spot.ws.public-trade",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bybit.spot.ws.orderbook-1",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bybit.spot.ws.kline",R"({"symbol":"BTCUSDT","interval":"1"})",0,0,{},{},false},
            {"bybit.linear.ws.ticker",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bybit.linear.ws.public-trade",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bybit.linear.ws.orderbook-1",R"({"symbol":"BTCUSDT"})",0,0,{},{},false},
            {"bybit.linear.ws.kline",R"({"symbol":"BTCUSDT","interval":"1"})",0,0,{},{},false},
            {"bybit.inverse.ws.ticker",R"({"symbol":"BTCUSD"})",0,0,{},{},false},
            {"bybit.inverse.ws.public-trade",R"({"symbol":"BTCUSD"})",0,0,{},{},false},
            {"bybit.inverse.ws.orderbook-1",R"({"symbol":"BTCUSD"})",0,0,{},{},false},
            {"bybit.inverse.ws.kline",R"({"symbol":"BTCUSD","interval":"1"})",0,0,{},{},false},
            {"gate.spot.ws.ticker",R"({"symbol":"BTC_USDT"})",0,0,{},{},false},
            {"bitget.uta.sbe.books50",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false,true},
            {"bitget.uta.sbe.books1",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false,true},
            {"bitget.uta.sbe.public-trade",R"({"symbol":"BTCUSDT","instrument_type":"spot"})",0,0,{},{},false,true}
        };
        auto limiter=std::make_shared<ex::RateLimiter>();
        ex::WsOptions options;options.unsubscribe_grace=0ms;options.idle_timeout=1s;options.max_queue_messages=128;
        if(!bingx_only){
            ex::HttpOptions rest;
            rest.enabled_operations={"bybit.v5.market.tickers","bybit.v5.market.full-ob"};
            auto http_wire=ex::make_public_transport();if(!http_wire)return fail("HTTP probe transport unavailable");
            auto http=ex::HttpEngine::create(*snapshot,rest,limiter,std::move(*http_wire));
            if(!http)return fail("HTTP probe initialization failed");
            options.snapshot_engine=std::move(*http);
            for(const std::string category:{"spot","linear","inverse"}){
                const auto params=category=="inverse"?R"({"symbol":"BTCUSD"})":R"({"symbol":"BTCUSDT"})";
                for(const auto* op:{"orderbook-50","orderbook-200","orderbook-1000","orderbook-rpi","orderbook-full","price-limit"})
                    probes.push_back({"bybit."+category+".ws."+op,params,0,0,{},{},false});
                if(category!="spot"){
                    for(const auto* op:{"adl-alert","insurance"})
                        probes.push_back({"bybit."+category+".ws."+op,
                            category=="inverse"?R"({"coin":"inverse"})":R"({"coin":"USDT"})",0,0,{},{},false});
                }
            }
            auto option=option_probe_params(*options.snapshot_engine);
            if(!option)return fail("Bybit public option selection failed");
            for(const auto* op:{"ticker","orderbook-25","orderbook-100"})
                probes.push_back({std::string("bybit.option.ws.")+op,*option,0,0,{},{},false});
            probes.push_back({"bybit.option.ws.public-trade",R"({"base_coin":"BTC"})",0,0,{},{},false});
        }
        if(bingx_only)std::erase_if(probes,[capture_frames](const auto& probe){
            const auto id=std::string_view(probe.id);
            return capture_frames?id!="bingx.swap.ws.depth5":!id.starts_with("bingx.swap.ws.");
        });
        for(const auto& probe:probes)options.enabled_operations.emplace(probe.id);
        if(!bingx_only)options.enabled_operations.emplace("binance.spot.ws.time");
        ex::BingxProbeLog capture;
        auto transport=ex::make_ws_transport();if(!transport)return fail("WS transport initialization failed");
        if(capture_frames){
            if(!bingx_only)return fail("Frame capture requires isolated BingX probe");
            *transport=std::make_unique<ex::BingxProbeCapture>(std::move(*transport),capture);
        }
        auto engine=ex::WsEngine::create(*snapshot,options,limiter,std::move(*transport));
        if(!engine)return fail("WS engine initialization failed");
        auto& e=**engine;std::size_t passed=0;
        for(auto& p:probes){auto a=e.subscribe("probe-a",p.id,p.params);auto b=e.subscribe("probe-b",p.id,p.params);
            if(a)p.a=*a;
            if(b)p.b=*b;
            if(!a||!b){if(a)(void)e.unsubscribe("probe-a",*a);if(b)(void)e.unsubscribe("probe-b",*b);p.done=true;
                boost::json::object out;out["operation"]=p.id;out["status"]="ADMISSION_FAILED";std::cout<<boost::json::serialize(out)<<std::endl;}}
        std::expected<std::uint64_t,Status> rpc=std::unexpected(Status::unsupported_operation);
        if(!bingx_only)rpc=e.rpc("probe-a","binance.spot.ws.time","{}",ex::Clock::now()+30s);
        bool rpc_done=bingx_only||!rpc,rpc_ok=false;
        // Observe a full one-minute candle interval even on a quiet Demo market.
        const auto deadline=ex::Clock::now()+65s;
        while(ex::Clock::now()<deadline){
            bool all=true;
            for(auto& p:probes){if(p.done)continue;all=false;
                if(!p.first)p.first=e.next("probe-a",p.a);
                if(!p.second)p.second=e.next("probe-b",p.b);
                const auto sa=e.state("probe-a",p.a),sb=e.state("probe-b",p.b);
                if(p.first&&sa&&p.first->epoch!=sa->epoch)p.first.reset();
                if(p.second&&sb&&p.second->epoch!=sb->epoch)p.second.reset();
                if(p.first&&p.second&&(p.first->epoch!=p.second->epoch||p.first->sequence!=p.second->sequence)){
                    if(std::pair{p.first->epoch,p.first->sequence}<std::pair{p.second->epoch,p.second->sequence})p.first.reset();
                    else p.second.reset();}
                const bool pair=p.first&&p.second&&sa&&sb&&sa->state==StreamState::live&&sb->state==StreamState::live&&
                    p.first->binary==p.binary&&p.second->binary==p.binary&&p.first->raw==p.second->raw&&p.first->epoch==p.second->epoch&&p.first->sequence==p.second->sequence;
                if(pair||(sa&&sa->terminal)||(sb&&sb->terminal)){
                    boost::json::object out;out["operation"]=p.id;out["status"]=pair?"OK":"FAILED";
                    out["shared_payload"]=pair;
                    if(sa)out["state"]=std::string(wire_name(sa->state));
                    if(pair){out["epoch"]=p.first->epoch;out["sequence"]=p.first->sequence;out["raw_bytes"]=p.first->raw->size();out["binary"]=p.first->binary;++passed;}
                    std::cout<<boost::json::serialize(out)<<std::endl;
                    (void)e.unsubscribe("probe-a",p.a);(void)e.unsubscribe("probe-b",p.b);p.done=true;
                }
            }
            if(!rpc_done&&rpc){const auto observed=e.poll_rpc("probe-a",*rpc);if(observed&&observed->packet){
                    rpc_ok=observed->packet->rpc&&observed->packet->status==Status::ok;rpc_done=true;
                }else if(!observed||observed->state.terminal)rpc_done=true;
                if(rpc_done)(void)e.unsubscribe("probe-a",*rpc);}
            if(all&&rpc_done)break;
            std::this_thread::sleep_for(10ms);
        }
        for(auto& p:probes)if(!p.done){boost::json::object out;out["operation"]=p.id;out["status"]="PROBE_TIMEOUT";
            if(auto state=e.state("probe-a",p.a)){out["state"]=std::string(wire_name(state->state));out["last_status"]=std::string(wire_name(state->status));}
            std::cout<<boost::json::serialize(out)<<std::endl;(void)e.unsubscribe("probe-a",p.a);(void)e.unsubscribe("probe-b",p.b);}
        if(rpc&&!rpc_done)(void)e.unsubscribe("probe-a",*rpc);
        if(!bingx_only){boost::json::object rpc_out;rpc_out["operation"]="binance.spot.ws.time";rpc_out["status"]=rpc_ok?"OK":"FAILED";
            std::cout<<boost::json::serialize(rpc_out)<<std::endl;}
        // Не позволяем shutdown() скрыть зависшую подписку или сессию:
        // проверяем естественное завершение unsubscribe/idle close до abort.
        const auto drain_deadline=ex::Clock::now()+12s;
        const auto drained=[](const ex::WsStats& s){return s.sessions==0&&s.channels==0&&s.consumers==0&&s.queued_bytes==0;};
        while(!drained(e.statistics())&&ex::Clock::now()<drain_deadline)std::this_thread::sleep_for(25ms);
        const auto before_shutdown=e.statistics();const bool natural_drain=drained(before_shutdown);
        e.shutdown();const auto stats=e.statistics();
        if(capture_frames)print_bingx_capture(capture);
        for(const auto& d:e.diagnostics()){
            boost::json::object line;line["type"]="ws_diagnostic";line["exchange"]=d.exchange;line["profile"]=d.profile;
            if(!d.operation.empty())line["operation"]=d.operation;
            line["session"]=d.session;line["generation"]=d.generation;line["reason"]=std::string(d.reason);
            line["transport_stage"]=std::string(ws_stage_name(d.stage));
            // category().name() — локальное имя категории std::error_code,
            // не message(), upstream text, URL или содержимое заголовков.
            if(d.error){line["error_category"]=d.error.category().name();line["error_code"]=d.error.value();}
            if(d.http_status)line["http_status"]=d.http_status;
            if(d.peer_close_code)line["peer_close_code"]=d.peer_close_code;
            std::cout<<boost::json::serialize(line)<<std::endl;
        }
        const auto per_operation=e.operation_statistics();bool all_acks=true;
        for(const auto& p:probes){const auto& counts=per_operation.at(p.id);
            const bool ack_ok=counts.subscribe_acks>0&&(counts.snapshots>0||counts.first_events>0)&&counts.unsubscribe_acks>0&&counts.nacks==0;
            all_acks=all_acks&&ack_ok;
            boost::json::object line;line["type"]="ws_operation_statistics";line["operation"]=p.id;
            line["subscribe_acks"]=counts.subscribe_acks;line["unsubscribe_acks"]=counts.unsubscribe_acks;
            line["nacks"]=counts.nacks;line["snapshots"]=counts.snapshots;line["first_events"]=counts.first_events;line["reconnects"]=counts.reconnects;
            line["quota_denials"]=counts.quota_denials;line["capacity_denials"]=counts.capacity_denials;line["acks_ok"]=ack_ok;
            std::cout<<boost::json::serialize(line)<<std::endl;
        }
        boost::json::object out;
        out["streams_passed"]=passed;out["streams_total"]=probes.size();
        out["rpc_required"]=!bingx_only;if(bingx_only)out["rpc_passed"]=nullptr;else out["rpc_passed"]=rpc_ok;
        out["connections"]=stats.connects;out["subscribes"]=stats.subscribes;out["unsubscribes"]=stats.unsubscribes;
        out["unsubscribe_acks"]=stats.unsubscribe_acks;out["reconnects"]=stats.reconnects;out["fanout"]=stats.fanout;
        out["overflow"]=stats.overflow;out["sessions"]=stats.sessions;out["listener_active"]=false;
        out["opened"]=stats.opened;out["connect_rejected"]=stats.connect_rejected;out["disconnected"]=stats.disconnected;
        out["subscribe_acks"]=stats.subscribe_acks;out["nacks"]=stats.nacks;out["heartbeat_received"]=stats.heartbeat_received;
        out["heartbeat_send_admitted"]=stats.heartbeat_sent;out["quota_denials"]=stats.quota_denials;
        out["unmatched_frames"]=stats.unmatched_frames;out["diagnostics_dropped"]=stats.diagnostics_dropped;
        out["natural_drain"]=natural_drain;out["sessions_before_shutdown"]=before_shutdown.sessions;
        out["channels_before_shutdown"]=before_shutdown.channels;out["consumers_before_shutdown"]=before_shutdown.consumers;
        out["queued_bytes_before_shutdown"]=before_shutdown.queued_bytes;out["all_acks"]=all_acks;
        const bool accepted=passed==probes.size()&&(bingx_only||rpc_ok)&&all_acks&&natural_drain&&drained(stats)&&stats.overflow==0;
        out["acceptance_passed"]=accepted;std::cout<<boost::json::serialize(out)<<std::endl;
        return accepted&&std::cout?0:1;
    }

}

int main(int argc, char** argv)
{
    try {
        CLI::App cli{"QXSGateway"};
        qxs::cli::ServiceOptions options;
        auto configured = qxs::cli::configure_service(cli,options,"gatewayd",QXS_GATEWAY_VERSION);
        if (!configured) return fail("CLI configuration failed");
        bool diagnostics = false,capture_bingx_frames=false,mcp_probe=false;
        std::string serve_policy,check_policy,catalog_root,socket_path,mcp_token_file,mcp_oauth_file,bybit_key_file;
        std::string bybit_subaccount,bybit_parent;
        cli.add_option("--serve",serve_policy,"Run secure API with protected access policy");
        cli.add_option("--check-access",check_policy,"Validate protected access policy offline");
        cli.add_option("--catalog-root",catalog_root,"Catalog directory for --serve");
        cli.add_option("--socket",socket_path,"Explicit Unix socket path for --serve");
        cli.add_option("--inspect-bybit-key",bybit_key_file,"Inspect a protected Bybit subaccount key without starting a listener");
        cli.add_option("--bybit-subaccount",bybit_subaccount,"Expected UID for fixed Bybit account read probes");
        cli.add_option("--bybit-parent",bybit_parent,"Expected parent UID for fixed Bybit account read probes");
        std::string catalog_dir, catalog_set_dir, catalog_exchange, http_probe_dir, ws_probe_dir, bingx_probe_dir;
        cli.add_option("--check-catalog",catalog_dir,"Validate one catalog offline; no network or activation");
        cli.add_option("--catalog-exchange",catalog_exchange,"Registered exchange for --check-catalog (default: bitget)");
        cli.add_option("--check-catalog-set",catalog_set_dir,"Validate all registered catalogs under exchanges root offline");
        cli.add_option("--probe-http",http_probe_dir,"Explicit public REST probes of all five exchanges; no keys or listener");
        cli.add_option("--probe-ws",ws_probe_dir,"Explicit public WS streams and RPC probes; no keys or listener");
        cli.add_option("--probe-ws-bingx",bingx_probe_dir,"Isolated public BingX stream probes with stage diagnostics");
        cli.add_flag("--capture-public-frames",capture_bingx_frames,"Capture bounded raw public BingX frames in isolated probe only");
        cli.add_option("--mcp-token-file",mcp_token_file,"Protected externally acquired OAuth bearer file; with --probe-mcp only");
        cli.add_option("--mcp-oauth-file",mcp_oauth_file,"Protected Agent Hub OAuth bundle; with --probe-mcp only");
        cli.add_flag("--probe-mcp",mcp_probe,"Explicit read-only Agent Hub discovery; no tool calls");
        cli.add_flag("--diagnostics",diagnostics,"Start core, print diagnostics, then shut down");
        const auto parsed = qxs::cli::parse(cli,argc,argv,std::cout,std::cerr);
        if (!parsed.run) return parsed.exit_code;
        if (!bybit_key_file.empty()) {
            if (catalog_root.empty()||options.check_config||!options.config.empty()||diagnostics||capture_bingx_frames||
                mcp_probe||!mcp_token_file.empty()||!mcp_oauth_file.empty()||!catalog_dir.empty()||
                !catalog_set_dir.empty()||!catalog_exchange.empty()||!http_probe_dir.empty()||!ws_probe_dir.empty()||
                !bingx_probe_dir.empty()||!serve_policy.empty()||!check_policy.empty()||!socket_path.empty())
                return fail("Choose Bybit key inspection and provide its catalog root");
            if (bybit_subaccount.empty()!=bybit_parent.empty()) return fail("Supply both Bybit scope UIDs");
            std::optional<bybit::AccountScope> scope;
            if (!bybit_subaccount.empty()) scope=bybit::AccountScope{bybit_subaccount,bybit_parent};
            return inspect_bybit_key(bybit_key_file,catalog_root,scope);
        }
        if (!bybit_subaccount.empty()||!bybit_parent.empty()) return fail("Bybit read verification requires key inspection");
        if(!mcp_probe&&(!mcp_token_file.empty()||!mcp_oauth_file.empty()))return fail("MCP credentials require --probe-mcp");
        if(!mcp_token_file.empty()&&!mcp_oauth_file.empty())return fail("Choose one MCP credential file");
        if(mcp_probe){
            if(options.check_config||!options.config.empty()||diagnostics||capture_bingx_frames||!catalog_dir.empty()||!catalog_set_dir.empty()||!catalog_exchange.empty()||!http_probe_dir.empty()||!ws_probe_dir.empty()||!bingx_probe_dir.empty()||!serve_policy.empty()||!check_policy.empty()||!catalog_root.empty()||!socket_path.empty())return fail("Choose MCP probe alone");
            return probe_mcp(mcp_token_file,mcp_oauth_file);
        }
        if(!serve_policy.empty()||!check_policy.empty()){
            if(options.check_config||diagnostics||capture_bingx_frames||!catalog_dir.empty()||!catalog_set_dir.empty()||!catalog_exchange.empty()||!http_probe_dir.empty()||!ws_probe_dir.empty()||!bingx_probe_dir.empty())return fail("Choose secure mode alone");
            if(!check_policy.empty()){
                if(!serve_policy.empty()||!catalog_root.empty()||!socket_path.empty()||!options.config.empty())return fail("Choose access inspection alone");
                return quaxis::gateway::access::validate_policy(check_policy);
            }
            if(catalog_root.empty())return fail("Specify --catalog-root");
            quaxis::gateway::Settings settings;
            if(!options.config.empty()){auto loaded=quaxis::gateway::load_settings(options.config);if(!loaded)return fail("Invalid configuration");settings=std::move(*loaded);}
            return quaxis::gateway::access::serve(catalog_root,serve_policy,socket_path,settings);
        }
        if(!catalog_root.empty()||!socket_path.empty())return fail("--catalog-root/--socket require --serve");
        if(capture_bingx_frames&&bingx_probe_dir.empty())return fail("Frame capture requires --probe-ws-bingx");
        if (!ws_probe_dir.empty()||!bingx_probe_dir.empty()) {
            if ((!ws_probe_dir.empty()&&!bingx_probe_dir.empty())||!http_probe_dir.empty() || !options.config.empty() || options.check_config || diagnostics ||
                !catalog_dir.empty() || !catalog_set_dir.empty() || !catalog_exchange.empty())return fail("Choose WS probe alone");
            return probe_ws(bingx_probe_dir.empty()?ws_probe_dir:bingx_probe_dir,!bingx_probe_dir.empty(),capture_bingx_frames);
        }
        if (!http_probe_dir.empty()) {
            if (!options.config.empty() || options.check_config || diagnostics ||
                !catalog_dir.empty() || !catalog_set_dir.empty() || !catalog_exchange.empty())
                return fail("Choose HTTP probe alone");
            return probe_http(http_probe_dir);
        }
        if (!catalog_dir.empty() || !catalog_set_dir.empty()) {
            if (!options.config.empty() || options.check_config || diagnostics ||
                (!catalog_dir.empty() && !catalog_set_dir.empty()) ||
                (!catalog_set_dir.empty() && !catalog_exchange.empty()))
                return fail("Choose catalog inspection alone");
            if (!catalog_set_dir.empty()) return check_catalog_set(catalog_set_dir);
            return check_catalog(catalog_dir,catalog_exchange.empty()?"bitget":catalog_exchange);
        }
        if (!catalog_exchange.empty()) return fail("--catalog-exchange requires --check-catalog");
        if (options.config.empty() || (options.check_config && diagnostics))
            return fail("Specify --config; choose at most one inspection mode");
        auto settings = quaxis::gateway::load_settings(options.config);
        if (!settings) return fail("Invalid configuration");
        // Проверка конфигурации не создаёт threads, sockets, DB или файлы.
        if (options.check_config) { std::cout << "Configuration OK\n"; return 0; }
        // Сигналы блокируются ДО создания logger/Runtime workers. Signals
        // уничтожается последним: все потоки уже завершены к restore mask.
        const std::array watched{qxs::process::Signal::interrupt,qxs::process::Signal::terminate};
        auto signals = qxs::process::Signals::create(watched);
        if (!signals) return fail("Signal initialization failed");
        qxs::LogOptions log_options;
        log_options.queue_capacity = settings->log_queue;
        auto logs = qxs::LogContext::create(log_options);
        if (!logs) return fail("Log initialization failed");
        qxs::LoggerOptions logger_options;
        logger_options.level = settings->debug_logging ? qxs::LogLevel::debug : qxs::LogLevel::info;
        auto logger = (*logs)->create_logger("gateway.core",logger_options);
        if (!logger) return fail("Logger initialization failed");
        auto app = quaxis::gateway::Application::create(*settings);
        if (!app) return fail("Runtime initialization failed");
        if (auto started = (*app)->start(); !started) return fail("Runtime startup failed");
        (void)logger->log(qxs::LogLevel::info,"foundation_started",
            qxs::PublicText("Core running; catalog and incoming API unavailable"));
        auto snap = (*app)->snapshot();
        if (!snap) return fail("Diagnostics failed");
        print_diagnostics(*snap);
        bool signal_ok = true;
        if (!diagnostics) {
            const auto received = (*signals)->wait();
            signal_ok = received.has_value();
        }
        const auto stopped = (*app)->shutdown();
        const auto final = (*app)->snapshot();
        if (final) print_diagnostics(*final);
        // Уничтожение Runtime до shutdown логгера, чтобы никакие будущие
        // callbacks не могли логировать через закрытый backend.
        app->reset();
        (void)logger->log(stopped ? qxs::LogLevel::info : qxs::LogLevel::error,
            "foundation_stopped",qxs::PublicText("Core lifecycle completed"));
        const auto stats = (*logs)->shutdown();
        if (!signal_ok || !stopped || !final || !std::cout || stats.backend_errors != 0 ||
            stats.final_flush_errors != 0 || stats.dispatch_errors != 0)
            return fail("Core shutdown or diagnostics failed");
        return 0;
    } catch (...) {
        return fail("Gateway failure");
    }
}
