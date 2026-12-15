#include "execution/qxs_http_transport.hpp"
#include <qxs/http/client.hpp>
#include <qxs/net/error.hpp>
#include <curl/curl.h>
#include <new>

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
        public:
            QxsTransport(std::unique_ptr<http::Client> c,net::EndpointPolicy p):client_(std::move(c)),policy_(std::move(p)){}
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
                    http::Request request(p.origin+p.target(),*deadline,policy_);
                    // Public engine остаётся read-only. Private gate передаёт
                    // только подготовленный и подписанный trusted request.
                    const bool private_request=p.identity.access==Access::private_account;
                    const bool mcp_request=p.identity.kind==OperationKind::mcp&&p.identity.id=="mcp.internal"&&p.identity.exchange=="bitget"&&p.identity.profile=="uta-agent-hub"&&p.origin=="https://agent.bitget.com"&&p.path=="/mcp"&&p.query.empty()&&(p.method==catalog::Method::post||p.method==catalog::Method::delete_);
                    if(!private_request&&!mcp_request&&(p.identity.access!=Access::public_data||p.identity.effect!=Effect::read||
                        (p.method!=catalog::Method::get&&p.method!=catalog::Method::head)||!p.body.empty()||!p.content_type.empty()))
                        return std::unexpected(WireFailure{Status::unsupported_operation,DeliveryState::not_sent,{},false});
                    switch(p.method){
                    case catalog::Method::get:request.method=http::Method::get;break;
                    case catalog::Method::head:request.method=http::Method::head;break;
                    case catalog::Method::post:request.method=http::Method::post;break;
                    case catalog::Method::put:request.method=http::Method::put;break;
                    case catalog::Method::patch:request.method=http::Method::patch;break;
                    case catalog::Method::delete_:request.method=http::Method::delete_;break;
                    case catalog::Method::options:request.method=http::Method::options;break;
                    }
                    if(!p.content_type.empty()){
                        request.body=p.body;request.headers.push_back({"Content-Type",p.content_type});
                    }else if(!p.body.empty())return std::unexpected(WireFailure{Status::config_error,DeliveryState::not_sent,{},false});
                    request.headers.reserve(request.headers.size()+p.headers.size());
                    for(const auto& [n,v]:p.headers)request.headers.push_back(http::Header{n,v});
                    auto admitted=client_->async_request(std::move(request),
                        [done=std::move(completion)](http::Outcome result) mutable {
                            // Callback выполняется на Multi worker: никакого
                            // JSON parse, ожидания future или чужого I/O.
                            if(!result){done(std::unexpected(map_failure(result.error().code,result.error().delivery,result.error().curl_code)));return;}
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
            void request_stop() noexcept override {client_->request_stop();}
        private:
            std::unique_ptr<http::Client> client_;
            const net::EndpointPolicy policy_;
        };
    }
    std::expected<std::unique_ptr<Transport>,Status> make_scoped_transport(PoolOptions p,
        qxs::net::EndpointPolicy policy,qxs::net::TlsClientOptions tls) {
        if(!p.active||p.active>128||!p.request_bytes||!p.response_bytes||!p.transport_bytes||
            p.total_connections<1||p.host_connections<1||p.cached_connections<1||p.host_connections>p.total_connections||
            p.connect_timeout<=0ms||p.connect_timeout>60s)return std::unexpected(Status::config_error);
        try {
            qxs::http::Options o;
            o.max_requests=p.active;o.max_active=p.active;o.max_dns=p.active*2;
            o.max_request_body=p.request_bytes;o.max_response_body=p.response_bytes;
            o.max_admitted_bytes=p.transport_bytes;o.max_total_connections=p.total_connections;
            o.max_host_connections=p.host_connections;o.max_cached_connections=p.cached_connections;
            o.max_concurrent_streams=static_cast<long>(p.active);o.connect_timeout=p.connect_timeout;
            o.tls=std::move(tls);
            auto client=qxs::http::Client::create(std::move(o));
            if(!client)return std::unexpected(Status::config_error);
            return std::unique_ptr<Transport>(new QxsTransport(std::move(*client),std::move(policy)));
        }catch(...){return std::unexpected(Status::internal_error);}
    }
    std::expected<std::unique_ptr<Transport>,Status> make_public_transport(PoolOptions p) {
        return make_scoped_transport(p,qxs::net::EndpointPolicy::public_only(),{});
    }
}
