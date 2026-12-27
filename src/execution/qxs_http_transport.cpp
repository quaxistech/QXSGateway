#include "execution/qxs_http_transport.hpp"
#include <qxs/http/client.hpp>
#include <qxs/net/error.hpp>
#include <qxs/net/url.hpp>
#include <curl/curl.h>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <new>
#include <thread>

namespace quaxis::gateway::execution {
    namespace {
        using namespace std::chrono_literals;
        using namespace qxs;
        WireFailure map_failure(std::error_code e, http::Delivery delivery,
            std::optional<int> curl={}) noexcept {
            WireFailure f{Status::network_error,delivery==http::Delivery::not_sent?
                DeliveryState::not_sent:DeliveryState::possibly_sent,e,false};
            if(e==std::errc::operation_canceled||e==http::Errc::client_closed)f.status=Status::unavailable;
            else if(e==std::errc::timed_out){f.status=Status::timeout;f.transient=true;}
            else if(e==std::errc::no_buffer_space||e==std::errc::not_enough_memory||
                e==http::Errc::request_limit||e==http::Errc::response_body_limit||e==http::Errc::response_header_limit)
                f.status=Status::overloaded;
            else if(e==net::Errc::tls_setup_failed||e==net::Errc::tls_peer_unverified)f.status=Status::tls_error;
            else if(e==net::Errc::invalid_url||e==net::Errc::unsupported_scheme||e==net::Errc::origin_denied||
                e==net::Errc::address_denied||e==http::Errc::peer_denied||e==http::Errc::invalid_header||e==http::Errc::invalid_request)
                f.status=Status::config_error;
            else if(e==net::Errc::invalid_resolution||e==net::Errc::too_many_endpoints)f.status=Status::dns_error;
            else if(e==http::Errc::malformed_response||e==http::Errc::redirect_denied||e==http::Errc::redirect_loop||
                e==http::Errc::redirect_limit||e==http::Errc::replay_denied)f.status=Status::protocol_error;
            else if(curl){
                switch(static_cast<CURLcode>(*curl)){
                case CURLE_COULDNT_RESOLVE_HOST:case CURLE_COULDNT_RESOLVE_PROXY:f.status=Status::dns_error;f.transient=true;break;
                case CURLE_SSL_CONNECT_ERROR:case CURLE_PEER_FAILED_VERIFICATION:case CURLE_SSL_CERTPROBLEM:
                case CURLE_SSL_CACERT_BADFILE:case CURLE_SSL_CIPHER:f.status=Status::tls_error;break;
                case CURLE_OPERATION_TIMEDOUT:f.status=Status::timeout;f.transient=true;break;
                case CURLE_COULDNT_CONNECT:case CURLE_RECV_ERROR:case CURLE_SEND_ERROR:case CURLE_GOT_NOTHING:
                case CURLE_PARTIAL_FILE:f.transient=true;break;
                default:break;
                }
            }
            return f;
        }
        class QxsTransport final:public Transport {
            struct Admission {
                QxsTransport* owner=nullptr;
                std::size_t bytes=0;
                Admission(QxsTransport* o,std::size_t b):owner(o),bytes(b){}
                ~Admission(){release();}
                Admission(const Admission&)=delete;
                Admission& operator=(const Admission&)=delete;
                void release()noexcept{
                    if(!owner)return;
                    auto* o=owner;owner=nullptr;
                    std::lock_guard lock(o->mutex_);
                    --o->in_flight_;
                    o->admitted_bytes_-=bytes;
                }
            };
        public:
            QxsTransport(std::shared_ptr<http::Client> c,net::EndpointPolicy p,http::Options bybit_options,
                std::size_t max_active,std::size_t max_transport_bytes,std::size_t response_reserve)
                :client_(std::move(c)),policy_(std::move(p)),bybit_options_(std::move(bybit_options)),
                 max_active_(max_active),max_transport_bytes_(max_transport_bytes),response_reserve_(response_reserve),
                 reaper_([this]{reap_loop();}){}
            ~QxsTransport()override{
                request_stop();
                std::shared_ptr<http::Client> active_bybit;
                {
                    std::lock_guard lock(mutex_);
                    active_bybit=std::move(bybit_);
                }
                {
                    std::lock_guard rlock(reaper_mutex_);
                    reaper_stop_=true;
                }
                reaper_cv_.notify_one();
                if(reaper_.joinable())reaper_.join();
                if(active_bybit)(void)active_bybit->shutdown();
                (void)client_->shutdown();
            }
            std::expected<void,WireFailure> send(const catalog::PreparedHttp& p,Clock::time_point end,
                std::stop_token stop,Completion completion) override {
                try {
                    const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(end-Clock::now());
                    if(remaining<=0ms)return std::unexpected(WireFailure{Status::timeout,DeliveryState::not_sent,{},false});
                    auto deadline=net::Deadline::after(remaining);
                    if(!deadline)return std::unexpected(map_failure(deadline.error(),http::Delivery::not_sent));
                    // PreparedHttp поступает из доверенного catalog compiler.
                    // QXS дополнительно проверяет URL, DNS IP, фактического
                    // peer и TLS identity; redirect и decompress выключены.
                    // Public engine остаётся read-only. Private gate передаёт
                    // только подготовленный и подписанный trusted request.
                    const bool private_request=p.identity.access==Access::private_account;
                    const bool mcp_request=p.identity.kind==OperationKind::mcp&&p.identity.id=="mcp.internal"&&p.identity.exchange=="bitget"&&p.identity.profile=="uta-agent-hub"&&p.origin=="https://agent.bitget.com"&&p.path=="/mcp"&&p.query.empty()&&(p.method==catalog::Method::post||p.method==catalog::Method::delete_);
                    if(!private_request&&!mcp_request&&(p.identity.access!=Access::public_data||p.identity.effect!=Effect::read||
                        (p.method!=catalog::Method::get&&p.method!=catalog::Method::head)||!p.body.empty()||!p.content_type.empty()))
                        return std::unexpected(WireFailure{Status::unsupported_operation,DeliveryState::not_sent,{},false});
                    if(p.content_type.empty()&&!p.body.empty())
                        return std::unexpected(WireFailure{Status::config_error,DeliveryState::not_sent,{},false});
                    http::Request request(p.origin+p.target(),*deadline,policy_);
                    if(!p.content_type.empty()){
                        std::optional<std::string> body(std::in_place,p.body);
                        request.body.swap(body);
                        request.headers.push_back({"Content-Type",p.content_type});
                    }
                    switch(p.method){
                    case catalog::Method::get:request.method=http::Method::get;break;
                    case catalog::Method::head:request.method=http::Method::head;break;
                    case catalog::Method::post:request.method=http::Method::post;break;
                    case catalog::Method::put:request.method=http::Method::put;break;
                    case catalog::Method::patch:request.method=http::Method::patch;break;
                    case catalog::Method::delete_:request.method=http::Method::delete_;break;
                    case catalog::Method::options:request.method=http::Method::options;break;
                    }
                    request.headers.reserve(request.headers.size()+p.headers.size());
                    for(const auto& [n,v]:p.headers)request.headers.push_back(http::Header{n,v});
                    // Shared admission budget across client_ and bybit_ so total
                    // active requests and bytes never exceed PoolOptions.
                    const std::size_t body_bytes=request.body?request.body->capacity():0;
                    if(body_bytes>max_transport_bytes_-response_reserve_)
                        return std::unexpected(WireFailure{Status::overloaded,DeliveryState::not_sent,{},false});
                    const std::size_t reserve=body_bytes+response_reserve_;
                    // The Bybit ban boundary is a separate Multi cache, shared
                    // by public and signed requests, never per credential.
                    const bool isolated=p.identity.exchange=="bybit";
                    std::shared_ptr<Admission> slot;
                    bool need_bybit=false;
                    {
                        std::lock_guard lock(mutex_);
                        if(stopping_)return std::unexpected(WireFailure{Status::unavailable});
                        if(isolated&&Clock::now()<blocked_until_)
                            return std::unexpected(WireFailure{Status::rate_limited});
                        if(isolated&&(creating_bybit_||retiring_bybit_))
                            return std::unexpected(WireFailure{Status::unavailable,DeliveryState::not_sent,{},true});
                        if(in_flight_>=max_active_||reserve>max_transport_bytes_-admitted_bytes_)
                            return std::unexpected(WireFailure{Status::overloaded,DeliveryState::not_sent,{},false});
                        slot=std::make_shared<Admission>(this,reserve);
                        ++in_flight_;
                        admitted_bytes_+=reserve;
                        need_bybit=isolated&&(!bybit_||blocked_until_!=Clock::time_point{});
                        if(need_bybit)creating_bybit_=true;
                    }
                    if(need_bybit){
                        struct CreatingGuard {
                            QxsTransport* self;
                            bool active=true;
                            ~CreatingGuard(){finish();}
                            void finish()noexcept{
                                if(!active)return;
                                active=false;
                                std::lock_guard lock(self->mutex_);
                                self->creating_bybit_=false;
                            }
                        } creating{this};
                        // Single-flight create outside mutex_ so DNS/TLS init never blocks
                        // stop requests, callbacks, or other exchanges.
                        auto next=http::Client::create(bybit_options_);
                        if(!next)return std::unexpected(WireFailure{Status::unavailable});
                        std::shared_ptr<http::Client> discard;
                        {
                            std::lock_guard lock(mutex_);
                            if(stopping_||Clock::now()<blocked_until_||retiring_bybit_||bybit_){
                                discard=std::move(*next);
                            }else{
                                bybit_=std::move(*next);
                                blocked_until_={};
                            }
                            creating_bybit_=false;
                            creating.active=false;
                        }
                        if(discard)(void)discard->shutdown();
                    }
                    std::shared_ptr<http::Client> target;
                    {
                        std::lock_guard lock(mutex_);
                        if(stopping_)return std::unexpected(WireFailure{Status::unavailable});
                        if(isolated){
                            if(Clock::now()<blocked_until_)return std::unexpected(WireFailure{Status::rate_limited});
                            if(!bybit_)return std::unexpected(WireFailure{Status::unavailable});
                            target=bybit_;
                        }else{
                            target=client_;
                        }
                    }
                    // Call async_request without holding mutex_ so inline
                    // completion (e.g. origin_denied) cannot self-deadlock
                    // on Admission::release() or quarantine bookkeeping.
                    auto* raw_client=target.get();
                    auto admitted=target->async_request(std::move(request),
                        [this,raw_client,isolated,slot=std::move(slot),done=std::move(completion)](http::Outcome result) mutable {
                            const bool response_limit=!result&&(result.error().code==http::Errc::response_body_limit||
                                result.error().code==http::Errc::response_header_limit);
                            const std::optional<int> limit_status=response_limit?result.error().http_status:std::nullopt;
                            const bool unknown_limit_status=response_limit&&!limit_status;
                            const bool bybit_403=(result&&result->status==403)||(limit_status&&*limit_status==403);
                            if(isolated&&(unknown_limit_status||bybit_403)){
                                std::shared_ptr<http::Client> old;
                                {
                                    std::lock_guard guard(mutex_);
                                    if(raw_client==bybit_.get()){
                                        blocked_until_=std::max(blocked_until_,Clock::now()+10min);
                                        old=std::move(bybit_);
                                        if(old)retiring_bybit_=true;
                                    }
                                }
                                if(old)retire_bybit(std::move(old));
                            }
                            // Release shared budget before invoking caller completion.
                            slot->release();
                            // Callback выполняется на Multi worker: никакого
                            // JSON parse, ожидания future или чужого I/O.
                            if(!result){
                                auto failure=map_failure(result.error().code,result.error().delivery,result.error().curl_code);
                                failure.response_limit=response_limit;
                                if(limit_status&&*limit_status>=100&&*limit_status<=599)
                                    failure.http_status=static_cast<unsigned>(*limit_status);
                                done(std::unexpected(failure));return;
                            }
                            WireResponse wire;
                            try {
                                if(result->status<100||result->status>599){done(std::unexpected(WireFailure{Status::protocol_error,DeliveryState::response_received,{},false}));return;}
                                wire.status=static_cast<unsigned>(result->status);wire.body=std::move(result->body);
                                wire.new_connections=result->transfer.new_connections;
                                if(!result->blocks.empty()){
                                    auto& headers=result->blocks.back().fields;
                                    wire.headers.reserve(headers.size());
                                    for(auto& h:headers)wire.headers.emplace_back(std::move(h.name),std::move(h.value));
                                }
                            }catch(const std::bad_alloc&){done(std::unexpected(WireFailure{Status::overloaded,DeliveryState::response_received,{},false}));return;}
                            done(std::move(wire));
                        },stop);
                    if(!admitted)return std::unexpected(map_failure(admitted.error(),http::Delivery::not_sent));
                    return {};
                }catch(const std::bad_alloc&){return std::unexpected(WireFailure{Status::overloaded,DeliveryState::not_sent,{},false});}
            }
            void quarantine_exchange(std::string_view exchange,Clock::time_point until) noexcept override {
                if(exchange!="bybit")return;
                std::shared_ptr<http::Client> old;
                {
                    std::lock_guard lock(mutex_);
                    if(until<=Clock::now())return;
                    blocked_until_=std::max(blocked_until_,until);
                    old=std::move(bybit_);
                    if(old)retiring_bybit_=true;
                }
                if(old)retire_bybit(std::move(old));
            }
            void request_stop() noexcept override {
                std::lock_guard lock(mutex_);
                stopping_=true;
                client_->request_stop();
                if(bybit_)bybit_->request_stop();
            }
        private:
            // Zero-allocation single slot: retiring_bybit_ prevents creating a
            // replacement until reap_loop() finishes shutdown() and clears it.
            void retire_bybit(std::shared_ptr<http::Client> old) noexcept {
                if(!old)return;
                old->request_stop();
                {
                    std::lock_guard rlock(reaper_mutex_);
                    pending_bybit_retire_=std::move(old);
                }
                reaper_cv_.notify_one();
            }
            void reap_loop() noexcept {
                for(;;){
                    std::shared_ptr<http::Client> old;
                    {
                        std::unique_lock rlock(reaper_mutex_);
                        reaper_cv_.wait(rlock,[this]{return reaper_stop_||pending_bybit_retire_;});
                        if(!pending_bybit_retire_){
                            if(reaper_stop_)return;
                            continue;
                        }
                        old=std::move(pending_bybit_retire_);
                    }
                    (void)old->shutdown();
                    old.reset();
                    {
                        std::lock_guard lock(mutex_);
                        retiring_bybit_=false;
                    }
                }
            }
            std::shared_ptr<http::Client> client_;
            const net::EndpointPolicy policy_;
            const http::Options bybit_options_;
            const std::size_t max_active_;
            const std::size_t max_transport_bytes_;
            const std::size_t response_reserve_;
            std::mutex mutex_;
            bool creating_bybit_=false;
            bool retiring_bybit_=false;
            bool stopping_=false;
            std::size_t in_flight_=0;
            std::size_t admitted_bytes_=0;
            Clock::time_point blocked_until_{};
            std::shared_ptr<http::Client> bybit_;
            std::mutex reaper_mutex_;
            std::condition_variable reaper_cv_;
            bool reaper_stop_=false;
            std::shared_ptr<http::Client> pending_bybit_retire_;
            std::jthread reaper_;
        };
    }
    std::expected<std::unique_ptr<Transport>,Status> make_scoped_transport(PoolOptions p,
        qxs::net::EndpointPolicy policy,qxs::net::TlsClientOptions tls) {
        if(!p.active||p.active>128||!p.request_bytes||!p.response_bytes||!p.transport_bytes||
            p.total_connections<2||p.host_connections<1||p.cached_connections<2||p.host_connections>p.total_connections||
            p.connect_timeout<=0ms||p.connect_timeout>60s)return std::unexpected(Status::config_error);
        try {
            qxs::http::Options o;
            o.max_requests=p.active;o.max_active=p.active;o.max_dns=p.active*2;
            // Preserve status and Retry-After for small overruns. The inspector
            // still enforces the application cap. QXS charges the full reserve.
            constexpr std::size_t hard_limit=64U*1024U*1024U;
            if(p.response_bytes>hard_limit)return std::unexpected(Status::config_error);
            o.max_request_body=p.request_bytes;
            o.max_response_body=std::min(hard_limit,p.response_bytes+64U*1024U);
            const std::size_t qxs_overhead=(5U+4U)*qxs::net::max_url_bytes+
                o.max_response_lines*sizeof(qxs::http::HeaderBlock)+
                2U*o.max_request_header_bytes+o.max_request_headers*(sizeof(qxs::http::Header)+30U);
            const std::size_t response_reserve=o.max_response_body+o.max_response_header_bytes+qxs_overhead;
            constexpr std::size_t max_transport_cap=1024U*1024U*1024U;
            if(p.transport_bytes>max_transport_cap||p.transport_bytes<response_reserve)
                return std::unexpected(Status::config_error);
            o.max_admitted_bytes=p.transport_bytes;
            o.max_concurrent_streams=static_cast<long>(p.active);o.connect_timeout=p.connect_timeout;
            o.tls=std::move(tls);
            // Partition connection limits strictly so general + bybit <= PoolOptions.
            const long bybit_total=std::max<long>(1,std::min(p.host_connections,p.total_connections/2));
            const long general_total=p.total_connections-bybit_total;
            const long bybit_cached=std::max<long>(1,std::min(bybit_total,p.cached_connections/2));
            const long general_cached=p.cached_connections-bybit_cached;
            auto general_opts=o;
            general_opts.max_total_connections=general_total;
            general_opts.max_host_connections=std::min(p.host_connections,general_total);
            general_opts.max_cached_connections=general_cached;
            auto bybit_opts=o;
            bybit_opts.max_total_connections=bybit_total;
            bybit_opts.max_host_connections=std::min(p.host_connections,bybit_total);
            bybit_opts.max_cached_connections=bybit_cached;
            auto client=qxs::http::Client::create(general_opts);
            if(!client)return std::unexpected(Status::config_error);
            return std::unique_ptr<Transport>(new QxsTransport(std::move(*client),std::move(policy),std::move(bybit_opts),
                p.active,p.transport_bytes,response_reserve));
        }catch(...){return std::unexpected(Status::internal_error);}
    }
    std::expected<std::unique_ptr<Transport>,Status> make_public_transport(PoolOptions p) {
        return make_scoped_transport(p,qxs::net::EndpointPolicy::public_only(),{});
    }
}
