#include "access/service.hpp"
#include "access/policy.hpp"
#include "core/request.hpp"
#include "exchanges/registry.hpp"
#include "execution/http_engine.hpp"
#include "execution/qxs_http_transport.hpp"
#include "execution/ws_engine.hpp"
#include <qxs/server/server.hpp>
#include <qxs/json.hpp>
#include <qxs/encoding.hpp>
#include <qxs/secrets.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <algorithm>
#include <array>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <future>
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
        // Включаем только операции, принятые вертикальной live-проверкой
        // этапов 4/5. Каталог или access.json не могут расширить этот список.
        const std::set<std::string,std::less<>> rest_ids{
            "bitget.uta.market.time","bitget.uta.market.instruments","bitget.uta.market.tickers",
            "binance.spot.market.time","binance.spot.market.exchange-info","binance.spot.market.price-ticker",
            "bingx.swap.market.time","bingx.swap.market.contracts","bingx.swap.market.ticker",
            "bybit.v5.market.time","bybit.v5.market.instruments","bybit.v5.market.tickers",
            "gate.v4.spot.time","gate.v4.spot.currency-pair","gate.v4.spot.tickers"};
        const std::set<std::string,std::less<>> stream_ids{"bitget.uta.ws.ticker","binance.spot.ws.book-ticker","bingx.swap.ws.depth5","bybit.spot.ws.ticker","gate.spot.ws.ticker","binance.spot.ws.time"};
        constexpr std::size_t max_pending=64,max_subscriptions=256,max_per_client=32,max_http_body=2U*1024U*1024U;
        constexpr std::size_t max_response=32U*1024U*1024U,max_stream_frame=8U*1024U*1024U;
        struct Fd{int fd=-1;~Fd(){if(fd>=0)::close(fd);}Fd()=default;Fd(const Fd&)=delete;Fd& operator=(const Fd&)=delete;};
        bool prepare_socket(const std::filesystem::path& path,Fd& lock){
            // Один процесс владеет lock до полного drain. Не удаляем чужой
            // inode, symlink или сокет, который отвечает на connect.
            if(!path.is_absolute()||path.filename().empty()||path.string().size()>=sizeof(sockaddr_un::sun_path))return false;
            const auto parent=path.parent_path();
            if(::mkdir(parent.c_str(),0700)!=0&&errno!=EEXIST)return false;
            Fd dir;dir.fd=::open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st{};
            if(dir.fd<0||::fstat(dir.fd,&st)!=0||st.st_uid!=::geteuid()||(st.st_mode&0777)!=0700)return false;
            lock.fd=::openat(dir.fd,"gateway.lock",O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
            if(lock.fd<0||::fstat(lock.fd,&st)!=0||!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_uid!=::geteuid()||(st.st_mode&0777)!=0600||::flock(lock.fd,LOCK_EX|LOCK_NB)!=0)return false;
            const auto name=path.filename().string();struct stat old{};
            if(::fstatat(dir.fd,name.c_str(),&old,AT_SYMLINK_NOFOLLOW)!=0)return errno==ENOENT;
            if(!S_ISSOCK(old.st_mode)||old.st_uid!=::geteuid()||(old.st_mode&0777)!=0600)return false;
            Fd probe;probe.fd=::socket(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);if(probe.fd<0)return false;
            sockaddr_un address{};address.sun_family=AF_UNIX;const auto s=path.string();std::memcpy(address.sun_path,s.c_str(),s.size()+1);
            if(::connect(probe.fd,reinterpret_cast<const sockaddr*>(&address),sizeof(address))==0||errno!=ECONNREFUSED)return false;
            struct stat again{};return ::fstatat(dir.fd,name.c_str(),&again,AT_SYMLINK_NOFOLLOW)==0&&again.st_dev==old.st_dev&&again.st_ino==old.st_ino&&::unlinkat(dir.fd,name.c_str(),0)==0;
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
        struct Bundle {
            catalog::MultiRevision::Ptr snapshot;
            std::unique_ptr<ex::HttpEngine> http;
            std::unique_ptr<ex::WsEngine> ws;
        };
        std::expected<catalog::MultiRevision::Ptr,Status> load_snapshot(const std::filesystem::path& root,
            const catalog::MultiRevision::Ptr& previous={}){
            auto registry=exchanges::builtin_registry();if(!registry)return std::unexpected(Status::config_error);
            catalog::MultiStore store(std::move(*registry));
            auto snapshot=previous?store.prepare_replacement(root,previous):store.initialize(root);
            if(!snapshot)return std::unexpected(Status::config_error);
            return std::move(*snapshot);
        }
        std::expected<Bundle,Status> build(catalog::MultiRevision::Ptr snapshot,const std::shared_ptr<ex::RateLimiter>& limiter,const ServiceTransports& factories){
            ex::HttpOptions ho;ho.enabled_operations=rest_ids;ho.max_response_bytes=16U*1024U*1024U;
            ex::WsOptions wo;wo.enabled_operations=stream_ids;
            auto ht=factories.http();auto wt=factories.websocket();
            if(!ht||!wt)return std::unexpected(Status::unavailable);
            auto h=ex::HttpEngine::create(snapshot,ho,limiter,std::move(*ht));auto w=ex::WsEngine::create(snapshot,wo,limiter,std::move(*wt));
            if(!h||!w)return std::unexpected(Status::config_error);
            return Bundle{std::move(snapshot),std::move(*h),std::move(*w)};
        }
        struct Resolved {OperationIdentity identity;bool enabled=false;};
        std::optional<Resolved> resolve(const catalog::MultiRevision& s,std::string_view id){
            if(auto r=s.resolve(id))return Resolved{r->operation->identity,rest_ids.contains(id)&&r->operation->auth=="none"&&r->operation->identity.effect==Effect::read&&r->operation->identity.access==Access::public_data};
            if(auto r=s.resolve_stream(id))return Resolved{r->descriptor->identity,stream_ids.contains(id)&&r->descriptor->identity.access==Access::public_data&&r->descriptor->identity.effect==Effect::read};
            if(auto r=s.resolve_rpc(id))return Resolved{r->descriptor->identity,stream_ids.contains(id)&&r->descriptor->identity.access==Access::public_data&&r->descriptor->identity.effect==Effect::read};
            return {};
        }
        struct Pending {
            srv::Reply reply;std::string principal,request_id;OperationIdentity identity;
            ex::Clock::time_point deadline;std::stop_source stop;
            std::optional<std::future<ex::HttpResult>> http;std::optional<std::uint64_t> rpc;
        };
        struct Subscription {std::uint64_t upstream;std::string request_id,operation,revision;bool confirmed=false;std::optional<StreamState> last;std::uint64_t epoch=0;};
        struct Client {srv::WebSocket ws;std::string principal;std::map<std::uint64_t,Subscription> subscriptions;};
        using ClientKey=std::pair<bool,std::uint64_t>; // id QXS уникален только внутри listener.
        class Service {
        public:
            Service(Policy p,Bundle b,std::shared_ptr<ex::RateLimiter> l,std::filesystem::path root,std::filesystem::path policy,ServiceTransports factories)
                :policy_(std::move(p)),bundle_(std::move(b)),limiter_(std::move(l)),root_(std::move(root)),policy_path_(std::move(policy)),factories_(std::move(factories)){pending_.reserve(max_pending);}
            ~Service(){stop();}
            srv::Handlers handlers(bool remote){
                srv::Handlers h;
                h.http=[this](srv::Request request,srv::Reply r){on_http(std::move(request),r);};
                h.upgrade=[this](const srv::Request& r){const auto* p=authenticate(r);return srv::UpgradeDecision{!stopping_&&!reloading_&&p&&r.method=="GET"&&r.target=="/v1/stream"&&!r.find_header("Origin"),{},403};};
                h.opened=[this,remote](srv::WebSocket ws,const srv::Request& r){const auto* p=authenticate(r);if(!p||stopping_||reloading_||clients_.size()>=64){(void)ws.close();return;}clients_.emplace(ClientKey{remote,ws.id()},Client{ws,p->id,{}});};
                h.message=[this,remote](srv::WebSocket ws,srv::Message msg){on_message({remote,ws.id()},std::move(msg));};
                h.closed=[this,remote](std::uint64_t id,srv::Failure){remove_client({remote,id});};
                return h;
            }
            void tick(){
                if(reload_&&reload_->wait_for(0ms)==std::future_status::ready){
                    auto candidate=reload_->get();reload_.reset();reloading_=false;
                    if(!candidate){reply_error(reload_reply_,candidate.error());}
                    else if(stopping_){reply_error(reload_reply_,Status::unavailable);}
                    else{
                        auto& next=candidate->first;auto& replacement=candidate->second;
                        // Смена revision разрешена только после quiesce.
                        // ACL-only reload сохраняет живые engines/pools и
                        // немедленно отзывает права на существующие consumer.
                        const auto h=bundle_.http->statistics();const auto w=bundle_.ws->statistics();
                        if(replacement&&(!pending_.empty()||h.pending||h.active||w.consumers||w.sessions)){
                            reply_error(reload_reply_,Status::overloaded);
                        }else{
                            for(auto it=pending_.begin();it!=pending_.end();){auto& p=*it;
                                if(!policy_.same_authentication(p.principal,next)||!next.authorize(p.principal,p.identity,{})){
                                    p.stop.request_stop();if(p.rpc)(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);
                                    reply(p.reply,403,base(p,Status::access_denied,DeliveryState::possibly_sent));it=pending_.erase(it);
                                }else ++it;
                            }
                            for(auto it=clients_.begin();it!=clients_.end();){auto& c=it->second;bool revoke=bool(replacement)||!policy_.same_authentication(c.principal,next);
                                for(const auto& [id,sub]:c.subscriptions){(void)id;auto op=resolve(*bundle_.snapshot,sub.operation);
                                    if(!op||!next.authorize(c.principal,op->identity,{}))revoke=true;
                                }
                                if(revoke){for(const auto& [id,sub]:c.subscriptions){(void)id;(void)bundle_.ws->unsubscribe(c.principal,sub.upstream);}(void)c.ws.close();it=clients_.erase(it);}else ++it;
                            }
                            policy_=std::move(next);if(replacement)bundle_=std::move(*replacement);
                            reply(reload_reply_,200,{{"status","OK"}});
                        }
                    }
                }
                for(auto it=pending_.begin();it!=pending_.end();){auto& p=*it;
                    if(stopping_||ex::Clock::now()>=p.deadline){p.stop.request_stop();if(p.rpc)(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);reply(p.reply,stopping_?503U:504U,base(p,stopping_?Status::unavailable:Status::timeout,DeliveryState::possibly_sent));it=pending_.erase(it);continue;}
                    if(p.http&&p.http->wait_for(0ms)==std::future_status::ready){auto result=p.http->get();deliver_http(p,result);it=pending_.erase(it);continue;}
                    if(p.rpc){auto packet=bundle_.ws->next(p.principal,*p.rpc);auto state=bundle_.ws->state(p.principal,*p.rpc);
                        if(packet){auto o=base(p,packet->status,DeliveryState::response_received);if(packet->raw)o["raw_json"]=*packet->raw;reply(p.reply,200,std::move(o));(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);it=pending_.erase(it);continue;}
                        if(!state||state->terminal){reply(p.reply,http_status(state?state->status:Status::unavailable),base(p,state?state->status:Status::unavailable,DeliveryState::possibly_sent));(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);it=pending_.erase(it);continue;}}
                    ++it;
                }
                for(auto& [key,c]:clients_){(void)key;for(auto it=c.subscriptions.begin();it!=c.subscriptions.end();){auto& sub=it->second;const auto id=std::to_string(it->first);
                    auto resolved=resolve(*bundle_.snapshot,sub.operation);auto state=bundle_.ws->state(c.principal,sub.upstream);
                    if(!resolved||!resolved->enabled||!policy_.authorize(c.principal,resolved->identity,{})||!state){(void)bundle_.ws->unsubscribe(c.principal,sub.upstream);(void)c.ws.close();it=c.subscriptions.erase(it);continue;}
                    if(state->terminal){(void)send(c,{{"type","error"},{"subscription_id",id},{"status",std::string(wire_name(state->status))},{"state",std::string(wire_name(state->state))}});(void)bundle_.ws->unsubscribe(c.principal,sub.upstream);it=c.subscriptions.erase(it);continue;}
                    if(!sub.confirmed&&(state->state==StreamState::syncing||state->state==StreamState::live)){
                        sub.confirmed=true;if(!send(c,{{"type","subscribed"},{"request_id",sub.request_id},{"subscription_id",id},{"state",std::string(wire_name(state->state))}}))break;}
                    if(!sub.last||*sub.last!=state->state||sub.epoch!=state->epoch){sub.last=state->state;sub.epoch=state->epoch;if(!send(c,{{"type","status"},{"subscription_id",id},{"epoch",state->epoch},{"state",std::string(wire_name(state->state))},{"status",std::string(wire_name(state->status))}}))break;}
                    // Ограничиваем число packets за tick. Backpressure QXS
                    // server закрывает медленного клиента, не общий upstream.
                    for(int count=0;count<4;++count){auto packet=bundle_.ws->next(c.principal,sub.upstream);if(!packet)break;if(packet->epoch!=state->epoch)continue;if(packet->raw&&!send(c,{{"type","data"},{"subscription_id",id},{"epoch",packet->epoch},{"sequence",packet->sequence},{"received_at_ms",now_ms()},{"catalog_revision",sub.revision},{"format","json"},{"payload",*packet->raw}}))break;}
                    ++it;
                }}
            }
            void stop()noexcept{if(stopping_)return;stopping_=true;for(auto& p:pending_){p.stop.request_stop();if(p.rpc)(void)bundle_.ws->unsubscribe(p.principal,*p.rpc);}for(auto& [key,c]:clients_){(void)key;for(auto& [id,s]:c.subscriptions){(void)id;(void)bundle_.ws->unsubscribe(c.principal,s.upstream);}(void)c.ws.close();}clients_.clear();bundle_.http->request_stop();}
            void drain(){if(reload_){(void)reload_->get();reload_.reset();}bundle_.http->shutdown();bundle_.ws->shutdown();}
        private:
            const Identity* authenticate(const srv::Request& r)const{
                if(r.find_header("Origin"))return nullptr; // Никакого browser IPC/CSRF.
                auto auth=r.find_header("Authorization").value_or(std::string_view{});
                if(r.peer.local&&r.peer.uid)return policy_.identify(r.peer.uid,{},auth);
                if(r.peer.tls&&!r.peer.certificate_sha256.empty()&&auth.empty())return policy_.identify({},r.peer.certificate_sha256,{});
                return nullptr;
            }
            bj::object base(const Pending& p,Status status,DeliveryState delivery){return {{"request_id",p.request_id},{"operation",p.identity.id},{"profile",p.identity.profile},{"catalog_revision",p.identity.catalog_revision},{"status",std::string(wire_name(status))},{"delivery",std::string(wire_name(delivery))},{"received_at_ms",now_ms()}};}
            void deliver_http(const Pending& p,const ex::HttpResult& result){
                if(!policy_.authorize(p.principal,p.identity,{})){reply_error(p.reply,Status::access_denied);return;}
                auto o=base(p,result.status,result.delivery);o["cached"]=result.cached;o["attempts"]=result.attempts;
                if(result.payload){const auto& data=*result.payload;o["upstream_http_status"]=data.http_status;if(data.exchange_code)o["exchange_code"]=*data.exchange_code;if(data.retry_after)o["retry_after_ms"]=data.retry_after->count();
                    bj::object headers;for(const auto& [name,value]:data.allowed_headers)headers[name]=value;o["upstream_headers"]=std::move(headers);
                    if(data.json_valid)o["raw_json"]=data.raw;else if(auto encoded=qxs::encoding::base64_encode(qxs::encoding::bytes(data.raw));encoded){o["raw_base64"]=std::move(*encoded);o["content_type"]=data.content_type;}}
                reply(p.reply,result.delivery==DeliveryState::response_received?200:http_status(result.status),std::move(o));
            }
            void on_http(srv::Request r,srv::Reply response){
                const auto* p=authenticate(r);if(!p){reply_error(response,Status::access_denied);return;}
                if(r.method=="GET"&&r.target=="/v1/health"&&r.body.empty()){reply(response,200,{{"status","OK"},{"live",!stopping_},{"ready",!stopping_&&!reloading_},{"listener_active",true}});return;}
                if(r.method=="GET"&&r.target=="/v1/status"&&r.body.empty()){
                    const auto h=bundle_.http->statistics();const auto w=bundle_.ws->statistics();bj::object rev;for(const auto* name:{"bitget","binance","bingx","bybit","gate"})rev[name]=bundle_.snapshot->exchange(name)->id();
                    reply(response,200,{{"status","OK"},{"ready",!stopping_&&!reloading_},{"catalog_revisions",std::move(rev)},{"http_pending",h.pending},{"http_active",h.active},{"http_dispatches",h.dispatches},{"http_coalesced",h.coalesced},{"ws_sessions",w.sessions},{"ws_channels",w.channels},{"ws_consumers",w.consumers},{"ws_connects",w.connects},{"ws_reconnects",w.reconnects},{"ws_overflow",w.overflow}});return;}
                if(r.method=="GET"&&r.target=="/v1/capabilities"&&r.body.empty()){
                    bj::array ops;for(const auto& g:p->grants){auto op=resolve(*bundle_.snapshot,g.operation);if(op&&op->enabled&&policy_.authorize(p->id,op->identity,g.account_ref))ops.emplace_back(g.operation);}reply(response,200,{{"status","OK"},{"operations",std::move(ops)},{"private_execution",false},{"writes_enabled",false}});return;}
                if(stopping_||reloading_){reply_error(response,Status::unavailable);return;}
                if(r.method=="POST"&&r.target=="/v1/admin/reload"&&r.body=="{}"){
                    if(!p->admin){reply_error(response,Status::access_denied);return;}
                    // Загрузка файлов/подготовка нового engine вне callback.
                    // Пока кандидат готовится, новые операции не принимаются;
                    // принятые публичные reads и subscriptions не блокируются.
                    auto old=policy_;auto snapshot=bundle_.snapshot;auto root=root_;auto path=policy_path_;auto limiter=limiter_;auto factories=factories_;
                    reload_reply_=response;reloading_=true;
                    try{reload_.emplace(std::async(std::launch::async,[old=std::move(old),snapshot=std::move(snapshot),root=std::move(root),path=std::move(path),limiter=std::move(limiter),factories=std::move(factories)]()mutable->ReloadResult{
                        auto policy=Policy::load(path);if(!policy||!old.reload_compatible(*policy))return std::unexpected(Status::config_error);
                        auto next=load_snapshot(root,snapshot);if(!next)return std::unexpected(next.error());
                        std::optional<Bundle> replacement;if(*next!=snapshot){auto b=build(*next,limiter,factories);if(!b)return std::unexpected(b.error());replacement.emplace(std::move(*b));}
                        return std::pair<Policy,std::optional<Bundle>>{std::move(*policy),std::move(replacement)};}));}
                    catch(...){reloading_=false;reply_error(response,Status::overloaded);}return;}
                if(r.method!="POST"||r.target!="/v1/call"){reply_error(response,Status::unsupported_operation);return;}
                if(pending_.size()>=max_pending||std::count_if(pending_.begin(),pending_.end(),[&](const Pending& a){return a.principal==p->id;})>=16){reply_error(response,Status::overloaded);return;}
                Limits limits;limits.request_bytes=max_http_body;auto doc=parse_call(r.body,limits);if(!doc){reply_error(response,doc.error().status);return;}
                auto resolved=resolve(*bundle_.snapshot,doc->fields.operation);if(!resolved){reply_error(response,Status::unsupported_operation);return;}
                auto auth=policy_.authorize(p->id,resolved->identity,doc->fields.account_ref.value_or(""));if(!auth){reply_error(response,auth.error());return;}
                if(!resolved->enabled||resolved->identity.access!=Access::public_data||resolved->identity.effect!=Effect::read){reply_error(response,Status::unsupported_operation);return;}
                if(doc->fields.command_id||doc->fields.account_ref||(doc->fields.max_age&&!resolved->identity.cacheable)){reply_error(response,Status::invalid_request);return;}
                auto params=raw_member(r.body,"params");if(!params){reply_error(response,Status::invalid_request);return;}
                Pending entry{response,p->id,doc->fields.request_id,resolved->identity,ex::Clock::now()+doc->fields.timeout.value_or(limits.total_timeout),{}, {}, {}};
                if(resolved->identity.kind==OperationKind::rest){auto f=bundle_.http->submit(doc->fields.operation,*params,{entry.principal,entry.deadline,entry.stop.get_token(),doc->fields.max_age});if(!f){reply_error(response,f.error());return;}entry.http.emplace(std::move(*f));}
                else if(resolved->identity.kind==OperationKind::websocket_rpc){auto id=bundle_.ws->rpc(entry.principal,doc->fields.operation,*params,entry.deadline);if(!id){reply_error(response,id.error());return;}entry.rpc=*id;}
                else{reply_error(response,Status::unsupported_operation);return;}pending_.push_back(std::move(entry));
            }
            bool send(Client& c,bj::object obj){auto payload=bj::serialize(obj);if(payload.size()>max_stream_frame){(void)c.ws.close();return false;}auto ws=c.ws;auto result=ws.send({srv::MessageKind::text,std::move(payload)},[ws](srv::SendResult r){if(r.error)(void)ws.close();});if(!result)(void)ws.close();return result.has_value();}
            void remove_client(ClientKey key){auto it=clients_.find(key);if(it==clients_.end())return;for(const auto& [id,s]:it->second.subscriptions){(void)id;(void)bundle_.ws->unsubscribe(it->second.principal,s.upstream);}clients_.erase(it);}
            void on_message(ClientKey key,srv::Message msg){
                auto found=clients_.find(key);if(found==clients_.end())return;auto& c=found->second;
                auto fail=[&](Status s,std::string_view request={}){(void)send(c,{{"type","error"},{"request_id",std::string(request)},{"status",std::string(wire_name(s))}});};
                if(stopping_||reloading_||!policy_.principal(c.principal)){fail(Status::unavailable);return;}
                if(msg.kind!=srv::MessageKind::text||msg.data.size()>max_http_body){fail(Status::invalid_request);return;}
                auto v=qxs::parse_json(msg.data);if(!v||!v->is_object()){fail(Status::invalid_request);return;}const auto& o=v->as_object();auto type=text(o.if_contains("type")),request=text(o.if_contains("request_id"));if(!valid_identifier(request)){fail(Status::invalid_request);return;}
                if(type=="ping"&&o.size()==2){(void)send(c,{{"type","pong"},{"request_id",std::string(request)}});return;}
                if(type=="unsubscribe"&&o.size()==3){auto id=text(o.if_contains("subscription_id"));auto it=std::find_if(c.subscriptions.begin(),c.subscriptions.end(),[&](const auto& x){return std::to_string(x.first)==id;});if(it==c.subscriptions.end()){fail(Status::invalid_request,request);return;}(void)bundle_.ws->unsubscribe(c.principal,it->second.upstream);c.subscriptions.erase(it);(void)send(c,{{"type","unsubscribed"},{"request_id",std::string(request)},{"subscription_id",std::string(id)}});return;}
                if(type!="subscribe"||o.size()!=4||!o.if_contains("params")||!o.at("params").is_object()){fail(Status::invalid_request,request);return;}
                auto operation=text(o.if_contains("operation"));auto resolved=resolve(*bundle_.snapshot,operation);
                if(!resolved||!resolved->enabled||resolved->identity.kind!=OperationKind::websocket_subscription){fail(Status::unsupported_operation,request);return;}
                if(!policy_.authorize(c.principal,resolved->identity,{})){fail(Status::access_denied,request);return;}
                if(c.subscriptions.size()>=max_per_client||bundle_.ws->statistics().consumers>=max_subscriptions){fail(Status::overloaded,request);return;}
                if(std::any_of(c.subscriptions.begin(),c.subscriptions.end(),[&](const auto& item){return item.second.request_id==request;})){fail(Status::command_conflict,request);return;}
                auto raw=raw_member(msg.data,"params");if(!raw){fail(Status::invalid_request,request);return;}auto id=bundle_.ws->subscribe(c.principal,operation,*raw);if(!id){fail(id.error(),request);return;}
                try{c.subscriptions.emplace(*id,Subscription{*id,std::string(request),std::string(operation),resolved->identity.catalog_revision,false,{},0});}catch(...){(void)bundle_.ws->unsubscribe(c.principal,*id);throw;}
            }
            using ReloadResult=std::expected<std::pair<Policy,std::optional<Bundle>>,Status>;
            Policy policy_;Bundle bundle_;std::shared_ptr<ex::RateLimiter> limiter_;std::filesystem::path root_,policy_path_;ServiceTransports factories_;
            std::vector<Pending> pending_;std::map<ClientKey,Client> clients_;bool stopping_=false,reloading_=false;
            std::optional<std::future<ReloadResult>> reload_;srv::Reply reload_reply_;
        };
        srv::Options server_options(){srv::Options o;o.max_connections=16;o.max_request_bytes=max_http_body;o.max_response_bytes=max_response;o.max_message_bytes=max_stream_frame;o.max_queue_bytes=16U*1024U*1024U;o.max_queue_messages=32;o.max_buffer_budget=1700ULL*1024U*1024U;o.application_timeout=65s;o.idle_timeout=90s;return o;}
    }
    int validate_policy(const std::filesystem::path& path){auto policy=Policy::load(path);if(!policy){std::cerr<<"Access policy rejected\n";return 1;}std::cout<<"Access policy OK\n";return 0;}
    int serve_with_transports(const std::filesystem::path& root,const std::filesystem::path& path,const std::filesystem::path& configured_socket,ServiceTransports factories){
        try{
            auto policy=Policy::load(path);if(!policy){std::cerr<<"Access policy rejected\n";return 1;}
            auto socket=configured_socket;if(socket.empty()){const auto* xdg=std::getenv("XDG_RUNTIME_DIR");if(!xdg||!*xdg){std::cerr<<"XDG_RUNTIME_DIR required\n";return 1;}socket=std::filesystem::path(xdg)/"quaxis-gateway/gateway.sock";}
            Fd lock;if(!prepare_socket(socket,lock)){std::cerr<<"Socket path or owner rejected\n";return 1;}
            boost::asio::io_context io;boost::asio::signal_set signals(io,SIGINT,SIGTERM);bool stop=false;signals.async_wait([&](boost::system::error_code e,int){if(!e)stop=true;});
            auto limiter=std::make_shared<ex::RateLimiter>();auto snapshot=load_snapshot(root);if(!snapshot){std::cerr<<"Catalog rejected\n";return 1;}if(!factories.http||!factories.websocket)return 1;auto bundle=build(*snapshot,limiter,factories);if(!bundle){std::cerr<<"Execution initialization failed\n";return 1;}
            auto remote=policy->remote();Service service(std::move(*policy),std::move(*bundle),limiter,root,path,std::move(factories));
            auto local_options=server_options();local_options.unix_path=socket.string();local_options.allowed_hosts={"gateway.local"};auto local=srv::Server::listen(io.get_executor(),std::move(local_options),service.handlers(false));if(!local){std::cerr<<"Unix listener failed\n";return 1;}
            std::unique_ptr<srv::Server> tls;
            if(remote){auto key=qxs::read_secret_file(remote->key);if(!key){(void)(*local)->request_stop(srv::StopMode::abort);signals.cancel();io.run();return 1;}OPENSSL_cleanse(key->data(),key->size());
                auto options=server_options();options.address=remote->address;options.port=remote->port;options.allowed_hosts={remote->host};options.tls=srv::TlsOptions{remote->certificate,remote->key,remote->ca};auto server=srv::Server::listen(io.get_executor(),std::move(options),service.handlers(true));
                if(!server){(void)(*local)->request_stop(srv::StopMode::abort);signals.cancel();io.run();return 1;}tls=std::move(*server);}
            std::cout<<"{\"status\":\"OK\",\"listener_active\":true,\"ready\":true}"<<std::endl;
            bool failed=false;try{while(!stop){io.restart();io.run_for(10ms);service.tick();}}catch(...){failed=true;}
            service.stop();(void)(*local)->request_stop();if(tls)(void)tls->request_stop();signals.cancel();
            while(!(*local)->statistics().stopped||(tls&&!tls->statistics().stopped)){io.restart();io.run_for(10ms);if(!failed)try{service.tick();}catch(...){failed=true;}}
            local->reset();tls.reset();io.restart();io.run();service.drain();return failed?1:0;
        }catch(...){std::cerr<<"Gateway service failed\n";return 1;}
    }
    int serve(const std::filesystem::path& root,const std::filesystem::path& path,const std::filesystem::path& socket){
        return serve_with_transports(root,path,socket,ServiceTransports{
            []{ex::PoolOptions pool;pool.response_bytes=16U*1024U*1024U;return ex::make_public_transport(pool);},
            []{return ex::make_ws_transport();}});
    }

}
