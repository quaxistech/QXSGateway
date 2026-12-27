#include "exchanges/bitget/reviewed_rest.hpp"
#include "access/service.hpp"
#include "access/mcp_access.hpp"
#include "exchanges/bingx/private_rest.hpp"
#include "exchanges/bitget/private_rest.hpp"
#include "exchanges/bitget/private_ws.hpp"
#include "exchanges/bitget/trading_ws.hpp"
#include "exchanges/bybit/private_rest.hpp"
#include "exchanges/bybit/reviewed_rest.hpp"
#include "core/stream_wire.hpp"
#include <qxs/net/unix.hpp>
#include "access/policy.hpp"
#include "core/request.hpp"
#include "core/application.hpp"
#include "core/admission.hpp"
#include "exchanges/http_policy.hpp"
#include "exchanges/registry.hpp"
#include "execution/http_engine.hpp"
#include "execution/qxs_http_transport.hpp"
#include "execution/ws_engine.hpp"
#include <qxs/server/server.hpp>
#include <qxs/concurrency.hpp>
#include <qxs/json.hpp>
#include <qxs/encoding.hpp>
#include <qxs/crypto.hpp>
#include <qxs/secrets.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <algorithm>
#include <deque>
#include <mutex>
#include <array>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <future>
#include <stdexcept>
#include <iostream>
#include <limits>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <openssl/crypto.h>

