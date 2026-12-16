#include "execution/qxs_ws_transport.hpp"
#include <qxs/websocket/client.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <mutex>
#include <condition_variable>
#include <stdexcept>
#include <thread>

namespace quaxis::gateway::execution {
    namespace {
        namespace ws=qxs::websocket;
        using namespace std::chrono_literals;
        // Явное отображение enum: не полагаемся на числовой ABI QXSLib.
        WsTransportStage stage(ws::Stage value) noexcept {
            switch(value){
            case ws::Stage::none:return WsTransportStage::none;
            case ws::Stage::dns:return WsTransportStage::dns;
            case ws::Stage::tcp:return WsTransportStage::tcp;
            // Exchange transport допускает WSS, local сюда не маршрутизируется.
            case ws::Stage::local:return WsTransportStage::none;
            case ws::Stage::tls:return WsTransportStage::tls;
            case ws::Stage::upgrade:return WsTransportStage::upgrade;
            case ws::Stage::read:return WsTransportStage::read;
            case ws::Stage::write:return WsTransportStage::write;
            case ws::Stage::close:return WsTransportStage::close;
            case ws::Stage::callback:return WsTransportStage::callback;
            }
            return WsTransportStage::none;
        }
        class QxsTransport final:public WsTransport {
            struct Mailbox {
                std::mutex mutex;std::condition_variable cv;std::vector<WsTransportEvent> events;std::size_t bytes=0;bool dirty=false;
                const std::size_t max_messages,max_bytes;bool fatal=false;
                Mailbox(std::size_t m,std::size_t b):max_messages(m),max_bytes(b){}
                void push(WsTransportEvent e)noexcept{
                    std::lock_guard lock(mutex);dirty=true;cv.notify_one();if(fatal)return;
                    if(events.size()>=max_messages||e.bytes.size()>max_bytes-bytes){fatal=true;return;}
                    try{const auto n=e.bytes.size();events.push_back(std::move(e));bytes+=n;}catch(...){fatal=true;}
                }
                WsTransportBatch drain(){std::lock_guard lock(mutex);WsTransportBatch batch;
                    batch.events.swap(events);batch.fatal=fatal;bytes=0;dirty=false;return batch;}
                void notify()noexcept{std::lock_guard lock(mutex);dirty=true;cv.notify_one();}
                void wait_for(std::chrono::milliseconds timeout){std::unique_lock lock(mutex);cv.wait_for(lock,timeout,[this]{return dirty||fatal;});}
            };
            struct Handle{std::unique_ptr<ws::Connection> connection;std::uint64_t generation=0;};
            // Lifetime: context -> guard -> Client -> handles -> worker.
            // shutdown убирает handles, закрывает client и drain, не stop().
            boost::asio::io_context io_;
            boost::asio::executor_work_guard<boost::asio::io_context::executor_type> guard_{io_.get_executor()};
            std::shared_ptr<Mailbox> mailbox_;
            std::unique_ptr<ws::Client> client_;
            std::map<std::uint64_t,Handle> handles_;
            std::thread worker_;
            bool closed_=false;
            std::optional<qxs::net::EndpointPolicy> scoped_;
        public:
            explicit QxsTransport(const WsTransportOptions& o,std::optional<qxs::net::EndpointPolicy> scoped={},qxs::net::TlsClientOptions tls={})
                :mailbox_(std::make_shared<Mailbox>(o.mailbox_messages,o.mailbox_bytes)),scoped_(std::move(scoped)){
                ws::Options options;options.max_connections=o.max_connections;options.max_dns=o.max_connections;
                options.max_message_bytes=o.max_message_bytes;options.max_queue_messages=128;options.max_queue_bytes=4U*1024U*1024U;
                options.connect_timeout=10s;options.idle_timeout=60s;options.close_timeout=5s;
                // Все reconnect attempts резервируются Gateway. Нельзя
                // разрешить скрытые попытки QXSLib, не учтённые в IP quota.
                options.max_reconnects=0;options.tls=std::move(tls);
                auto client=ws::Client::create(io_.get_executor(),options);
                if(!client)throw std::runtime_error("QXS websocket client create");
                client_=std::move(*client);
                worker_=std::thread([this]{try{io_.run();}catch(...){std::lock_guard lock(mailbox_->mutex);mailbox_->fatal=true;mailbox_->dirty=true;mailbox_->cv.notify_one();}});
            }
            ~QxsTransport()override{shutdown();}
            bool connect(std::uint64_t session,const catalog::ProtocolProfile& profile)override{
                if(profile.auth!=catalog::SessionAuth::none||profile.access!=Access::public_data||
                    (profile.environment!=Environment::live&&profile.environment!=Environment::demo))return false;
                return connect_impl(session,profile);
            }
            bool connect_authenticated(std::uint64_t session,const catalog::ProtocolProfile& profile,const WsUpgradeGrant* grant)override{
                if(profile.access!=Access::private_account||profile.auth==catalog::SessionAuth::none||
                    profile.auth==catalog::SessionAuth::unreviewed||
                    (profile.environment!=Environment::live&&profile.environment!=Environment::demo))return false;
                if((profile.auth==catalog::SessionAuth::listen_key||profile.auth==catalog::SessionAuth::oauth)&&!grant)return false;
                return connect_impl(session,profile,grant);
            }
        private:
            bool connect_impl(std::uint64_t session,const catalog::ProtocolProfile& profile,const WsUpgradeGrant* grant=nullptr){
                if(closed_||handles_.contains(session))return false;
                // Только точный доверенный origin из C++ catalog policy.
                // Не разрешаем loopback/частные IP даже при DNS rebinding.
                auto url=qxs::net::parse_url(profile.endpoint);if(!url||url->scheme()!=qxs::net::Scheme::wss)return false;
                auto policy=scoped_?qxs::Result<qxs::net::EndpointPolicy>(*scoped_):qxs::net::EndpointPolicy::trusted_origin(*url);
                if(!policy||!policy->check_url(*url))return false;
                ws::Request request;request.url=profile.endpoint;request.policy=std::move(*policy);
                if(grant){
                    if(!valid_upgrade_grant(*grant,Clock::now()))return false;
                    // Добавляем только проверенный suffix к immutable base URL.
                    // Не принимаем динамический host, redirect или URL провайдера.
                    if(!grant->suffix.empty()){
                        if(request.url.find('?')!=std::string::npos)return false;
                        if(request.url.ends_with('/')&&grant->suffix.starts_with('/'))request.url.pop_back();
                        request.url+=grant->suffix;
                    }
                    auto target=qxs::net::parse_url(request.url);
                    if(!target||!target->same_origin(*url)||!request.policy.check_url(*target))return false;
                    for(const auto& [name,value]:grant->headers)request.headers.push_back({name,value});
                }
                auto box=mailbox_;ws::Handlers handlers;
                handlers.event=[box,session](ws::Event e){
                    WsEventKind kind=WsEventKind::connecting;
                    switch(e.status){
                    case ws::Status::connecting:break;
                    case ws::Status::open:kind=WsEventKind::opened;break;
                    case ws::Status::disconnected:kind=WsEventKind::disconnected;break;
                    case ws::Status::stopped:kind=WsEventKind::stopped;break;
                    }
                    // std::error_code хранит числовой код и ссылку на category,
                    // не upstream body, URL, заголовок или close reason.
                    box->push({kind,session,e.generation,{},true,!e.error,e.http_status,
                        stage(e.stage),e.error,e.peer_close_code});
                };
                handlers.message=[box,session](std::uint64_t generation,ws::Message m){box->push({WsEventKind::message,session,generation,std::move(m.data),m.text});};
                // Выделение map node до connect: после успешного admission
                // не теряем handle из-за allocation exception.
                const auto [it,inserted]=handles_.try_emplace(session);if(!inserted)return false;
                auto connection=client_->connect(std::move(request),std::move(handlers));
                if(!connection){handles_.erase(it);return false;}it->second.connection=std::move(*connection);return true;
            }
            bool send(std::uint64_t session,std::uint64_t token,std::string bytes,Clock::time_point deadline)override{
                const auto it=handles_.find(session);if(closed_||it==handles_.end()||!it->second.generation)return false;
                const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now());
                if(remaining<=0ms)return false;
                auto end=qxs::net::Deadline::after(remaining);if(!end)return false;
                auto box=mailbox_;auto admitted=it->second.connection->send(it->second.generation,ws::Message{std::move(bytes),true},*end,
                    [box,session,token](ws::SendResult r){box->push({WsEventKind::sent,session,token,{},true,!r.error&&r.delivery==ws::Delivery::written,0,WsTransportStage::write,r.error});});
                return admitted.has_value();
            }
            void abort(std::uint64_t session)noexcept override{if(auto it=handles_.find(session);it!=handles_.end())(void)it->second.connection->abort();}
            WsTransportBatch drain()override{
                auto batch=mailbox_->drain();
                for(const auto& e:batch.events){auto it=handles_.find(e.session);if(it==handles_.end())continue;
                    if(e.kind==WsEventKind::opened)it->second.generation=e.token;
                    if(e.kind==WsEventKind::stopped)handles_.erase(it);
                }
                return batch;
            }
            void notify()noexcept override{mailbox_->notify();}
            void wait_for(std::chrono::milliseconds timeout)override{mailbox_->wait_for(timeout);}
            void shutdown()noexcept override{
                if(closed_)return;
                closed_=true;
                if(client_)client_->shutdown();
                handles_.clear();client_.reset();guard_.reset();
                if(worker_.joinable())worker_.join();
                // В случае неожиданного exception из io.run завершаем
                // queued cleanup на вызывающем потоке, не вызывая stop().
                try{if(io_.stopped())io_.restart();io_.run();}catch(...){std::terminate();}
            }
        };
    }
    namespace {
        bool valid_options(const WsTransportOptions& o){return o.max_connections>0&&o.max_connections<=64&&o.max_message_bytes>0&&o.max_message_bytes<=4U*1024U*1024U&&
            o.mailbox_messages>0&&o.mailbox_messages<=4096&&o.mailbox_bytes>=o.max_message_bytes&&o.mailbox_bytes<=32U*1024U*1024U;}
    }
    std::expected<std::unique_ptr<WsTransport>,Status> make_ws_transport(WsTransportOptions o){
        if(!valid_options(o))return std::unexpected(Status::config_error);
        try{qxs::net::TlsClientOptions tls;tls.ca_file=o.ca_file;return std::unique_ptr<WsTransport>(std::make_unique<QxsTransport>(o,std::nullopt,std::move(tls)));}
        catch(...){return std::unexpected(Status::internal_error);}
    }
    std::expected<std::unique_ptr<WsTransport>,Status> make_scoped_ws_transport(WsTransportOptions o,qxs::net::EndpointPolicy policy,qxs::net::TlsClientOptions tls){
        if(!valid_options(o))return std::unexpected(Status::config_error);
        try{return std::unique_ptr<WsTransport>(std::make_unique<QxsTransport>(o,std::move(policy),std::move(tls)));}
        catch(...){return std::unexpected(Status::internal_error);}
    }
}