namespace quaxis::gateway::access {
    namespace {
        namespace bj=boost::json;namespace srv=qxs::server;namespace ex=execution;
        using namespace std::chrono_literals;
        // Явный список рассмотренных public read operations.
        // Для новых Bitget candidates требуется целевая live-приёмка.
        // Каталог или access.json сами не могут расширить этот список.
        const std::set<std::string,std::less<>> rest_ids=[] {
            std::set<std::string,std::less<>> ids{
                "binance.spot.market.time",
                "binance.spot.market.exchange-info",
                "binance.spot.market.price-ticker",
                "bingx.swap.market.time",
                "bingx.swap.market.contracts",
                "bingx.swap.market.ticker",
                "bingx.swap.market.book-ticker",
                "bingx.swap.market.klines",
                "bingx.swap.market.depth",
                "bingx.swap.market.trades",
                "bingx.swap.market.funding-rate",
                "bingx.swap.market.premium-index",
                "bingx.swap.market.open-interest",
                "bingx.swap.market.mark-price-klines",
                "bingx.swap.market.trading-rules",
                "bingx.swap.market.trading-schedule",
                "bingx.vst.market.time",
                "bingx.vst.market.book-ticker",
                "bingx.vst.market.klines",
                "bybit.v5.market.time",
                "bybit.v5.market.instruments",
                "bybit.v5.market.tickers",
                "gate.v4.spot.time",
                "gate.v4.spot.currency-pair",
                "gate.v4.spot.tickers"};
            for (const auto& entry:bitget::reviewed::public_reads) ids.emplace(entry.id);
            for (const auto id:bybit::public_reads) ids.emplace(id);
            return ids;
        }();
        const std::set<std::string,std::less<>> stream_ids{"bitget.uta.ws.ticker","bitget.uta.ws.books","bitget.uta.ws.books1","bitget.uta.ws.books5","bitget.uta.ws.books50","bitget.uta.ws.rpi-books","bitget.uta.ws.rpi-books1","bitget.uta.ws.rpi-books5","bitget.uta.ws.rpi-books50","bitget.uta.ws.kline","bitget.uta.ws.public-trade","bitget.uta.ws.funding-rate","bitget.uta.ws.instruments","bitget.uta.ws.liquidation","bitget.uta.ws.margin-coins","bitget.uta.ws.margin-loan","bitget.uta.ws.open-interest-limit","bitget.uta.ws.position-tier","bitget.uta.ws.reality-fills","bitget.uta.ws.reality-orderbook","bitget.uta.ws.reality-orderbook-segmented","bitget.uta.demo.ws.ticker","bitget.uta.demo.ws.books","bitget.uta.demo.ws.books1","bitget.uta.demo.ws.books5","bitget.uta.demo.ws.books50","bitget.uta.demo.ws.kline","bitget.uta.demo.ws.public-trade","bitget.uta.demo.ws.funding-rate","bitget.uta.sbe.books50","bitget.uta.sbe.books1","bitget.uta.sbe.public-trade",
            "bingx.swap.ws.depth5","bingx.swap.ws.book-ticker","bingx.swap.ws.ticker","bingx.swap.ws.trade",
            "bingx.swap.ws.kline","bingx.swap.ws.mark-price","bingx.swap.ws.last-price",
            "binance.spot.ws.book-ticker","bybit.spot.ws.ticker","bybit.spot.ws.public-trade","bybit.spot.ws.orderbook-1","bybit.spot.ws.kline",
            "bybit.linear.ws.ticker","bybit.linear.ws.public-trade","bybit.linear.ws.orderbook-1","bybit.linear.ws.kline","bybit.linear.ws.all-liquidation",
            "bybit.inverse.ws.ticker","bybit.inverse.ws.public-trade","bybit.inverse.ws.orderbook-1","bybit.inverse.ws.kline","bybit.inverse.ws.all-liquidation",
            "bybit.spot.ws.orderbook-50","bybit.spot.ws.orderbook-200","bybit.spot.ws.orderbook-1000",
            "bybit.linear.ws.orderbook-50","bybit.linear.ws.orderbook-200","bybit.linear.ws.orderbook-1000",
            "bybit.inverse.ws.orderbook-50","bybit.inverse.ws.orderbook-200","bybit.inverse.ws.orderbook-1000",
            "bybit.option.ws.ticker","bybit.option.ws.orderbook-25","bybit.option.ws.orderbook-100",
            "bybit.spot.ws.orderbook-full","bybit.linear.ws.orderbook-full","bybit.inverse.ws.orderbook-full",
            "bybit.spot.ws.orderbook-rpi","bybit.linear.ws.orderbook-rpi","bybit.inverse.ws.orderbook-rpi",
            "bybit.spot.ws.price-limit","bybit.linear.ws.price-limit","bybit.inverse.ws.price-limit",
            "bybit.linear.ws.adl-alert","bybit.inverse.ws.adl-alert","bybit.linear.ws.insurance","bybit.inverse.ws.insurance",
            "bybit.option.ws.public-trade","gate.spot.ws.ticker","binance.spot.ws.time"};
        constexpr std::size_t max_pending=64,max_subscriptions=256,max_per_client=32,max_http_body=2U*1024U*1024U;
        constexpr std::size_t max_response=32U*1024U*1024U,max_stream_frame=8U*1024U*1024U;
        std::size_t response_limit(const Limits& l){return std::min(l.response_bytes,std::size_t{16U*1024U*1024U});}
        // Не создаём собственный lock и не удаляем stale socket. Это
        // атомарный контракт QXS::server::listen. Group mode требует заранее
        // подготовленного каталога; private mode может создать 0700 parent.
        bool prepare_socket_directory(const std::filesystem::path& path,bool group){
            if(!qxs::net::valid_unix_path(path.string()))return false;
            if(group)return true;
            return ::mkdir(path.parent_path().c_str(),0700)==0||errno==EEXIST;
        }
        std::string_view text(const bj::value* v){return v&&v->is_string()?std::string_view(v->as_string()):std::string_view{};}
        std::int64_t now_ms(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();}
        unsigned http_status(Status s){switch(s){case Status::ok:return 200;case Status::access_denied:return 403;case Status::auth_required:return 401;case Status::invalid_request:return 400;case Status::unsupported_operation:return 404;case Status::overloaded:case Status::unavailable:return 503;case Status::rate_limited:return 429;case Status::timeout:return 504;case Status::command_conflict:return 409;default:return 502;}}
        bj::object error(Status s){return {{"status",std::string(wire_name(s))},{"delivery","NOT_SENT"}};}
        void reply(const srv::Reply& r,unsigned status,bj::object obj){
            auto payload=bj::serialize(obj);if(payload.size()>max_response){status=503;auto limited=error(Status::overloaded);if(const auto* d=obj.if_contains("delivery"))limited["delivery"]=*d;if(const auto* id=obj.if_contains("request_id"))limited["request_id"]=*id;payload=bj::serialize(limited);}
            srv::Response response;response.status=status;response.headers.push_back({"Content-Type","application/json"});response.body=std::move(payload);(void)r.respond(std::move(response));
        }
        void reply_error(const srv::Reply& r,Status s){reply(r,http_status(s),error(s));}
        // Один physical transport, HTTP engine owns a forwarding handle;
        // private workers retain the same owner, not a second connection pool.
        class SharedTransport final:public ex::Transport {
        public:
            explicit SharedTransport(std::shared_ptr<ex::Transport> owner):owner_(std::move(owner)){}
            std::expected<void,ex::WireFailure> send(const catalog::PreparedHttp& p,ex::Clock::time_point deadline,std::stop_token stop,Completion done)override{
                return owner_->send(p,deadline,stop,std::move(done));
            }
            std::expected<void,ex::WireFailure> send_control(const catalog::PreparedHttp& p,ex::Clock::time_point end,std::stop_token stop,Completion done)override{
                return owner_->send_control(p,end,stop,std::move(done));}
            void quarantine_exchange(std::string_view ex,ex::Clock::time_point until)noexcept override{
                owner_->quarantine_exchange(ex,until);}
            void request_stop()noexcept override{owner_->request_stop();}
        private:std::shared_ptr<ex::Transport> owner_;
        };
        // Один physical client и общий admission для public/private/control.
        // Три обычных и один служебный slot. Даже все private workers
        // вместе не могут занять слот signing clock/token lifecycle.
        class ReservedTransport final:public ex::Transport {
            struct State {std::mutex mutex;std::size_t normal=0,control=0;};
            struct Slot {
                std::shared_ptr<State> state;bool control;
                Slot(std::shared_ptr<State> s,bool c):state(std::move(s)),control(c){}
                ~Slot(){release();}
                void release()noexcept{if(!state)return;auto s=std::move(state);std::lock_guard lock(s->mutex);--(control?s->control:s->normal);}
            };
            std::shared_ptr<ex::Transport> owner_;std::shared_ptr<State> state_=std::make_shared<State>();
            std::expected<void,ex::WireFailure> dispatch(const catalog::PreparedHttp& p,ex::Clock::time_point end,
                std::stop_token stop,Completion done,bool control){
                std::shared_ptr<Slot> slot;
                try{
                    std::lock_guard lock(state_->mutex);auto& used=control?state_->control:state_->normal;
                    if(used>=(control?1U:3U))return std::unexpected(ex::WireFailure{Status::overloaded});
                    slot=std::make_shared<Slot>(state_,control);++used;
                }catch(...){return std::unexpected(ex::WireFailure{Status::overloaded});}
                return owner_->send(p,end,stop,[slot=std::move(slot),done=std::move(done)](ex::WireOutcome result)mutable{
                    slot->release();done(std::move(result));
                });
            }
        public:
            explicit ReservedTransport(std::shared_ptr<ex::Transport> owner):owner_(std::move(owner)){}
            std::expected<void,ex::WireFailure> send(const catalog::PreparedHttp& p,ex::Clock::time_point end,std::stop_token stop,Completion done)override{
                return dispatch(p,end,stop,std::move(done),false);}
            std::expected<void,ex::WireFailure> send_control(const catalog::PreparedHttp& p,ex::Clock::time_point end,std::stop_token stop,Completion done)override{
                return dispatch(p,end,stop,std::move(done),true);}
            void quarantine_exchange(std::string_view ex,ex::Clock::time_point until)noexcept override{
                owner_->quarantine_exchange(ex,until);}
            void request_stop()noexcept override{owner_->request_stop();}
        };
        struct Bundle {
            catalog::MultiRevision::Ptr snapshot;
            std::shared_ptr<ex::Transport> transport;
            std::shared_ptr<ex::HttpEngine> http;
            std::unique_ptr<ex::WsEngine> ws;
        };
        std::expected<catalog::MultiRevision::Ptr,Status> load_snapshot(const std::filesystem::path& root,
            const catalog::MultiRevision::Ptr& previous={},const ServiceTransports* factories=nullptr){
            auto registry=factories&&factories->registry?factories->registry():exchanges::builtin_registry();if(!registry)return std::unexpected(Status::config_error);
            catalog::MultiStore store(std::move(*registry));
            auto snapshot=previous?store.prepare_replacement(root,previous):store.initialize(root);
            if(!snapshot)return std::unexpected(Status::config_error);
            return std::move(*snapshot);
        }
        std::expected<Bundle,Status> build(catalog::MultiRevision::Ptr snapshot,const std::shared_ptr<ex::RateLimiter>& limiter,const ServiceTransports& factories){
            const auto& limits=factories.settings.limits;
            ex::HttpOptions ho;ho.control_reserve=true;ho.enabled_operations=rest_ids;ho.max_response_bytes=response_limit(limits);
            ho.max_pending=std::min(ho.max_pending,limits.pending_requests);ho.max_per_principal=std::min(ho.max_per_principal,ho.max_pending);
            ho.max_request_bytes=std::min(ho.max_request_bytes,limits.request_bytes);
            ho.max_per_origin=std::min(ho.max_per_origin,limits.http_per_origin);
            ho.max_timeout=std::min(ho.max_timeout,limits.max_timeout);ho.retries=std::min(ho.retries,limits.safe_read_retries);
            ex::WsOptions wo;wo.enabled_operations=stream_ids;wo.trusted_operations=factories.ws_contracts;
            // A transport drain can enqueue a burst before the service tick can dispatch it.
            constexpr std::size_t max_service_ws_consumer_queue_messages = 128;
            wo.max_queue_messages=std::min(max_service_ws_consumer_queue_messages,limits.client_queue_messages);
            wo.max_queue_bytes=std::min(wo.max_queue_bytes,limits.client_queue_bytes);
            wo.max_total_queue_bytes=std::min(wo.max_total_queue_bytes,limits.buffer_bytes);
            wo.max_queue_bytes=std::min(wo.max_queue_bytes,wo.max_total_queue_bytes);wo.max_message_bytes=std::min(wo.max_message_bytes,wo.max_queue_bytes);
            wo.idle_timeout=std::min(limits.idle_timeout,std::chrono::milliseconds(5min));
            wo.unsubscribe_grace=std::min({limits.unsubscribe_grace,wo.idle_timeout,std::chrono::milliseconds(1min)});
            wo.reconnect_max=std::min(limits.reconnect_max,std::chrono::milliseconds(5min));wo.reconnect_min=std::min(limits.reconnect_min,wo.reconnect_max);
            auto ht=factories.http();auto wt=factories.websocket();
            if(!ht||!wt)return std::unexpected(Status::unavailable);
            auto transport=std::make_shared<ReservedTransport>(std::shared_ptr<ex::Transport>(std::move(*ht)));
            auto h=ex::HttpEngine::create(snapshot,ho,limiter,std::make_unique<SharedTransport>(transport));
            if(!h)return std::unexpected(Status::config_error);
            wo.snapshot_engine=std::move(*h);
            auto w=ex::WsEngine::create(snapshot,wo,limiter,std::move(*wt));
            if(!w)return std::unexpected(Status::config_error);
            return Bundle{std::move(snapshot),std::move(transport),std::move(wo.snapshot_engine),std::move(*w)};
        }
        struct Resolved {OperationIdentity identity;bool enabled=false;};
        std::optional<Resolved> resolve_catalog(const catalog::MultiRevision& s,std::string_view id){
            if(auto r=s.resolve(id))return Resolved{r->operation->identity,rest_ids.contains(id)&&r->operation->auth=="none"&&r->operation->identity.effect==Effect::read&&r->operation->identity.access==Access::public_data};
            if(auto r=s.resolve_stream(id))return Resolved{r->descriptor->identity,stream_ids.contains(id)&&r->descriptor->identity.effect==Effect::read};
            if(auto r=s.resolve_rpc(id))return Resolved{r->descriptor->identity,stream_ids.contains(id)&&r->descriptor->identity.access==Access::public_data&&r->descriptor->identity.effect==Effect::read};
            return {};
        }
        TimeRefresh clock_refresh(ex::HttpEngine* http,catalog::MultiRevision::Ptr snapshot,std::shared_ptr<SigningClock> clock,std::chrono::milliseconds max_timeout){
            return [http,snapshot=std::move(snapshot),clock=std::move(clock),max_timeout](const PrivateContract& c,qxs::ops::Control ctl)->std::expected<void,Status>{
                auto op_time=snapshot->resolve(c.time_operation);if(!op_time||!rest_ids.contains(c.time_operation)||op_time->operation->auth!="none")return std::unexpected(Status::config_error);
                const auto& id=op_time->operation->identity;
                if(id.kind!=OperationKind::rest||id.access!=Access::public_data||id.effect!=Effect::read||id.exchange!=c.exchange||id.environment!=c.environment||id.profile!=c.time_profile)return std::unexpected(Status::config_error);
                auto future=http->submit(c.time_operation,exchanges::server_time_parameters(c.time_operation),
                    {"qxg.internal.clock",std::min(ctl.deadline,ex::Clock::now()+std::min(max_timeout,60000ms)),ctl.stop,{},true});
                if(!future)return std::unexpected(future.error());
                const auto result=future->get();
                if(result.status!=Status::ok)return std::unexpected(result.status);
                if(!result.payload||!result.payload->server_time)return std::unexpected(Status::unavailable);
                (void)clock->publish(id,*result.payload->server_time);return {};
            };
        }
        struct MaintenanceResult {Status status=Status::ok;bj::object body;std::string cursor;};
        struct Maintenance {
            std::future<MaintenanceResult> future;std::stop_source stop;
            std::optional<srv::Reply> response;std::string principal;
            std::shared_ptr<const Policy> admitted;
            ex::Clock::time_point deadline;
            std::optional<ResourceBudget::Lease> budget{};
        };
        struct Pending {
            srv::Reply reply;std::string principal,request_id;OperationIdentity identity;
            ex::Clock::time_point deadline;std::stop_source stop;
            std::optional<std::future<ex::HttpResult>> http;std::optional<std::uint64_t> rpc;
            std::optional<std::future<PrivateResult>> private_call{};
            std::shared_ptr<const Policy> admitted{};std::string account_ref{};bool write=false;
            std::optional<ResourceBudget::Lease> budget{};bool abandoned=false;
            qxs::concurrency::Task private_task{};
            std::optional<qxs::concurrency::Ticket> private_ticket{};
            ex::Clock::time_point started=ex::Clock::now();
        };
        struct Subscription {std::uint64_t upstream;std::string request_id,operation,revision;bool confirmed=false;std::optional<StreamState> last;std::uint64_t epoch=0;std::optional<ResourceBudget::Lease> budget{};std::string account_ref{};std::shared_ptr<const Policy> admitted{};};
        struct Client {srv::WebSocket ws;std::string principal;std::map<std::uint64_t,Subscription> subscriptions;ResourceBudget::Lease budget;};
        using ClientKey=std::pair<bool,std::uint64_t>; // id QXS уникален только внутри listener.
        std::string new_boot_id(){
            auto bytes=qxs::crypto::random_bytes(16);
            if(!bytes)throw std::runtime_error("boot entropy");
            return qxs::encoding::hex_encode(*bytes).value();
        }
        class Service {
        public:
            Service(Policy p,Bundle b,std::shared_ptr<ex::RateLimiter> l,std::filesystem::path root,std::filesystem::path policy,ServiceTransports factories)
                :policy_(std::make_shared<const Policy>(std::move(p))),bundle_(std::move(b)),limiter_(std::move(l)),root_(std::move(root)),policy_path_(std::move(policy)),factories_(std::move(factories)),policies_(std::make_shared<PolicySlot>(policy_)),clock_(std::make_shared<SigningClock>()){
                auto app=Application::create(factories_.settings);if(!app)throw std::runtime_error("foundation runtime create");
                application_=std::move(*app);if(!application_->start())throw std::runtime_error("foundation runtime start");
                pending_.reserve(std::min(max_pending,factories_.settings.limits.pending_requests));
                if(!factories_.private_contracts)factories_.private_contracts=std::make_shared<const PrivateContracts>();
                // Reviewed MCP registry is owner-controlled, immutable until
                // restart. A missing file grants nothing; invalid file fails startup.
                const auto mcp_path=policy_path_.parent_path()/"mcp-tools.json";
                const auto mcp_status=std::filesystem::symlink_status(mcp_path);
                if(mcp_status.type()!=std::filesystem::file_type::not_found){
                    const auto revision=bundle_.snapshot->exchange("bitget");
                    if(!revision)throw std::runtime_error("MCP revision unavailable");
                    auto reviewed=McpContracts::load(mcp_path,revision->id());
                    if(!reviewed)throw std::runtime_error("MCP review registry rejected");
                    mcp_=std::make_shared<const McpContracts>(std::move(*reviewed));
                }
                const bool needs_private_runtime=
                    (policy_->uses_private_or_write()&&
                     (!factories_.private_contracts->empty()||(factories_.ws_contracts&&!factories_.ws_contracts->empty())))||
                    (mcp_&&!mcp_->operations.empty());
                if(needs_private_runtime){
                    private_pool_=&application_->workers();
                    // Durable state never lives in XDG_RUNTIME_DIR. A failed
                    // journal blocks writes; public/authorized reads survive.
                    auto journal=CommandJournal::open(policy_path_.parent_path()/"commands.sqlite");
                    if(journal)journal_=std::shared_ptr<CommandJournal>(std::move(*journal));
                    else std::cerr<<"Command journal unavailable; writes disabled\n";
                }
            }
            ~Service(){stop();try{drain();}catch(...){}}
            bool ready(){return application_->report_dependencies(true,true).has_value();}
            srv::Handlers handlers(bool remote){
                srv::Handlers h;
                h.http=[this](srv::Request request,srv::Reply r){on_http(std::move(request),r);};
                h.upgrade=[this](const srv::Request& r){const auto* p=authenticate(r);return srv::UpgradeDecision{!stopping_&&!reloading_&&p&&r.method=="GET"&&r.target=="/v1/stream"&&!r.find_header("Origin"),{},403};};
                h.opened=[this,remote](srv::WebSocket ws,const srv::Request& r){const auto* p=authenticate(r);if(!p||stopping_||reloading_){(void)ws.close();return;}
                    auto lease=application_->resources().acquire({1,0,0});if(!lease){(void)ws.close();return;}
                    clients_.emplace(ClientKey{remote,ws.id()},Client{ws,p->id,{},std::move(*lease)});};
                h.message=[this,remote](srv::WebSocket ws,srv::Message msg){on_message({remote,ws.id()},std::move(msg));};
                h.closed=[this,remote](std::uint64_t id,srv::Failure){remove_client({remote,id});};
                return h;
            }
            void tick(){
                poll_maintenance();
                if(reload_&&reload_->wait_for(0ms)==std::future_status::ready){
                    ReloadResult candidate=std::unexpected(Status::config_error);
                    try{candidate=reload_->get();}catch(...){}
                    reload_.reset();reloading_=false;
                    if(!candidate){finish_reload(candidate.error());}
                    else if(stopping_){finish_reload(Status::unavailable);}
                    else{
                        auto& next=candidate->first;auto& replacement=candidate->second;
                        // Смена revision разрешена только после quiesce.
                        // ACL-only reload сохраняет живые engines/pools и
                        // немедленно отзывает права на существующие consumer.
                        const auto h=bundle_.http->statistics();const auto w=bundle_.ws->statistics();
                        const auto private_stats=private_pool_?private_pool_->statistics():qxs::concurrency::PoolStatistics{};
                        if(replacement&&(!pending_.empty()||h.pending||h.active||w.consumers||w.sessions||private_stats.running||private_stats.queued)){
                            finish_reload(Status::overloaded);
                        }else{
                            auto next_policy=std::make_shared<const Policy>(std::move(next));
                            auto next_clock=replacement?std::make_shared<SigningClock>():clock_;
                            if(!policies_->publish(policy_,next_policy)){finish_reload(Status::config_error);return;}
                            for(auto it=pending_.begin();it!=pending_.end();){auto& p=*it;
                                if(p.private_call?!policies_->still_authorized(*p.admitted,p.principal,p.identity,p.account_ref):
                                    (!policy_->same_authentication(p.principal,*next_policy)||!next_policy->authorize(p.principal,p.identity,{}))){
                                    p.stop.request_stop();if(p.rpc)(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);
                                    if(!p.abandoned)reply(p.reply,403,base(p,Status::access_denied,p.private_task?DeliveryState::not_sent:DeliveryState::possibly_sent));
                                    if(p.rpc||p.private_task){it=pending_.erase(it);}else{p.abandoned=true;++it;}
                                }else ++it;
                            }
                            for(auto it=clients_.begin();it!=clients_.end();){auto& c=it->second;bool revoke=bool(replacement)||!policy_->same_authentication(c.principal,*next_policy);
                                for(const auto& [id,sub]:c.subscriptions){(void)id;auto op=resolve(*bundle_.snapshot,sub.operation);
                                    if(!op||!next_policy->authorize(c.principal,op->identity,sub.account_ref)||
                                        (sub.admitted&&!policies_->still_authorized(*sub.admitted,c.principal,op->identity,sub.account_ref)))revoke=true;
                                }
                                if(revoke){for(const auto& [id,sub]:c.subscriptions){(void)id;(void)bundle_.ws->unsubscribe(c.principal,sub.upstream);}(void)c.ws.close();it=clients_.erase(it);}else ++it;
                            }
                            policy_=std::move(next_policy);if(replacement){bundle_=std::move(*replacement);clock_=std::move(next_clock);}
                            ++config_revision_;
                            finish_reload(Status::ok);
                        }
                    }
                }
                for(auto it=pending_.begin();it!=pending_.end();){auto& p=*it;
                    if(p.abandoned){
                        // Lease remains charged until the admitted async work
                        // has actually completed, even after client timeout/revoke.
                        if((p.http&&p.http->wait_for(0ms)==std::future_status::ready)||
                           (p.private_call&&p.private_call->wait_for(0ms)==std::future_status::ready))it=pending_.erase(it);else ++it;
                        continue;
                    }
                    // Pool completion proves whether its callable ever ran.
                    // A broken private promise is not evidence of wire send.
                    if(p.private_ticket&&p.private_ticket->future().wait_for(0ms)==std::future_status::ready){
                        const auto completed=p.private_ticket->future().get();
                        if(!completed.started){
                            const auto status=completed.error==std::errc::timed_out?Status::timeout:Status::unavailable;
                            reply(p.reply,http_status(status),base(p,status,DeliveryState::not_sent));
                            it=pending_.erase(it);
                            continue;
                        }
                    }
                    if (stopping_ || ex::Clock::now() >= p.deadline) {
                        p.stop.request_stop();
                        if (p.rpc) {
                            (void)bundle_.ws->unsubscribe(p.principal, *p.rpc);
                        }
                        // Задача ещё в локальной очереди: transport admission
                        // не было. Только уже допущенная write может иметь
                        // неопределённый исход; HTTP reply нужен в обоих случаях.
                        const bool not_dispatched = bool(p.private_task);
                        auto o = base(p, stopping_ ? Status::unavailable : Status::timeout,
                            not_dispatched ? DeliveryState::not_sent : DeliveryState::possibly_sent);
                        if (p.write && !not_dispatched) {
                            o["command_state"] = "UNKNOWN_OUTCOME";
                            ++unknown_replies_;
                        }
                        reply(p.reply, stopping_ ? 503U : 504U, std::move(o));
                        if (p.rpc || not_dispatched) {
                            it = pending_.erase(it);
                        } else {
                            // Допущенная работа удерживает lease до completion.
                            p.abandoned = true;
                            ++it;
                        }
                        continue;
                    }
                    if(p.private_call&&p.private_call->wait_for(0ms)==std::future_status::ready){
                        try{auto result=p.private_call->get();deliver_private(p,result);}catch(...){
                            auto o=base(p,p.write?Status::unknown_outcome:Status::unavailable,DeliveryState::possibly_sent);
                            if(p.write){o["command_state"]="UNKNOWN_OUTCOME";++unknown_replies_;}
                            reply(p.reply,503,std::move(o));
                        }
                        it=pending_.erase(it);continue;
                    }
                    if(p.http&&p.http->wait_for(0ms)==std::future_status::ready){auto result=p.http->get();deliver_http(p,result);it=pending_.erase(it);continue;}
                    if(p.rpc){auto observed=bundle_.ws->poll_rpc(p.principal,*p.rpc);
                        if(observed&&observed->packet){const auto& packet=observed->packet;auto o=base(p,packet->status,DeliveryState::response_received);if(packet->raw){if(!packet->binary)o["raw_json"]=*packet->raw;
                            else if(auto encoded=qxs::encoding::base64_encode(qxs::encoding::bytes(*packet->raw));encoded){o["raw_base64"]=std::move(*encoded);o["content_type"]="application/octet-stream";}}reply(p.reply,200,std::move(o));(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);it=pending_.erase(it);continue;}
                        if(!observed||observed->state.terminal){const auto status=observed?observed->state.status:Status::unavailable;reply(p.reply,http_status(status),base(p,status,DeliveryState::possibly_sent));(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);it=pending_.erase(it);continue;}}
                    ++it;
                }
                dispatch_private();
                for(auto& [key,c]:clients_){(void)key;for(auto it=c.subscriptions.begin();it!=c.subscriptions.end();){auto& sub=it->second;const auto id=std::to_string(it->first);
                    auto resolved=resolve(*bundle_.snapshot,sub.operation);auto state=bundle_.ws->state(c.principal,sub.upstream);
                    if(!resolved||!resolved->enabled||!policy_->authorize(c.principal,resolved->identity,sub.account_ref)||!state||
                        (sub.admitted&&!policies_->still_authorized(*sub.admitted,c.principal,resolved->identity,sub.account_ref))){(void)bundle_.ws->unsubscribe(c.principal,sub.upstream);(void)c.ws.close();it=c.subscriptions.erase(it);continue;}
                    if(state->terminal){bj::object terminal{{"type","error"},{"subscription_id",id},{"status",std::string(wire_name(state->status))},{"state",std::string(wire_name(state->state))}};if(!sub.confirmed)terminal["request_id"]=sub.request_id;(void)send(c,std::move(terminal));(void)bundle_.ws->unsubscribe(c.principal,sub.upstream);it=c.subscriptions.erase(it);continue;}
                    // STALE is also post-ACK: freshness is independent of admission.
                    if(!sub.confirmed&&(state->state==StreamState::syncing||state->state==StreamState::live||
                                        state->state==StreamState::stale)){
                        sub.confirmed=true;if(!send(c,{{"type","subscribed"},{"request_id",sub.request_id},{"subscription_id",id},{"state",std::string(wire_name(state->state))}}))break;}
                    if(!sub.confirmed){++it;continue;}
                    if(!sub.last||*sub.last!=state->state||sub.epoch!=state->epoch){sub.last=state->state;sub.epoch=state->epoch;if(!send(c,{{"type","status"},{"subscription_id",id},{"epoch",state->epoch},{"state",std::string(wire_name(state->state))},{"status",std::string(wire_name(state->status))}}))break;}
                    // Ограничиваем число packets за tick. Backpressure QXS
                    // server закрывает медленного клиента, не общий upstream.
                    for(int count=0;count<4;++count){auto packet=bundle_.ws->next_in_epoch(c.principal,sub.upstream,state->epoch);if(!packet)break;if(packet->raw){
                        bj::object metadata{{"type","data"},{"subscription_id",id},{"epoch",packet->epoch},{"sequence",packet->sequence},
                            {"received_at_ms",packet->received_at_ms},{"catalog_revision",sub.revision},{"format",packet->binary?"binary":"json"}};
                        if(packet->rest_snapshot)metadata["source"]="rest_snapshot";
                        if(packet->binary){if(!send_binary(c,std::move(metadata),*packet->raw))break;}
                        else{metadata["payload"]=*packet->raw;if(!send(c,std::move(metadata)))break;}
                    }}
                    ++it;
                }}
            }
            void stop()noexcept{if(stopping_)return;stopping_=true;application_->resources().close();if(maintenance_)maintenance_->stop.request_stop();for(auto& p:pending_){p.stop.request_stop();if(p.rpc)(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);}for(auto& [key,c]:clients_){(void)key;for(auto& [id,s]:c.subscriptions){(void)id;(void)bundle_.ws->unsubscribe(c.principal,s.upstream);}(void)c.ws.close();}clients_.clear();application_->workers().shutdown(qxs::concurrency::StopMode::cancel);bundle_.http->request_stop();}
            void drain(){if(drained_)return;
                if(reload_){try{(void)reload_->get();}catch(...){}reload_.reset();}
                bundle_.http->shutdown();
                // Worker tasks may hold a borrowed HTTP engine for time
                // refresh. Join before destroying the bundle.
                (void)application_->report_dependencies(true,false);
                const auto stopped=application_->shutdown();
                bundle_.ws->shutdown();pending_.clear();maintenance_.reset();drained_=true;
                if(!stopped)throw std::runtime_error("foundation runtime shutdown");
            }
        private:
            enum class MaintenanceKind { automatic, list, reconcile };
            bool start_maintenance(MaintenanceKind kind,std::string value,std::size_t count,
                std::optional<srv::Reply> response={},std::string principal={}){
                if(!journal_||!private_pool_||!factories_.private_contracts||maintenance_||stopping_||reloading_)return false;
                auto control_slot=ControlWorkLease::acquire(control_worker_busy_);if(!control_slot)return false;
                // В recovery list теперь могут быть длинные batch references.
                // Учитываем их DOM/serialized копии до admission; count <=100.
                const auto bytes=kind==MaintenanceKind::list?std::max(std::size_t{256U*1024U},count*(reconciliation_reference_limit+2048U)*2U):std::size_t{256U*1024U};
                auto reservation=application_->resources().acquire({0,1,bytes},ResourceClass::control);
                if(!reservation)return false;
                auto promise=std::make_shared<std::promise<MaintenanceResult>>();
                Maintenance job{promise->get_future(),{},std::move(response),std::move(principal),policy_,ex::Clock::now()+30s};
                auto journal=journal_;auto contracts=factories_.private_contracts;auto snapshot=bundle_.snapshot;auto* http=bundle_.http.get();
                auto policies=policies_;auto clock=clock_;auto limiter=limiter_;auto transport=bundle_.transport;
                const auto limits=factories_.settings.limits;
                auto ticket=private_pool_->submit([control_slot=std::move(*control_slot),promise,journal,contracts,snapshot,http,policies,clock,limiter,transport,kind,value=std::move(value),count,limits,ws_contracts=factories_.ws_contracts,ws_recs=factories_.ws_reconciliations](qxs::ops::Control control)->qxs::Result<void>{
                    (void)control_slot;
                    MaintenanceResult result;
                    try{
                        PrivateExecutor executor(*policies,*clock,*limiter,*transport,journal.get(),clock_refresh(http,snapshot,clock,limits.max_timeout),limits.safe_read_retries,response_limit(limits),true);
                        auto recover=[&](const RecoveryCommand& item,qxs::ops::Control ctl){
                            if(ws_contracts&&ws_recs){auto c=ws_contracts->find(item.operation_id);auto r=ws_recs->find(item.operation_id);
                                if(c!=ws_contracts->end()&&r!=ws_recs->end()){
                                    const auto rev=snapshot->exchange(c->second.identity.exchange);
                                    if(rev&&rev->id()==c->second.identity.catalog_revision&&c->second.identity.kind==OperationKind::websocket_rpc)
                                        return executor.reconcile_known(item,*snapshot,*contracts,c->second.identity,r->second,ctl);
                                }}
                            return executor.reconcile(item,*snapshot,*contracts,ctl);
                        };
                        const qxs::db::Control db_control{control.deadline,control.stop};
                        if(kind==MaintenanceKind::reconcile){
                            auto item=journal->recovery_item(value,db_control);
                            if(!item)result.status=item.error();else if(!*item)result.status=Status::invalid_request;
                            else{auto state=recover(**item,control);
                                if(!state)result.status=state.error();else result.body["command_state"]=std::string(wire_name(*state));}
                        }else{
                            auto page=journal->recovery_page(value,count,db_control);
                            if(!page)result.status=page.error();else if(kind==MaintenanceKind::list){
                                bj::array rows;
                                for(const auto& item:*page){
                                    bj::object row{{"id",item.operation.id},{"operation",item.operation_id},{"catalog_revision",item.revision},{"reference",item.reconciliation_ref},{"created_ms",item.operation.created_ms},{"command_state",item.active?"PENDING":"UNKNOWN_OUTCOME"}};
                                    if(auto scope=decode_scope(item.scope);scope){row["principal"]=scope->principal;row["account"]=scope->account;row["command_id"]=scope->command_id;row["environment"]=scope->environment;}
                                    rows.emplace_back(std::move(row));
                                }
                                result.body["commands"]=std::move(rows);
                                result.body["next"]=page->size()==count?page->back().operation.id:std::string{};
                            }else{
                                // Automatic work never grants another send of the
                                // original write. Bounded page, bounded read deadline.
                                for(const auto& item:*page){
                                    if(!qxs::ops::check(control))break;
                                    auto per=control;
                                    const auto contract=contracts->find(item.operation_id);
                                    const bool batch=(contract!=contracts->end()&&contract->second.reconciliation&&contract->second.reconciliation->expand_references)||(ws_recs&&ws_recs->contains(item.operation_id)&&ws_recs->at(item.operation_id).expand_references);
                                    // Пакет требует до 20 подписанных read. Общий job
                                    // остаётся ограничен 30s; одиночные операции — 3s.
                                    per.deadline=std::min(per.deadline,ex::Clock::now()+(batch?25s:3s));
                                    (void)recover(item,per);
                                    result.cursor=item.operation.id;
                                }
                                if(page->empty()||(page->size()<count&&!result.cursor.empty()&&result.cursor==page->back().operation.id))result.cursor.clear();
                                // Terminal-only retention; DB owner and control
                                // are shared with normal command completion.
                                if(qxs::ops::check(control)&&result.cursor.empty()){
                                    constexpr auto age=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::days(31)).count();
                                    auto pruned=journal->prune_terminal(now_ms()-age,128,db_control);if(!pruned)result.status=pruned.error();
                                }
                            }
                        }
                    }catch(...){result.status=Status::unavailable;}
                    result.body["status"]=std::string(wire_name(result.status));
                    promise->set_value(std::move(result));return {};
                },{job.deadline,job.stop.get_token()});
                if(!ticket)return false;
                job.budget.emplace(std::move(*reservation));maintenance_.emplace(std::move(job));return true;
            }
            void poll_maintenance(){
                if(maintenance_){
                    auto& job=*maintenance_;
                    if(stopping_||ex::Clock::now()>=job.deadline)job.stop.request_stop();
                    if(job.future.wait_for(0ms)==std::future_status::ready){
                        MaintenanceResult result;
                        try{result=job.future.get();}catch(...){result.status=Status::unavailable;result.body=error(result.status);}
                        if(job.response){const auto* p=policy_->principal(job.principal);
                            const bool allowed=p&&p->admin&&job.admitted->same_authentication(job.principal,*policy_);
                            audit(job.principal,maintenance_action_,allowed?result.status:Status::access_denied);
                            if(!allowed)reply_error(*job.response,Status::access_denied);
                            else reply(*job.response,http_status(result.status),std::move(result.body));
                        }else{
                            if(result.status==Status::ok)recovery_cursor_=std::move(result.cursor);
                            next_maintenance_=ex::Clock::now()+(recovery_cursor_.empty()?30s:5s);
                        }
                        maintenance_.reset();
                    }
                }
                if(!maintenance_&&journal_&&!stopping_&&!reloading_&&ex::Clock::now()>=next_maintenance_){
                    next_maintenance_=ex::Clock::now()+30s;
                    (void)start_maintenance(MaintenanceKind::automatic,recovery_cursor_,8);
                }
            }
            void dispatch_private(){
                if(!private_pool_||stopping_||reloading_)return;
                for(;;){
                    const auto stats=private_pool_->statistics();
                    const auto ceiling=ordinary_worker_ceiling(factories_.settings.worker_threads,control_worker_busy_->load(std::memory_order_acquire));
                    if(!stats.accepting||stats.running+stats.queued>=ceiling||
                        stats.queued>=factories_.settings.worker_queue)return;
                    auto it=private_order_.choose(pending_.begin(),pending_.end(),[](const Pending& p){
                        return bool(p.private_task)&&!p.abandoned&&!p.stop.stop_requested()&&ex::Clock::now()<p.deadline;
                    },[](const Pending& p){return std::string_view(p.principal);});
                    if(it==pending_.end())return;
                    private_order_.dispatched(it->principal);
                    auto task=std::move(it->private_task);it->private_task={};
                    auto ticket=private_pool_->submit(std::move(task),{it->deadline,it->stop.get_token()});
                    if(!ticket){
                        const auto status=ticket.error()==std::errc::timed_out?Status::timeout:
                            ticket.error()==std::errc::operation_canceled?Status::unavailable:Status::overloaded;
                        reply(it->reply,http_status(status),base(*it,status,DeliveryState::not_sent));
                        pending_.erase(it);
                    }else{
                        it->private_ticket.emplace(std::move(*ticket));
                    }
                }
            }
            void recovery_request(const srv::Request& r,const Identity& p,const srv::Reply& response){
                // Local admin only. No caller-supplied outcome or external URL.
                if(!r.peer.local||!p.admin){reply_error(response,Status::access_denied);return;}
                qxs::JsonLimits limits;limits.max_bytes=4096;auto parsed=qxs::parse_json(r.body,limits);
                if(!parsed||!parsed->is_object()){reply_error(response,Status::invalid_request);return;}
                const auto& o=parsed->as_object();
                if(r.target=="/v1/admin/reconcile"){
                    auto id=text(o.if_contains("id"));
                    if(o.size()!=(o.contains("if_match")?2U:1U)||!valid_identifier(id)){reply_error(response,Status::invalid_request);return;}
                    if(!matches(o,p,response))return;
                    if(reloading_||!journal_){reply_error(response,Status::unavailable);return;}
                    if(!start_maintenance(MaintenanceKind::reconcile,std::string(id),1,response,p.id))reply_error(response,Status::overloaded);
                    else{++control_revision_;maintenance_action_="reconcile";}
                    return;
                }
                if(reloading_||!journal_){reply_error(response,Status::unavailable);return;}
                auto after=text(o.if_contains("after"));const auto* lim=o.if_contains("limit");
                if(o.size()!=2||!o.if_contains("after")||!o.at("after").is_string()||(!after.empty()&&!valid_identifier(after))||!lim||!lim->is_int64()||lim->as_int64()<1||lim->as_int64()>100){reply_error(response,Status::invalid_request);return;}
                if(!start_maintenance(MaintenanceKind::list,std::string(after),static_cast<std::size_t>(lim->as_int64()),response,p.id))reply_error(response,Status::overloaded);
                else maintenance_action_="recovery";
            }
            const Identity* authenticate(const srv::Request& r)const{
                if(r.find_header("Origin"))return nullptr; // Никакого browser IPC/CSRF.
                auto auth=r.find_header("Authorization").value_or(std::string_view{});
                if(r.peer.local&&r.peer.uid)return policy_->identify(r.peer.uid,{},auth);
                if(r.peer.tls&&!r.peer.certificate_sha256.empty()&&auth.empty())return policy_->identify({},r.peer.certificate_sha256,{});
                return nullptr;
            }
            struct ErrorDetail {
                unsigned http_status=0;
                std::string_view code{};
                std::string_view message{};
            };
            struct RecentError {
                std::int64_t time_ms=0;
                std::string operation;
                std::string status;
                unsigned upstream_http_status=0;
                std::string exchange_code;
                std::string message;
            };
            static std::string sanitize_error_text(std::string_view input,std::size_t limit){
                std::string out;
                out.reserve(std::min(input.size(),limit));
                for(unsigned char ch:input){
                    if(out.size()>=limit)break;
                    if(ch=='\r'||ch=='\n'||ch=='\t')out.push_back(' ');
                    else if(ch>=0x20&&ch!=0x7f)out.push_back(static_cast<char>(ch));
                }
                return out;
            }
            void record_error(std::string_view operation,Status status,std::int64_t ts_ms,ex::Clock::time_point now,const ErrorDetail* detail){
                const std::string status_str(wire_name(status));
                ++call_errors_;
                ++call_errors_by_status_[status_str];
                RecentError entry{ts_ms,std::string(operation),status_str,
                    detail?detail->http_status:0U,
                    detail?sanitize_error_text(detail->code,64):std::string{},
                    detail?sanitize_error_text(detail->message,160):std::string{}};
                recent_errors_.push_back(entry);
                while(recent_errors_.size()>16)recent_errors_.pop_front();
                const auto log_key=std::make_pair(entry.operation,entry.status);
                auto it=error_log_due_.find(log_key);
                if(it==error_log_due_.end()){
                    if(error_log_due_.size()>=128){
                        std::erase_if(error_log_due_,[now](const auto& kv){return now>=kv.second;});
                    }
                    if(error_log_due_.size()<128){
                        error_log_due_.emplace(log_key,now+60s);
                        std::cerr<<"call_error time_ms="<<ts_ms<<" operation="<<entry.operation
                                 <<" status="<<entry.status<<" http="<<entry.upstream_http_status
                                 <<" code="<<entry.exchange_code<<" msg="<<entry.message<<'\n';
                    }
                }else if(now>=it->second){
                    it->second=now+60s;
                    std::cerr<<"call_error time_ms="<<ts_ms<<" operation="<<entry.operation
                             <<" status="<<entry.status<<" http="<<entry.upstream_http_status
                             <<" code="<<entry.exchange_code<<" msg="<<entry.message<<'\n';
                }
            }
            bj::object base(const Pending& p,Status status,DeliveryState delivery,const ErrorDetail* detail=nullptr){
                const auto now=ex::Clock::now();
                const auto second=std::chrono::floor<std::chrono::seconds>(now);
                if(second!=rate_window_){
                    previous_rate_=second-rate_window_==1s?current_rate_:0;
                    rate_window_=second;current_rate_=0;
                }
                ++current_rate_;++completed_calls_;
                const auto ts_ms=now_ms();
                if(status!=Status::ok)record_error(p.identity.id,status,ts_ms,now,detail);
                last_latency_us_=std::chrono::duration_cast<std::chrono::microseconds>(now-p.started).count();
                return {{"request_id",p.request_id},{"operation",p.identity.id},{"profile",p.identity.profile},
                    {"catalog_revision",p.identity.catalog_revision},{"status",std::string(wire_name(status))},
                    {"delivery",std::string(wire_name(delivery))},{"received_at_ms",ts_ms}};
            }
            void add_payload(bj::object& o,const ex::Payload& data){
                if(data.http_status)o["upstream_http_status"]=data.http_status;
                if(data.exchange_code)o["exchange_code"]=*data.exchange_code;
                if(data.exchange_message)o["exchange_message"]=*data.exchange_message;
                if(data.retry_after)o["retry_after_ms"]=data.retry_after->count();
                bj::object headers;
                for(const auto& [name,value]:data.allowed_headers)headers[name]=value;
                o["upstream_headers"]=std::move(headers);
                if(data.json_valid)o["raw_json"]=data.raw;
                else if(auto encoded=qxs::encoding::base64_encode(qxs::encoding::bytes(data.raw));encoded){
                    o["raw_base64"]=std::move(*encoded);o["content_type"]=data.content_type;
                }
            }
            void deliver_http(const Pending& p,const ex::HttpResult& result){
                if(result.http_status==429)++http_429_;
                if(!policy_->authorize(p.principal,p.identity,{})){
                    reply(p.reply,403,base(p,Status::access_denied,result.delivery));return;
                }
                if(result.status==Status::ok&&result.payload&&result.payload->server_time)(void)clock_->publish(p.identity,*result.payload->server_time);
                const ErrorDetail detail{
                    result.payload?result.payload->http_status:result.http_status,
                    (result.payload&&result.payload->exchange_code)?std::string_view(*result.payload->exchange_code):std::string_view{},
                    (result.payload&&result.payload->exchange_message)?std::string_view(*result.payload->exchange_message):std::string_view{}};
                auto o=base(p,result.status,result.delivery,&detail);o["cached"]=result.cached;o["attempts"]=result.attempts;
                if(result.payload)add_payload(o,*result.payload);
                else if(result.http_status!=0)o["upstream_http_status"]=result.http_status;
                reply(p.reply,result.delivery==DeliveryState::response_received?200:http_status(result.status),std::move(o));
            }
            const PrivateContract* private_contract(const catalog::ResolvedOperation& op)const{
                if(!factories_.private_contracts||!private_pool_)return nullptr;
                const auto i=factories_.private_contracts->find(op.operation->identity.id);
                if(i==factories_.private_contracts->end()||i->second.session_only||!i->second.matches(op))return nullptr;
                const auto& c=i->second;
                auto time=bundle_.snapshot->resolve(c.time_operation);
                if(!time||!rest_ids.contains(c.time_operation)||time->operation->auth!="none")return nullptr;
                const auto& id=time->operation->identity;
                if(id.kind!=OperationKind::rest||id.access!=Access::public_data||id.effect!=Effect::read||id.exchange!=c.exchange||id.environment!=c.environment||id.profile!=c.time_profile)return nullptr;
                return &c;
            }
            bool private_reply_authorized(const Pending& p)const{
                if(!p.admitted||!policies_->still_authorized(*p.admitted,p.principal,p.identity,p.account_ref))return false;
                if(p.identity.kind==OperationKind::mcp){
                    const auto* c=mcp_?mcp_->find(p.identity.id):nullptr;
                    return c&&mcp_authorized(*mcp_,*c,*policies_,*p.admitted,p.principal,p.account_ref);
                }
                if(p.identity.kind==OperationKind::websocket_rpc){
                    if(!factories_.ws_sessions)return false;
                    auto session=factories_.ws_sessions->find(ws_session_key(p.identity.exchange,p.identity.profile));if(session==factories_.ws_sessions->end())return false;
                    std::vector<OperationIdentity> guards;
                    const auto guard=[&](const std::string& id){auto op=bundle_.snapshot->resolve(id);if(!op||op->operation->identity.catalog_revision!=p.identity.catalog_revision)return false;guards.push_back(op->operation->identity);return true;};
                    if(!session->second->proof_read.empty()&&!guard(session->second->proof_read))return false;
                    if(auto read=session->second->recovery_reads.find(p.identity.id);read!=session->second->recovery_reads.end()&&!guard(read->second))return false;
                    return policies_->authorize_session_dispatch(*p.admitted,p.principal,p.identity,guards,p.account_ref,[]{return true;});
                }
                if(p.identity.kind!=OperationKind::rest||!factories_.private_contracts)return true;
                return rest_authorized(*p.admitted,p.principal,p.identity,p.account_ref);
            }
            bool rest_authorized(const Policy& admitted,const std::string& principal,
                                 const OperationIdentity& identity,const std::string& account_ref)const{
                const auto it=factories_.private_contracts->find(identity.id);
                if(it==factories_.private_contracts->end()||!it->second.binding)return true;
                const auto proof=bundle_.snapshot->resolve(it->second.binding->read_operation);
                if(!proof||proof->operation->identity.catalog_revision!=identity.catalog_revision)return false;
                std::vector<OperationIdentity> guards{proof->operation->identity};
                if(it->second.bind_write&&!it->second.external_reconciliation){
                    if(!it->second.reconciliation)return false;
                    const auto recovery=bundle_.snapshot->resolve(it->second.reconciliation->read_operation);
                    if(!recovery||recovery->operation->identity.catalog_revision!=identity.catalog_revision)return false;
                    guards.push_back(recovery->operation->identity);
                }
                return policies_->authorize_session_dispatch(admitted,principal,identity,guards,account_ref,[]{return true;});
            }
            void deliver_private(const Pending& p,const PrivateResult& result){
                if(result.result.http_status==429)++http_429_;
                if(!private_reply_authorized(p)){
                    reply(p.reply,403,base(p,Status::access_denied,result.result.delivery));return;
                }
                const auto& r=result.result;
                const ErrorDetail detail{
                    r.payload?r.payload->http_status:r.http_status,
                    (r.payload&&r.payload->exchange_code)?std::string_view(*r.payload->exchange_code):std::string_view{},
                    (r.payload&&r.payload->exchange_message)?std::string_view(*r.payload->exchange_message):std::string_view{}};
                auto o=base(p,r.status,r.delivery,&detail);o["attempts"]=r.attempts;o["cached"]=false;
                if(result.command_state)o["command_state"]=std::string(wire_name(*result.command_state));
                if(result.command_state==CommandState::unknown_outcome)++unknown_replies_;
                if(r.payload)add_payload(o,*r.payload);
                else if(r.http_status!=0)o["upstream_http_status"]=r.http_status;
                reply(p.reply,r.delivery==DeliveryState::response_received?200:http_status(r.status),std::move(o));
            }
            const ex::WsOperationContract* trusted_ws(const catalog::MultiRevision& snapshot,std::string_view op)const{
                if(!factories_.ws_contracts)return nullptr;
                const auto it=factories_.ws_contracts->find(op);if(it==factories_.ws_contracts->end())return nullptr;
                const auto& id=it->second.identity;const auto rev=snapshot.exchange(id.exchange);
                const auto* profile=rev?rev->protocols().profile(id.profile):nullptr;
                if(!rev||rev->id()!=id.catalog_revision||id.id!=op||resolve_catalog(snapshot,op)||!profile||(profile->endpoint.empty()&&profile->provisioned_path.empty())||profile->access!=id.access||
                    profile->environment!=id.environment||!it->second.prepare||!it->second.classify)return nullptr;
                if((id.kind==OperationKind::websocket_rpc&&profile->protocol!=catalog::Protocol::websocket_rpc&&
                    !(profile->protocol==catalog::Protocol::websocket_stream&&profile->access==Access::private_account&&catalog::quota_plan(profile->quotas,catalog::QuotaAction::rpc)))||
                   (id.kind==OperationKind::websocket_subscription&&profile->protocol!=catalog::Protocol::websocket_stream)||
                   (id.kind!=OperationKind::websocket_rpc&&id.kind!=OperationKind::websocket_subscription))return nullptr;
                return &it->second;
            }
            std::optional<Resolved> resolve(const catalog::MultiRevision& snapshot,std::string_view op)const{
                if(auto base_op=resolve_catalog(snapshot,op))return base_op;
                if(const auto* contract=trusted_ws(snapshot,op))return Resolved{contract->identity,true};
                if(const auto* contract=mcp_?mcp_->find(op):nullptr){
                    const auto revision=snapshot.exchange("bitget");
                    if(revision&&revision->id()==contract->identity.catalog_revision)return Resolved{contract->identity,true};
                }
                return {};
            }
            std::expected<std::shared_ptr<ex::WsBinding>,Status> ws_binding(const OperationIdentity& id,std::string principal,std::string ref){
                if(!factories_.ws_sessions)return std::unexpected(Status::unsupported_operation);
                const auto it=factories_.ws_sessions->find(ws_session_key(id.exchange,id.profile));
                if(it==factories_.ws_sessions->end())return std::unexpected(Status::unsupported_operation);
                return bind_private_ws(policies_,policy_,clock_,*bundle_.http,bundle_.snapshot,it->second,id,std::move(principal),std::move(ref),
                    bundle_.transport,limiter_,&application_->resources(),response_limit(factories_.settings.limits),
                    SessionCommandRuntime{journal_,factories_.private_contracts,private_pool_,
                        clock_refresh(bundle_.http.get(),bundle_.snapshot,clock_,factories_.settings.limits.max_timeout),control_worker_busy_});
            }
            bool ws_write_supported(const ex::WsOperationContract& c)const{
                if(c.identity.effect==Effect::read)return true;
                if(!journal_||!c.evidence||(!c.reconciliation_ref&&!c.bind_request))return false;
                if(c.external_reconciliation)return c.bind_request&&c.identity.effect==Effect::write;
                if(!factories_.ws_reconciliations)return false;
                const auto rec=factories_.ws_reconciliations->find(c.identity.id);
                if(rec==factories_.ws_reconciliations->end()||!rec->second.parameters||!rec->second.evidence)return false;
                auto read=bundle_.snapshot->resolve(rec->second.read_operation);
                return read&&read->operation->identity.effect==Effect::read&&read->operation->identity.exchange==c.identity.exchange&&
                    read->operation->identity.environment==c.identity.environment&&read->operation->identity.catalog_revision==c.identity.catalog_revision&&private_contract(*read);
            }
            void private_ws_rpc(const Identity& principal,const RequestDocument& doc,const ex::WsOperationContract& contract,
                const srv::Reply& response,std::string_view params,const Limits& limits,ResourceBudget::Lease lease){
                const auto& id=contract.identity;const bool write=id.effect!=Effect::read;
                if(!private_pool_||!ws_write_supported(contract)){reply_error(response,Status::unsupported_operation);return;}
                if(!doc.fields.account_ref||doc.fields.max_age||write!=doc.fields.command_id.has_value()){
                    reply_error(response,Status::invalid_request);return;}
                auto binding=ws_binding(id,principal.id,*doc.fields.account_ref);if(!binding){reply_error(response,binding.error());return;}
                Pending entry{response,principal.id,doc.fields.request_id,id,ex::Clock::now()+doc.fields.timeout.value_or(limits.total_timeout),{}, {}, {}};
                entry.admitted=policy_;entry.account_ref=*doc.fields.account_ref;entry.write=write;entry.budget.emplace(std::move(lease));
                auto promise=std::make_shared<std::promise<PrivateResult>>();entry.private_call.emplace(promise->get_future());
                auto* ws=bundle_.ws.get();auto journal=journal_;auto contracts=factories_.ws_contracts;const auto* c=&contract;
                entry.private_task=[ws,journal,contracts,c,binding=std::move(*binding),promise,
                    params=std::string(params),command=doc.fields.command_id.value_or("")](qxs::ops::Control control)->qxs::Result<void>{
                    (void)contracts;promise->set_value(execute_private_ws(*ws,journal.get(),*c,binding,params,command,control));return {};
                };
                pending_.push_back(std::move(entry));
            }
            void private_call(const Identity& principal,const RequestDocument& doc,const catalog::ResolvedOperation& op,const srv::Reply& response,std::string_view params,const Limits& limits,ResourceBudget::Lease lease){
                const auto* contract=private_contract(op);if(!contract){reply_error(response,Status::unsupported_operation);return;}
                if(op.operation->identity.effect!=Effect::read&&!journal_){reply_error(response,Status::unavailable);return;}
                if(doc.fields.max_age||!doc.fields.account_ref){reply_error(response,Status::invalid_request);return;}
                const auto& identity=op.operation->identity;const bool write=identity.effect!=Effect::read;
                if(write!=doc.fields.command_id.has_value()){reply_error(response,Status::invalid_request);return;}
                Pending entry{response,principal.id,doc.fields.request_id,identity,ex::Clock::now()+doc.fields.timeout.value_or(limits.total_timeout),{}, {}, {}};
                entry.admitted=policy_;entry.account_ref=*doc.fields.account_ref;entry.write=write;entry.budget.emplace(std::move(lease));
                PrivateInvocation call{op,policy_,principal.id,entry.account_ref,doc.fields.command_id.value_or(""),std::string(params)};
                auto promise=std::make_shared<std::promise<PrivateResult>>();entry.private_call.emplace(promise->get_future());
                auto policies=policies_;auto clock=clock_;auto limiter=limiter_;auto transport=bundle_.transport;auto journal=journal_;auto contracts=factories_.private_contracts;
                auto* http=bundle_.http.get();auto snapshot=bundle_.snapshot;
                entry.private_task=[call=std::move(call),promise,policies,clock,limiter,transport,journal,contracts,contract,http,snapshot,limits](qxs::ops::Control control)->qxs::Result<void>{
                    (void)contracts; // keeps immutable contract pointer alive
                    // Bundle replacement запрещён, пока worker queued/running.
                    // Drain останавливает HTTP engine, но не уничтожает его до join.
                    auto refresh=clock_refresh(http,snapshot,clock,limits.max_timeout);
                    PrivateExecutor executor(*policies,*clock,*limiter,*transport,journal.get(),std::move(refresh),limits.safe_read_retries,response_limit(limits));
                    promise->set_value(executor.execute(call,*contract,control));return {};
                };
                pending_.push_back(std::move(entry));
            }
            struct Observation {
                ex::Clock::time_point next{},expires{};
                std::string token;
                std::uint64_t revision=0;
            };
            bool matches(const bj::object& o,const Identity& p,const srv::Reply& response)const{
                if(!o.contains("if_match"))return true; // legacy v1
                const auto* value=o.if_contains("if_match");
                if(!value||!value->is_string()||value->as_string().empty()){
                    reply_error(response,Status::invalid_request);return false;
                }
                const auto it=observations_.find(p.id);
                if(it!=observations_.end()&&it->second.revision==control_revision_&&
                   ex::Clock::now()<it->second.expires&&
                   std::string_view(value->as_string())==it->second.token)return true;
                reply_error(response,Status::command_conflict);return false;
            }
            void audit(std::string_view principal,std::string_view action,Status result)const{
                std::clog<<"admin time_ms="<<now_ms()<<" boot="<<boot_id_<<" principal="<<principal
                         <<" action="<<action<<" result="<<wire_name(result)
                         <<" config_revision="<<config_revision_<<'\n';
            }
            void finish_reload(Status status){
                last_reload_=status;
                audit(reload_principal_,"reload",status);
                if(status!=Status::ok){reply_error(reload_reply_,status);return;}
                reply(reload_reply_,200,{{"status","OK"},{"boot_id",boot_id_},{"config_revision",config_revision_}});
            }
            void status_snapshot(const Identity& p,const srv::Reply& response,bool extended){
                const auto now=ex::Clock::now();
                if(extended){
                    auto& next=observations_[p.id].next;
                    if(now<next){reply_error(response,Status::rate_limited);return;}
                    next=now+500ms;
                }
                const auto state=application_->snapshot();
                const bool live=state&&state->health.live&&!stopping_;
                const bool ready=live&&state->health.ready&&!reloading_;
                const auto h=bundle_.http->statistics();
                ex::WsProfiles streams;
                const auto w=bundle_.ws->statistics(streams);
                const auto budget=application_->resources().snapshot();
                bj::object rev;
                for(const auto* name:{"bitget","binance","bingx","bybit","gate"})
                    if(auto current=bundle_.snapshot->exchange(name))rev[name]=current->id();
                bj::object out{{"status","OK"},{"ready",ready},{"catalog_revisions",std::move(rev)},
                    {"http_pending",h.pending},{"http_active",h.active},{"http_dispatches",h.dispatches},
                    {"http_coalesced",h.coalesced},{"ws_sessions",w.sessions},{"ws_channels",w.channels},
                    {"ws_consumers",w.consumers},{"ws_connects",w.connects},{"ws_reconnects",w.reconnects},
                    {"ws_overflow",w.overflow},{"budget_clients",budget.used.clients},
                    {"budget_pending",budget.used.pending},{"budget_bytes",budget.used.bytes},
                    {"budget_capacity_bytes",budget.capacity.bytes},{"budget_control_bytes",budget.control_reserve.bytes},
                    {"budget_control_pending",budget.control_reserve.pending}};
                out["api_version"]=1;out["service_version"]=QXS_GATEWAY_VERSION;
                if(state)out["uptime_ms"]=state->uptime.count();
                out["ws_heartbeat_received"]=w.heartbeat_received;out["ws_nacks"]=w.nacks;
                if(p.admin||p.observe){
                    const auto elapsed=std::chrono::floor<std::chrono::seconds>(now)-rate_window_;
                    out["calls_per_second"]=elapsed==0s?previous_rate_:elapsed==1s?current_rate_:0;
                    out["calls_completed"]=completed_calls_;out["call_errors"]=call_errors_;
                    {
                        bj::object errors_by_status;
                        for(const auto& [status_key,count]:call_errors_by_status_)errors_by_status[status_key]=count;
                        out["call_errors_by_status"]=std::move(errors_by_status);
                        bj::array recent;
                        for(const auto& err:recent_errors_){
                            bj::object row{{"time_ms",err.time_ms},{"operation",err.operation},{"status",err.status}};
                            if(err.upstream_http_status)row["upstream_http_status"]=err.upstream_http_status;
                            if(!err.exchange_code.empty())row["exchange_code"]=err.exchange_code;
                            if(!err.message.empty())row["message"]=err.message;
                            recent.emplace_back(std::move(row));
                        }
                        out["recent_errors"]=std::move(recent);
                    }
                    out["http_429_responses"]=http_429_;
                    if(completed_calls_)out["last_call_latency_us"]=last_latency_us_;
                    out["pending_writes"]=std::ranges::count_if(pending_,[](const Pending& job){return job.write;});
                    out["unknown_outcome_replies"]=unknown_replies_;
                    if(!last_quota_||now>=quota_due_){
                        last_quota_=limiter_->statistics();quota_due_=now+500ms;
                    }
                    const auto& quota=*last_quota_;
                    out["connection_leases"]=quota.connection_leases;
                    out["active_quota_buckets"]=quota.active_buckets;
                    out["exhausted_quota_buckets"]=quota.exhausted;
                    out["blocked_domains"]=quota.blocked_domains;
                    bj::object remaining;
                    for(const auto& [key,value]:quota.remaining)remaining[key]=value;
                    out["quota_remaining_min"]=std::move(remaining);
                    out["quota_truncated"]=quota.truncated;
                }
                bool degraded=bool(private_pool_&&!journal_);
                if(extended){
                    if(policy_->instance_id().empty())out["instance_id"]=nullptr;
                    else out["instance_id"]=policy_->instance_id();
                    out["boot_id"]=boot_id_;out["config_revision"]=config_revision_;
                    out["sampled_at_ms"]=now_ms();out["valid_for_ms"]=2000;
                    out["fresh"]=bool(state);out["live"]=live;out["reloading"]=reloading_;
                    out["journal"]=!private_pool_?"DISABLED":journal_?"OPEN":"UNAVAILABLE";
                    out["recovery"]=!private_pool_?"DISABLED":!journal_?"UNAVAILABLE":maintenance_?"BUSY":"IDLE";
                    out["http_queue_bytes"]=h.queue_bytes;out["http_rejected"]=h.rejected;
                    out["ws_queue_bytes"]=w.queued_bytes;out["ws_quota_denials"]=w.quota_denials;
                    out["can_reload"]=p.admin&&ready;out["can_reconcile"]=p.admin&&ready&&journal_&&!maintenance_;
                    if(p.admin&&ready){
                        auto& issued=observations_.at(p.id);
                        issued.token=boot_id_+"."+std::to_string(++sample_id_);
                        issued.revision=control_revision_;issued.expires=now+2s;
                        out["if_match"]=issued.token;
                    }
                    if(p.admin&&last_reload_)out["last_reload_status"]=std::string(wire_name(*last_reload_));
                }
                {
                    bj::object profiles;
                    for(const auto& g:p.grants){
                        auto op=resolve(*bundle_.snapshot,g.operation);
                        if(!op||!policy_->authorize(p.id,op->identity,g.account_ref))continue;
                        const auto key=op->identity.exchange+"."+op->identity.profile;
                        const auto it=streams.find(key);
                        if(it!=streams.end()&&it->second.live<it->second.channels)degraded=true;
                        if(profiles.size()>=64&&!profiles.contains(key)){out["profiles_truncated"]=true;continue;}
                        bj::object view{{"acl","AUTHORIZED"}};
                        if(it!=streams.end()){
                            const auto& s=it->second;
                            view["sessions"]=s.sessions;view["open"]=s.open;
                            view["channels"]=s.channels;view["live_channels"]=s.live;
                            view["consumers"]=s.consumers;
                            if(s.last_data_age)view["last_data_age_ms"]=s.last_data_age->count();
                        }
                        profiles[key]=std::move(view);
                    }
                    out["degraded"]=degraded;
                    out["profiles"]=std::move(profiles);
                }
                reply(response,200,std::move(out));
            }
            void on_http(srv::Request r,srv::Reply response){
                const auto* p=authenticate(r);if(!p){reply_error(response,Status::access_denied);return;}
                if(r.method=="GET"&&r.target=="/v1/health"&&r.body.empty()){
                    auto state=application_->snapshot();const bool live=state&&state->health.live&&!stopping_;const bool ready=state&&state->health.ready&&!stopping_&&!reloading_;
                    reply(response,live?200U:503U,{{"status",live?"OK":"UNAVAILABLE"},{"live",live},{"ready",ready},{"listener_active",true},{"api_version",1},{"service_version",QXS_GATEWAY_VERSION},{"boot_id",boot_id_}});return;}
                if(r.method=="GET"&&r.target=="/v1/status?snapshot=1"&&r.body.empty()){
                    if(!r.peer.local||(!p->observe&&!p->admin)){reply_error(response,Status::access_denied);return;}
                    status_snapshot(*p,response,true);return;}
                if(r.method=="GET"&&r.target=="/v1/status"&&r.body.empty()){
                    status_snapshot(*p,response,false);return;}
                if(r.method=="GET"&&r.target=="/v1/capabilities"&&r.body.empty()){
                    bj::array ops,details;bool private_enabled=false,writes=false;
                    for(const auto& g:p->grants){auto op=resolve(*bundle_.snapshot,g.operation);if(!op||!policy_->authorize(p->id,op->identity,g.account_ref))continue;
                        const auto append=[&]{
                            const auto& id=op->identity;
                            const char* effect="unspecified";
                            switch(id.effect){
                            case Effect::read:effect="read";break;
                            case Effect::write:effect="trade";break;
                            case Effect::transfer:effect="transfer";break;
                            case Effect::withdraw:effect="withdraw";break;
                            case Effect::credential:effect="credential";break;
                            case Effect::admin:effect="admin";break;
                            case Effect::unspecified:break;
                            }
                            bj::object schemas{{"revision",id.catalog_revision},{"operation",id.id}};
                            if(auto rest=bundle_.snapshot->resolve(id.id)){
                                schemas["request"]=rest->operation->request_schema;
                                bj::object variants;
                                for(const auto& [variant,name]:rest->operation->response_variants)
                                    variants[variant]=name;
                                schemas["responses"]=std::move(variants);
                            }else if(id.kind==OperationKind::mcp&&mcp_){
                                const auto* reviewed=mcp_->find(id.id);
                                if(!reviewed)return;
                                schemas["request"]=reviewed->request_schema;
                                schemas["responses"]=bj::object{{"success",reviewed->success_schema}};
                            }
                            bj::object detail{{"operation",id.id},{"profile",id.profile},{"effect",effect},
                                {"available",!stopping_&&!reloading_},{"schemas",std::move(schemas)}};
                            if(!g.account_ref.empty())detail["account_ref"]=g.account_ref;
                            details.emplace_back(std::move(detail));
                            ops.emplace_back(g.operation);
                        };
                        if(op->enabled){
                            if(op->identity.kind==OperationKind::mcp){
                                const auto* c=mcp_?mcp_->find(g.operation):nullptr;
                                if(!c||!mcp_authorized(*mcp_,*c,*policies_,*policy_,p->id,g.account_ref)||(c->identity.effect!=Effect::read&&!journal_))continue;
                                private_enabled|=c->identity.access==Access::private_account;writes|=c->identity.effect!=Effect::read;
                                append();continue;
                            }
                            if(op->identity.access==Access::private_account){const auto* contract=trusted_ws(*bundle_.snapshot,g.operation);
                                 if((contract&&!ws_write_supported(*contract))||!ws_binding(op->identity,p->id,g.account_ref))continue;
                                private_enabled=true;writes|=op->identity.effect!=Effect::read;}
                            append();
                        }
                        else if(auto private_op=bundle_.snapshot->resolve(g.operation);
                                private_op&&private_contract(*private_op)&&
                                (private_op->operation->identity.effect==Effect::read||journal_)&&
                                rest_authorized(*policy_,p->id,op->identity,g.account_ref)){
                            append();private_enabled=true;writes|=op->identity.effect!=Effect::read;
                        }}
                    reply(response,200,{{"status","OK"},{"operations",std::move(ops)},{"details",std::move(details)},{"private_execution",private_enabled},{"writes_enabled",writes}});return;}
                if(stopping_){reply_error(response,Status::unavailable);return;}
                if(r.method=="POST"&&(r.target=="/v1/admin/recovery"||r.target=="/v1/admin/reconcile")){recovery_request(r,*p,response);return;}
                if(r.method=="POST"&&r.target=="/v1/admin/reload"){
                    if(!r.peer.local||!p->admin){reply_error(response,Status::access_denied);return;}
                    qxs::JsonLimits limits;limits.max_bytes=4096;
                    auto parsed=qxs::parse_json(r.body,limits);
                    if(!parsed||!parsed->is_object()||(!parsed->as_object().empty()&&
                        (parsed->as_object().size()!=1||!parsed->as_object().contains("if_match")))){
                        reply_error(response,Status::invalid_request);return;}
                    if(!matches(parsed->as_object(),*p,response))return;
                    if(reloading_){reply_error(response,Status::unavailable);return;}
                    // Загрузка файлов/подготовка нового engine вне callback.
                    // Пока кандидат готовится, новые операции не принимаются;
                    // принятые публичные reads и subscriptions не блокируются.
                    auto old=policy_;auto policies=policies_;auto snapshot=bundle_.snapshot;auto root=root_;auto path=policy_path_;auto limiter=limiter_;auto factories=factories_;
                    reload_principal_=p->id;++control_revision_;reload_reply_=response;reloading_=true;
                    try{reload_.emplace(std::async(std::launch::async,[old=std::move(old),policies=std::move(policies),snapshot=std::move(snapshot),root=std::move(root),path=std::move(path),limiter=std::move(limiter),factories=std::move(factories)]()mutable->ReloadResult{
                        auto policy=Policy::load(path);if(!policy||!policies->can_publish(old,*policy))return std::unexpected(Status::config_error);
                        auto next=load_snapshot(root,snapshot,&factories);if(!next)return std::unexpected(next.error());
                        std::optional<Bundle> replacement;if(*next!=snapshot){auto b=build(*next,limiter,factories);if(!b)return std::unexpected(b.error());replacement.emplace(std::move(*b));}
                        return std::pair<Policy,std::optional<Bundle>>{std::move(*policy),std::move(replacement)};}));}
                    catch(...){reloading_=false;finish_reload(Status::overloaded);}return;}
                if(reloading_){reply_error(response,Status::unavailable);return;}
                if(r.method!="POST"||r.target!="/v1/call"){reply_error(response,Status::unsupported_operation);return;}
                if(pending_.size()>=std::min(max_pending,factories_.settings.limits.pending_requests)||std::count_if(pending_.begin(),pending_.end(),[&](const Pending& a){return a.principal==p->id;})>=16){reply_error(response,Status::overloaded);return;}
                Limits limits=factories_.settings.limits;limits.request_bytes=std::min(limits.request_bytes,max_http_body);limits.max_timeout=std::min(limits.max_timeout,60000ms);limits.total_timeout=std::min(limits.total_timeout,limits.max_timeout);auto doc=parse_call(r.body,limits);if(!doc){reply_error(response,doc.error().status);return;}
                auto resolved=resolve(*bundle_.snapshot,doc->fields.operation);if(!resolved){reply_error(response,Status::unsupported_operation);return;}
                if(resolved->identity.exchange=="bitget"&&resolved->identity.effect==Effect::credential&&(!r.peer.local||!p->admin)){reply_error(response,Status::access_denied);return;}
                auto auth=policy_->authorize(p->id,resolved->identity,doc->fields.account_ref.value_or(""));if(!auth){reply_error(response,auth.error());return;}
                auto lease=application_->resources().acquire({0,1,r.body.size()+response_limit(limits)});
                if(!lease){reply_error(response,Status::overloaded);return;}
                if(resolved->identity.kind==OperationKind::mcp){
                    const auto* contract=mcp_?mcp_->find(doc->fields.operation):nullptr;
                    if(!contract||!private_pool_||!mcp_authorized(*mcp_,*contract,*policies_,*policy_,p->id,doc->fields.account_ref.value_or(""))){reply_error(response,Status::access_denied);return;}
                    const bool write=contract->identity.effect!=Effect::read,priv=contract->identity.access==Access::private_account;
                    if(doc->fields.max_age||write!=doc->fields.command_id.has_value()||priv!=doc->fields.account_ref.has_value()){reply_error(response,Status::invalid_request);return;}
                    if(write&&!journal_){reply_error(response,Status::unavailable);return;}
                    Pending entry{response,p->id,doc->fields.request_id,contract->identity,ex::Clock::now()+doc->fields.timeout.value_or(limits.total_timeout),{}, {}, {}};
                    entry.admitted=policy_;entry.account_ref=doc->fields.account_ref.value_or("");entry.write=write;entry.budget.emplace(std::move(*lease));
                    McpInvocation call{policy_,p->id,entry.account_ref,doc->fields.command_id.value_or(""),doc->fields.operation,std::move(doc->params_preview)};
                    auto promise=std::make_shared<std::promise<PrivateResult>>();entry.private_call.emplace(promise->get_future());
                    auto contracts=mcp_;auto policies=policies_;auto transport=bundle_.transport;auto limiter=limiter_;auto journal=journal_;
                    entry.private_task=[contracts,policies,transport,limiter,journal,promise,call=std::move(call),limits](qxs::ops::Control ctl)->qxs::Result<void>{
                        promise->set_value(execute_mcp(*contracts,call,*policies,*transport,limiter,journal.get(),ctl,response_limit(limits)));return {};
                    };
                    pending_.push_back(std::move(entry));return;
                }
                if(resolved->identity.access==Access::private_account){
                    if(resolved->identity.kind==OperationKind::websocket_rpc){
                        const auto* contract=trusted_ws(*bundle_.snapshot,doc->fields.operation);auto params=raw_member(r.body,"params");
                        if(!contract||!params){reply_error(response,Status::unsupported_operation);return;}
                        private_ws_rpc(*p,*doc,*contract,response,*params,limits,std::move(*lease));return;
                    }
                    auto op=bundle_.snapshot->resolve(doc->fields.operation);auto params=raw_member(r.body,"params");
                    if(!op||!params){reply_error(response,Status::unsupported_operation);return;}
                    private_call(*p,*doc,*op,response,*params,limits,std::move(*lease));return;
                }
                if(!resolved->enabled||resolved->identity.access!=Access::public_data||resolved->identity.effect!=Effect::read){reply_error(response,Status::unsupported_operation);return;}
                if(doc->fields.command_id||doc->fields.account_ref||(doc->fields.max_age&&!resolved->identity.cacheable)){reply_error(response,Status::invalid_request);return;}
                auto params=raw_member(r.body,"params");if(!params){reply_error(response,Status::invalid_request);return;}
                Pending entry{response,p->id,doc->fields.request_id,resolved->identity,ex::Clock::now()+doc->fields.timeout.value_or(limits.total_timeout),{}, {}, {}};
                entry.budget.emplace(std::move(*lease));
                if(resolved->identity.kind==OperationKind::rest){auto f=bundle_.http->submit(doc->fields.operation,*params,{entry.principal,entry.deadline,entry.stop.get_token(),doc->fields.max_age});if(!f){reply_error(response,f.error());return;}entry.http.emplace(std::move(*f));}
                else if(resolved->identity.kind==OperationKind::websocket_rpc){auto id=trusted_ws(*bundle_.snapshot,doc->fields.operation)?bundle_.ws->trusted(entry.principal,doc->fields.operation,*params,entry.deadline):bundle_.ws->rpc(entry.principal,doc->fields.operation,*params,entry.deadline);if(!id){reply_error(response,id.error());return;}entry.rpc=*id;}
                else{reply_error(response,Status::unsupported_operation);return;}pending_.push_back(std::move(entry));
            }
            bool send(Client& c,bj::object obj){const auto kind=text(obj.if_contains("type"));
                return send_frame(c,bj::serialize(obj),srv::MessageKind::text,kind!="data"?ResourceClass::control:ResourceClass::normal);}
            bool send_binary(Client& c,bj::object metadata,std::string_view bytes){
                auto frame=stream_wire::encode(bj::serialize(metadata),bytes,max_stream_frame);
                if(!frame){(void)c.ws.close();return false;}return send_frame(c,std::move(*frame),srv::MessageKind::binary,ResourceClass::normal);
            }
            bool send_frame(Client& c,std::string payload,srv::MessageKind kind,ResourceClass lane){if(payload.size()>max_stream_frame){(void)c.ws.close();return false;}
                auto lease=application_->resources().acquire({0,0,payload.size()},lane);if(!lease){(void)c.ws.close();return false;}
                auto ws=c.ws;auto result=ws.send({kind,std::move(payload)},[ws,held=std::move(*lease)](srv::SendResult r)mutable{held.release();if(r.error)(void)ws.close();});if(!result)(void)ws.close();return result.has_value();}
            void remove_client(ClientKey key){auto it=clients_.find(key);if(it==clients_.end())return;for(const auto& [id,s]:it->second.subscriptions){(void)id;(void)bundle_.ws->unsubscribe(it->second.principal,s.upstream);}clients_.erase(it);}
            void on_message(ClientKey key,srv::Message msg){
                auto found=clients_.find(key);if(found==clients_.end())return;auto& c=found->second;
                auto fail=[&](Status s,std::string_view request={}){(void)send(c,{{"type","error"},{"request_id",std::string(request)},{"status",std::string(wire_name(s))}});};
                if(msg.kind!=srv::MessageKind::text||msg.data.size()>max_http_body){fail(Status::invalid_request);return;}
                if(stopping_||!policy_->principal(c.principal)){fail(Status::unavailable);return;}
                qxs::JsonLimits limits;limits.max_bytes=max_http_body;
                auto v=qxs::parse_json(msg.data,limits);
                if(!v||!v->is_object()){fail(reloading_?Status::unavailable:Status::invalid_request);return;}
                const auto& o=v->as_object();auto type=text(o.if_contains("type")),request=text(o.if_contains("request_id"));
                if(!valid_identifier(request)){fail(reloading_?Status::unavailable:Status::invalid_request);return;}
                if(reloading_){fail(Status::unavailable,request);return;}
                if(type=="ping"&&o.size()==2){(void)send(c,{{"type","pong"},{"request_id",std::string(request)}});return;}
                if(type=="unsubscribe"&&o.size()==3){auto id=text(o.if_contains("subscription_id"));auto it=std::find_if(c.subscriptions.begin(),c.subscriptions.end(),[&](const auto& x){return std::to_string(x.first)==id;});if(it==c.subscriptions.end()){fail(Status::invalid_request,request);return;}(void)bundle_.ws->unsubscribe(c.principal,it->second.upstream);c.subscriptions.erase(it);(void)send(c,{{"type","unsubscribed"},{"request_id",std::string(request)},{"subscription_id",std::string(id)}});return;}
                const bool has_ref=o.if_contains("account_ref")!=nullptr;
                if(type!="subscribe"||o.size()!=(has_ref?5U:4U)||!o.if_contains("params")||!o.at("params").is_object()||!o.if_contains("operation")){fail(Status::invalid_request,request);return;}
                auto operation=text(o.if_contains("operation"));auto resolved=resolve(*bundle_.snapshot,operation);
                if(!resolved||!resolved->enabled||resolved->identity.kind!=OperationKind::websocket_subscription){fail(Status::unsupported_operation,request);return;}
                const auto ref=text(o.if_contains("account_ref"));
                if((has_ref&&!valid_identifier(ref))||(resolved->identity.access==Access::private_account)!=has_ref){fail(Status::invalid_request,request);return;}
                if(!policy_->authorize(c.principal,resolved->identity,ref)){fail(Status::access_denied,request);return;}
                if(c.subscriptions.size()>=max_per_client||bundle_.ws->statistics().consumers>=max_subscriptions){fail(Status::overloaded,request);return;}
                if(std::any_of(c.subscriptions.begin(),c.subscriptions.end(),[&](const auto& item){return item.second.request_id==request;})){fail(Status::command_conflict,request);return;}
                auto raw=raw_member(msg.data,"params");if(!raw){fail(Status::invalid_request,request);return;}
                auto lease=application_->resources().acquire({0,0,1024U*1024U+raw->size()});if(!lease){fail(Status::overloaded,request);return;}
                std::shared_ptr<ex::WsBinding> binding;
                if(has_ref){auto bound=ws_binding(resolved->identity,c.principal,std::string(ref));if(!bound){fail(bound.error(),request);return;}binding=std::move(*bound);}
                auto id=trusted_ws(*bundle_.snapshot,operation)?bundle_.ws->trusted(c.principal,operation,*raw,{},std::move(binding)):
                    bundle_.ws->subscribe(c.principal,operation,*raw,std::move(binding));if(!id){fail(id.error(),request);return;}
                try{c.subscriptions.emplace(*id,Subscription{*id,std::string(request),std::string(operation),resolved->identity.catalog_revision,false,{},0,std::move(*lease),std::string(ref),has_ref?policy_:nullptr});}catch(...){(void)bundle_.ws->unsubscribe(c.principal,*id);throw;}
            }
            using ReloadResult=std::expected<std::pair<Policy,std::optional<Bundle>>,Status>;
            std::shared_ptr<const Policy> policy_;Bundle bundle_;std::shared_ptr<ex::RateLimiter> limiter_;std::filesystem::path root_,policy_path_;ServiceTransports factories_;
            std::shared_ptr<PolicySlot> policies_;std::shared_ptr<SigningClock> clock_;
            std::shared_ptr<const McpContracts> mcp_;
            std::shared_ptr<CommandJournal> journal_;std::unique_ptr<Application> application_;qxs::concurrency::Pool* private_pool_=nullptr;bool drained_=false;
            FairPrincipalOrder private_order_;
            std::shared_ptr<std::atomic<bool>> control_worker_busy_=std::make_shared<std::atomic<bool>>(false);
            std::vector<Pending> pending_;std::map<ClientKey,Client> clients_;bool stopping_=false,reloading_=false;
            std::optional<std::future<ReloadResult>> reload_;srv::Reply reload_reply_;
            const std::string boot_id_=new_boot_id();
            std::uint64_t config_revision_=1,control_revision_=1,sample_id_=0;
            std::uint64_t current_rate_=0,previous_rate_=0,completed_calls_=0,call_errors_=0,http_429_=0,unknown_replies_=0;
            std::map<std::string,std::uint64_t> call_errors_by_status_;
            std::deque<RecentError> recent_errors_;
            std::map<std::pair<std::string,std::string>,ex::Clock::time_point> error_log_due_;
            std::int64_t last_latency_us_=0;
            ex::Clock::time_point rate_window_{},quota_due_{};
            std::optional<ex::QuotaSnapshot> last_quota_;
            std::string reload_principal_;
            std::optional<Status> last_reload_;
            std::string_view maintenance_action_;
            std::map<std::string,Observation> observations_;
            std::optional<Maintenance> maintenance_;std::string recovery_cursor_;
            ex::Clock::time_point next_maintenance_=ex::Clock::now()+30s;
        };
        srv::Options server_options(){srv::Options o;o.max_connections=16;o.max_request_bytes=max_http_body;o.max_response_bytes=max_response;o.max_message_bytes=max_stream_frame;o.max_queue_bytes=16U*1024U*1024U;o.max_queue_messages=32;o.max_buffer_budget=1700ULL*1024U*1024U;o.application_timeout=65s;o.idle_timeout=90s;return o;}
    }
    int validate_policy(const std::filesystem::path& path){auto policy=Policy::load(path);if(!policy){std::cerr<<"Access policy rejected\n";return 1;}std::cout<<"Access policy OK\n";return 0;}
    int serve_with_transports(const std::filesystem::path& root,const std::filesystem::path& path,const std::filesystem::path& configured_socket,ServiceTransports factories){
        try{
            auto policy=Policy::load(path);if(!policy){std::cerr<<"Access policy rejected\n";return 1;}
            auto socket=configured_socket;if(socket.empty()){const auto* xdg=std::getenv("XDG_RUNTIME_DIR");if(!xdg||!*xdg){std::cerr<<"XDG_RUNTIME_DIR required\n";return 1;}socket=std::filesystem::path(xdg)/"quaxis-gateway/gateway.sock";}
            if(!prepare_socket_directory(socket,policy->local_group().has_value())){std::cerr<<"Socket path or owner rejected\n";return 1;}
            boost::asio::io_context io;boost::asio::signal_set signals(io,SIGINT,SIGTERM);bool stop=false;signals.async_wait([&](boost::system::error_code e,int){if(!e)stop=true;});
            auto limiter=std::make_shared<ex::RateLimiter>();auto snapshot=load_snapshot(root,{},&factories);if(!snapshot){std::cerr<<"Catalog rejected\n";return 1;}if(!factories.http||!factories.websocket)return 1;auto bundle=build(*snapshot,limiter,factories);if(!bundle){std::cerr<<"Execution initialization failed\n";return 1;}
            auto group=policy->local_group();auto remote=policy->remote();Service service(std::move(*policy),std::move(*bundle),limiter,root,path,std::move(factories));
            auto local_options=server_options();local_options.unix_path=socket.string();local_options.allowed_hosts={"localhost"};local_options.unix_recover_stale=true;
            if(group){local_options.unix_group=group->gid;local_options.unix_allowed_uids=group->uids;}
            auto local=srv::Server::listen(io.get_executor(),std::move(local_options),service.handlers(false));if(!local){std::cerr<<"Unix listener failed\n";return 1;}
            std::unique_ptr<srv::Server> tls;
            if(remote){auto key=qxs::read_secret_file(remote->key);if(!key){(void)(*local)->request_stop(srv::StopMode::abort);signals.cancel();io.run();return 1;}OPENSSL_cleanse(key->data(),key->size());
                auto options=server_options();options.address=remote->address;options.port=remote->port;options.allowed_hosts={remote->host};options.tls=srv::TlsOptions{remote->certificate,remote->key,remote->ca};auto server=srv::Server::listen(io.get_executor(),std::move(options),service.handlers(true));
                if(!server){(void)(*local)->request_stop(srv::StopMode::abort);signals.cancel();io.run();return 1;}tls=std::move(*server);}
            if(!service.ready()){(void)(*local)->request_stop(srv::StopMode::abort);if(tls)(void)tls->request_stop(srv::StopMode::abort);signals.cancel();io.run();return 1;}
            std::cout<<"{\"status\":\"OK\",\"listener_active\":true,\"ready\":true}"<<std::endl;
            bool failed=false;try{while(!stop){io.restart();io.run_for(10ms);service.tick();}}catch(...){failed=true;}
            service.stop();(void)(*local)->request_stop();if(tls)(void)tls->request_stop();signals.cancel();
            while(!(*local)->statistics().stopped||(tls&&!tls->statistics().stopped)){io.restart();io.run_for(10ms);if(!failed)try{service.tick();}catch(...){failed=true;}}
            local->reset();tls.reset();io.restart();io.run();service.drain();return failed?1:0;
        }catch(...){std::cerr<<"Gateway service failed\n";return 1;}
    }
    int serve(const std::filesystem::path& root,const std::filesystem::path& path,const std::filesystem::path& socket,Settings settings){
        auto contracts=std::make_shared<PrivateContracts>(*bitget::private_rest_contracts());
        bingx::register_private_rest(*contracts);
        bybit::register_private_rest(*contracts);
        return serve_with_transports(root,path,socket,ServiceTransports{
            [limits=settings.limits]{ex::PoolOptions pool;pool.response_bytes=response_limit(limits);pool.request_bytes=std::min(pool.request_bytes,limits.request_bytes);pool.connect_timeout=std::min(limits.connect_timeout,60000ms);pool.host_connections=static_cast<long>(std::min(limits.http_per_origin,std::size_t{4}));return ex::make_public_transport(pool);},
            []{return ex::make_ws_transport();},std::move(contracts),{},std::move(settings),bitget::private_ws_contracts(),bitget::private_ws_sessions(),bitget::trading_ws_reconciliations()});
    }

}
