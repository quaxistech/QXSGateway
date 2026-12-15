#include "access/private_ws.hpp"
#include "core/admission.hpp"
#include <qxs/json.hpp>
#include <thread>
#include <qxs/net/url.hpp>
#include <openssl/crypto.h>

namespace quaxis::gateway::access {
    namespace ex=execution;
    using namespace std::chrono_literals;
    namespace {
        std::string_view env(Environment e){return e==Environment::live?"live":e==Environment::demo?"demo":"";}
        void append(std::string& value,std::string_view part){value+=std::to_string(part.size());value+=':';value+=part;}
        Status stopped(qxs::ops::Control control){return control.stop.stop_requested()?Status::unavailable:Status::timeout;}
        PrivateResult failure(Status status,DeliveryState delivery=DeliveryState::not_sent){PrivateResult r;r.result.status=status;r.result.delivery=delivery;return r;}
        PrivateResult previous(CommandState state){
            auto r=failure(state==CommandState::confirmed?Status::ok:state==CommandState::rejected?Status::exchange_rejected:
                state==CommandState::not_sent?Status::unavailable:Status::unknown_outcome,
                state==CommandState::not_sent?DeliveryState::not_sent:DeliveryState::possibly_sent);
            r.command_state=state;return r;
        }
        // State is used only by the single WS scheduler, not by HTTP callbacks.
        // Cancellation is also triggered when the owning binding is destroyed.
        struct LoginPoll {
            std::uint64_t token=0;
            std::stop_source stop;
            std::optional<std::future<ex::HttpResult>> time;
            ~LoginPoll(){(void)stop.request_stop();}
        };
        // Объект completion не содержит Policy или binding. Он живёт до
        // гарантированного callback transport, даже при отмене сессии.
        struct ProvisionCompletion {
            std::shared_ptr<ex::RateLimiter> limiter;
            std::shared_ptr<std::atomic<bool>> busy;
            ResourceBudget::Lease lease;
            std::uint64_t ticket=0;
            std::promise<SessionHttpReply> promise;
            ProvisionCompletion(std::shared_ptr<ex::RateLimiter> l,std::shared_ptr<std::atomic<bool>> b,ResourceBudget::Lease r)
                :limiter(std::move(l)),busy(std::move(b)),lease(std::move(r)){}
            ~ProvisionCompletion(){if(ticket)(void)limiter->complete_live(ticket);if(busy)busy->store(false,std::memory_order_release);}
        };
        struct WipeRequest {
            catalog::PreparedHttp& p;
            ~WipeRequest(){for(auto* s:{&p.query,&p.body})if(!s->empty())OPENSSL_cleanse(s->data(),s->size());
                for(auto& h:p.headers)if(!h.second.empty())OPENSSL_cleanse(h.second.data(),h.second.size());}
        };
        struct WipeSigned {
            SignedFields& fields;
            ~WipeSigned(){for(auto* s:{&fields.query,&fields.body})if(!s->empty())OPENSSL_cleanse(s->data(),s->size());
                for(auto& h:fields.headers)if(!h.second.empty())OPENSSL_cleanse(h.second.data(),h.second.size());}
        };
        std::expected<SessionHttp,Status> make_session_http(std::shared_ptr<PolicySlot> policies,
            std::shared_ptr<const Policy> admitted,catalog::MultiRevision::Ptr snapshot,
            std::shared_ptr<const PrivateWsSessionContract> contract,OperationIdentity primary,
            std::string principal,std::string ref,std::shared_ptr<const qxs::crypto::Secret> material,
            ex::QuotaContext quota,std::shared_ptr<ex::Transport> transport,
            std::shared_ptr<ex::RateLimiter> limiter,ResourceBudget* resources,std::size_t response_limit,
            std::shared_ptr<std::atomic<bool>> busy,std::vector<OperationIdentity> guards){
            if(!contract->provision_http.empty()&&(!transport||!limiter||!resources))return std::unexpected(Status::config_error);
            return SessionHttp([policies=std::move(policies),admitted=std::move(admitted),snapshot=std::move(snapshot),
                contract=std::move(contract),primary=std::move(primary),principal=std::move(principal),ref=std::move(ref),
                material=std::move(material),quota=std::move(quota),transport=std::move(transport),limiter=std::move(limiter),
                resources,response_limit=std::min(response_limit,std::size_t{65536}),busy,guards=std::move(guards)](std::string_view operation,std::string_view params,qxs::ops::Control control)
                ->std::expected<std::future<SessionHttpReply>,Status>{
                if(!qxs::ops::check(control))return std::unexpected(stopped(control));
                if(control.deadline>ex::Clock::now()+60s||params.size()>65536)return std::unexpected(Status::invalid_request);
                const auto rule=contract->provision_http.find(operation);
                if(rule==contract->provision_http.end()||!rule->second.sign)return std::unexpected(Status::unsupported_operation);
                auto resolved=snapshot->resolve(operation);if(!resolved)return std::unexpected(Status::config_error);
                const auto& id=resolved->operation->identity;
                if(id.kind!=OperationKind::rest||id.access!=Access::private_account||id.exchange!=primary.exchange||
                    id.environment!=primary.environment||id.catalog_revision!=primary.catalog_revision||
                    id.effect!=Effect::read)return std::unexpected(Status::config_error);
                // Внутренний token lifecycle не даёт разрешения на операции
                // управления торговлей/средствами; отдельный точный ACL grant
                // на lifecycle operation обязан использовать тот же ключ.
                auto auth=admitted->authorize(principal,id,ref);auto parent=admitted->authorize(principal,primary,ref);
                if(!auth||!parent||!auth->credential||!parent->credential||auth->credential->id!=parent->credential->id||
                    auth->credential->generation!=parent->credential->generation)return std::unexpected(Status::access_denied);
                auto prepared=catalog::prepare_private_http(*resolved->revision,operation,params,65536);
                if(!prepared)return std::unexpected(Status::invalid_request);
                WipeRequest wipe_request{*prepared};
                auto fields=rule->second.sign(*prepared,material->view());
                if(!fields)return std::unexpected(fields.error());
                WipeSigned wipe_fields{*fields};
                if(!valid_session_signed_fields(*prepared,*fields))return std::unexpected(Status::config_error);
                std::size_t wire_bytes=fields->query.size()+fields->body.size();
                for(const auto& [name,value]:fields->headers)wire_bytes+=name.size()+value.size();
                if(wire_bytes>65536U)return std::unexpected(Status::overloaded);
                if(busy->exchange(true,std::memory_order_acq_rel))return std::unexpected(Status::overloaded);
                // Exception-safe ownership of the one outstanding request.
                struct ResetBusy {std::shared_ptr<std::atomic<bool>> p;~ResetBusy(){if(p)p->store(false,std::memory_order_release);}} reset{busy};
                try{
                    auto lease=resources->acquire({0,1,65536U+response_limit},ResourceClass::control);
                    if(!lease)return std::unexpected(Status::overloaded);
                    auto completion=std::make_shared<ProvisionCompletion>(limiter,busy,std::move(*lease));
                    reset.p.reset();
                    auto future=completion->promise.get_future();
                    auto decision=limiter->reserve_live(quota,prepared->charges);
                    if(!decision)return std::unexpected(Status::overloaded);
                    if(!decision->admitted)return std::unexpected(Status::rate_limited);
                    completion->ticket=decision->ticket;
                    // Затираем unsigned buffers перед заменой на wire fields.
                    for(auto* str:{&prepared->query,&prepared->body})if(!str->empty())OPENSSL_cleanse(str->data(),str->size());
                    for(auto& h:prepared->headers)if(!h.second.empty())OPENSSL_cleanse(h.second.data(),h.second.size());
                    prepared->query=std::move(fields->query);prepared->body=std::move(fields->body);prepared->headers=std::move(fields->headers);
                    Status send_error=Status::access_denied;
                    auto dispatch=[&]{
                        if(!qxs::ops::check(control)){send_error=stopped(control);return false;}
                        auto sent=transport->send_control(*prepared,control.deadline,control.stop,
                            [completion,quota,response_limit](ex::WireOutcome outcome){
                                // Без автоматических повторов даже при lost response.
                                if(outcome&&(outcome->status==429U||outcome->status==418U)){
                                    const auto pause=outcome->status==418U?std::chrono::milliseconds(24h):std::chrono::milliseconds(60s);
                                    if(!completion->limiter->block_live(quota,ex::Clock::now()+pause))
                                        outcome=std::unexpected(ex::WireFailure{Status::internal_error,DeliveryState::possibly_sent});
                                }
                                if(outcome&&outcome->body.size()>response_limit)
                                    outcome=std::unexpected(ex::WireFailure{Status::overloaded,DeliveryState::response_received});
                                // Сначала завершить reservation. Future ready не
                                // означает, что предыдущая квота ещё активна.
                                if(completion->ticket){
                                    if(!completion->limiter->complete_live(completion->ticket))
                                        outcome=std::unexpected(ex::WireFailure{Status::internal_error,DeliveryState::possibly_sent});
                                    completion->ticket=0;
                                }
                                completion->busy->store(false,std::memory_order_release);
                                completion->busy.reset();
                                completion->promise.set_value(SessionHttpReply{std::move(outcome),std::move(completion->lease)});
                            });
                        if(!sent){send_error=sent.error().status;return false;}return true;
                    };
                    if(!policies->authorize_session_dispatch(*admitted,principal,primary,guards,ref,dispatch))return std::unexpected(send_error);
                    return future;
                }catch(...){return std::unexpected(Status::unavailable);}
            });
        }
        // Проверка статической регистрации. Recovery использует ту же
        // карту PrivateContracts, а не произвольное доказательство провайдера.
        const PrivateContract* session_command_contract(const catalog::MultiRevision& snapshot,
            const SessionCommandRuntime& runtime,std::string_view operation,const OperationIdentity& primary,bool allow_proof=false){
            if(!runtime.contracts)return nullptr;
            auto found=runtime.contracts->find(operation);auto resolved=snapshot.resolve(operation);
            if(found==runtime.contracts->end()||!resolved)return nullptr;
            const auto& c=found->second;const auto& id=resolved->operation->identity;
            if((!c.session_only&&(!allow_proof||id.effect!=Effect::read))||(id.effect!=Effect::credential&&id.effect!=Effect::read)||id.exchange!=primary.exchange||
                id.environment!=primary.environment||id.catalog_revision!=primary.catalog_revision||!c.matches(*resolved))return nullptr;
            if(id.effect==Effect::read)return &c;
            if(!c.reconciliation_ref||!c.evidence||!c.reconciliation||!c.reconciliation->parameters||!c.reconciliation->evidence)return nullptr;
            auto read=snapshot.resolve(c.reconciliation->read_operation);auto rc=runtime.contracts->find(c.reconciliation->read_operation);
            if(!read||rc==runtime.contracts->end()||!rc->second.matches(*read))return nullptr;
            const auto& ri=read->operation->identity;
            if(ri.effect!=Effect::read||ri.exchange!=id.exchange||ri.profile!=id.profile||ri.environment!=id.environment||ri.catalog_revision!=id.catalog_revision)return nullptr;
            return &c;
        }
        SessionCommand make_session_command(std::shared_ptr<PolicySlot> policies,std::shared_ptr<const Policy> admitted,
            std::shared_ptr<SigningClock> clock,catalog::MultiRevision::Ptr snapshot,
            std::shared_ptr<const PrivateWsSessionContract> contract,OperationIdentity primary,
            std::string principal,std::string ref,std::vector<OperationIdentity> guards,
            std::shared_ptr<ex::Transport> transport,std::shared_ptr<ex::RateLimiter> limiter,
            ResourceBudget* resources,std::size_t response_limit,SessionCommandRuntime runtime,
            std::shared_ptr<std::atomic<bool>> busy){
            return [policies=std::move(policies),admitted=std::move(admitted),clock=std::move(clock),snapshot=std::move(snapshot),
                contract=std::move(contract),primary=std::move(primary),principal=std::move(principal),ref=std::move(ref),guards=std::move(guards),
                transport=std::move(transport),limiter=std::move(limiter),resources,response_limit=std::min(response_limit,std::size_t{65536}),
                runtime=std::move(runtime),busy=std::move(busy)](std::string_view operation,std::string_view params,
                    std::string_view command_id,qxs::ops::Control control)->std::expected<std::future<SessionCommandReply>,Status>{
                if(!qxs::ops::check(control))return std::unexpected(stopped(control));
                if(params.empty()||params.size()>65536||control.deadline>ex::Clock::now()+60s)return std::unexpected(Status::invalid_request);
                if(!contract->provision_commands.contains(operation)&&contract->proof_read!=operation)return std::unexpected(Status::unsupported_operation);
                if(!runtime.workers||!runtime.refresh||!transport||!limiter||!resources)return std::unexpected(Status::unavailable);
                const auto* c=session_command_contract(*snapshot,runtime,operation,primary,contract->proof_read==operation);
                auto resolved=snapshot->resolve(operation);if(!c||!resolved)return std::unexpected(Status::config_error);
                const auto& id=resolved->operation->identity;
                if(id.effect==Effect::read?!command_id.empty():!valid_identifier(command_id))return std::unexpected(Status::invalid_request);
                if(id.effect==Effect::credential&&!runtime.journal)return std::unexpected(Status::unavailable);
                if(!policies->authorize_session_dispatch(*admitted,principal,id,guards,ref,[]{return true;}))return std::unexpected(Status::access_denied);
                // Один outstanding lifecycle operation на binding и один
                // control worker на весь демон. Никогда не ждём на WS strand.
                auto binding_slot=ControlWorkLease::acquire(busy);if(!binding_slot)return std::unexpected(Status::overloaded);
                auto control_slot=ControlWorkLease::acquire(runtime.control_worker_busy);if(!control_slot)return std::unexpected(Status::overloaded);
                auto lease=resources->acquire({0,1,65536U+response_limit},ResourceClass::control);if(!lease)return std::unexpected(Status::overloaded);
                try{
                    auto promise=std::make_shared<std::promise<SessionCommandReply>>();auto future=promise->get_future();
                    PrivateInvocation call{*resolved,admitted,principal,ref,std::string(command_id),std::string(params),guards};
                    auto submitted=runtime.workers->submit([binding_slot=std::move(*binding_slot),control_slot=std::move(*control_slot),
                        lease=std::move(*lease),promise,call=std::move(call),c,contracts=runtime.contracts,journal=runtime.journal,
                        policies,clock,limiter,transport,refresh=runtime.refresh,response_limit](qxs::ops::Control ctl)mutable->qxs::Result<void>{
                        (void)contracts;(void)binding_slot;(void)control_slot;
                        PrivateExecutor executor(*policies,*clock,*limiter,*transport,journal.get(),std::move(refresh),0,response_limit,true);
                        auto result=executor.execute(call,*c,ctl);
                        binding_slot.release();control_slot.release();
                        promise->set_value(SessionCommandReply{std::move(result),std::move(lease)});return {};
                    },control);
                    if(!submitted)return std::unexpected(Status::overloaded);
                    return future;
                }catch(...){return std::unexpected(Status::unavailable);}
            };
        }
        struct ConsumerLease {
            ex::WsEngine& engine;std::string_view principal;std::uint64_t id;
            ~ConsumerLease(){(void)engine.unsubscribe(principal,id);}
        };
    }
    std::expected<std::shared_ptr<ex::WsBinding>,Status> bind_private_ws(
        std::shared_ptr<PolicySlot> policies,std::shared_ptr<const Policy> admitted,std::shared_ptr<SigningClock> clock,
        ex::HttpEngine& http,catalog::MultiRevision::Ptr snapshot,std::shared_ptr<const PrivateWsSessionContract> contract,
        const OperationIdentity& id,std::string principal,std::string ref,std::shared_ptr<ex::Transport> transport,
        std::shared_ptr<ex::RateLimiter> limiter,ResourceBudget* resources,std::size_t response_limit,SessionCommandRuntime runtime){
        try{
            if(!policies||!admitted||!clock||!snapshot||!contract||
                bool(contract->login)!=bool(contract->classify_login)||(!contract->login&&!contract->provision)||
                id.access!=Access::private_account||id.exchange!=contract->exchange||id.profile!=contract->profile||
                id.catalog_revision!=contract->revision||id.environment!=contract->environment||env(id.environment).empty()||
                contract->provision_http.size()+contract->provision_commands.size()>8||(!contract->provision&&(!contract->provision_http.empty()||!contract->provision_commands.empty())))
                return std::unexpected(Status::config_error);
            const auto revision=snapshot->exchange(id.exchange);
            const auto* profile=revision?revision->protocols().profile(id.profile):nullptr;
            if(!profile||profile->auth!=contract->auth||profile->access!=id.access||profile->environment!=id.environment||
                ((contract->auth==catalog::SessionAuth::listen_key||contract->auth==catalog::SessionAuth::oauth)&&!contract->provision)||
                (contract->auth==catalog::SessionAuth::signed_login&&!contract->login))return std::unexpected(Status::config_error);
            if(profile->endpoint.empty()){
                auto endpoint=qxs::net::parse_url(contract->provisioned_endpoint);
                if(profile->provisioned_path.empty()||!endpoint||endpoint->scheme()!=qxs::net::Scheme::wss||
                    endpoint->target()!=profile->provisioned_path)return std::unexpected(Status::config_error);
            }else if(!contract->provisioned_endpoint.empty())return std::unexpected(Status::config_error);
            OperationIdentity tid;
            if(contract->login||contract->sign_command){
                if(contract->max_sample_age<=0ms||contract->max_sample_age>5min||contract->max_uncertainty<=0ms||contract->max_uncertainty>20s)
                    return std::unexpected(Status::config_error);
                auto time=snapshot->resolve(contract->time_operation);
                if(!time||time->operation->auth!="none")return std::unexpected(Status::config_error);
                tid=time->operation->identity;
                if(tid.kind!=OperationKind::rest||tid.access!=Access::public_data||tid.effect!=Effect::read||
                    tid.exchange!=id.exchange||tid.environment!=id.environment||tid.profile!=contract->time_profile)return std::unexpected(Status::config_error);
            }
            auto auth=admitted->authorize(principal,id,ref);
            if(!auth||!auth->account||!auth->credential||!auth->credential->material||
                !policies->still_authorized(*admitted,principal,id,ref))return std::unexpected(Status::access_denied);
            const auto& a=*auth->account;const auto& c=*auth->credential;
            auto binding=std::make_shared<ex::WsBinding>();
            binding->quota={a.exchange,std::string(env(a.environment)),"default-egress",a.uid,a.id,c.id,{},a.master};
            binding->principal=principal;binding->account_ref=ref;binding->generation=c.generation;
            binding->auth_identity=contract;binding->operation=id;
            std::vector<OperationIdentity> lifecycle;
            for(const auto& [name,rule]:contract->provision_http){
                auto op=snapshot->resolve(name);
                if(!op||!rule.sign)return std::unexpected(Status::config_error);
                const auto& li=op->operation->identity;
                if(li.kind!=OperationKind::rest||li.access!=Access::private_account||li.exchange!=id.exchange||
                    li.environment!=id.environment||li.catalog_revision!=id.catalog_revision||
                    li.effect!=Effect::read)return std::unexpected(Status::config_error);
                lifecycle.push_back(li);
            }
            for(const auto& name:contract->provision_commands){
                if(contract->provision_http.contains(name))return std::unexpected(Status::config_error);
                const auto* command=session_command_contract(*snapshot,runtime,name,id);
                auto op=snapshot->resolve(name);
                if(!command||!op)return std::unexpected(Status::config_error);
                if(!runtime.workers||!runtime.control_worker_busy||!runtime.refresh)return std::unexpected(Status::unavailable);
                lifecycle.push_back(op->operation->identity);
                if(op->operation->identity.effect==Effect::credential){
                    binding->provision_has_side_effects=true;
                    if(!runtime.journal)return std::unexpected(Status::unavailable);
                    auto recovery=snapshot->resolve(command->reconciliation->read_operation);
                    if(!recovery)return std::unexpected(Status::config_error);
                    lifecycle.push_back(recovery->operation->identity);
                }
            }
            if(!contract->proof_read.empty()){
                auto proof=snapshot->resolve(contract->proof_read);
                const auto* pc=session_command_contract(*snapshot,runtime,contract->proof_read,id,true);
                const auto permission=contract->proof_permissions.find(id.id);
                if(!proof||!pc||!pc->binding||pc->binding->read_operation!=contract->proof_read||
                    permission==contract->proof_permissions.end()||permission->second.empty()||
                    !runtime.workers||!runtime.control_worker_busy||!runtime.refresh||!transport||!limiter||!resources)
                    return std::unexpected(Status::config_error);
                lifecycle.push_back(proof->operation->identity);
                auto guards=lifecycle;guards.push_back(id);
                auto command=make_session_command(policies,admitted,clock,snapshot,contract,id,principal,ref,std::move(guards),
                    transport,limiter,resources,response_limit,runtime,std::make_shared<std::atomic<bool>>(false));
                struct ProofPoll {std::optional<std::future<SessionCommandReply>> pending;};
                auto proof_poll=std::make_shared<ProofPoll>();
                binding->preflight=[proof_poll,command=std::move(command),policies,admitted,principal,ref,id,
                    operation=contract->proof_read,claim=permission->second](ex::Clock::time_point deadline,std::stop_token stop)
                    ->std::expected<bool,Status>{
                    if(stop.stop_requested())return std::unexpected(Status::unavailable);
                    if(ex::Clock::now()>=deadline)return std::unexpected(Status::timeout);
                    if(proof_poll->pending){
                        if(proof_poll->pending->wait_for(0ms)!=std::future_status::ready)return false;
                        auto result=proof_poll->pending->get();proof_poll->pending.reset();
                        if(result.result.result.status!=Status::ok)return std::unexpected(result.result.result.status);
                    }
                    if(auto cached=policies->cached_claim(*admitted,principal,id,ref,claim)){
                        if(!*cached)return std::unexpected(Status::access_denied);
                        return true;
                    }
                    auto future=command(operation,"{}",{}, {deadline,stop});
                    if(!future){if(future.error()==Status::overloaded||future.error()==Status::rate_limited)return false;return std::unexpected(future.error());}
                    proof_poll->pending.emplace(std::move(*future));return false;
                };
            }else if(!contract->proof_permissions.empty())return std::unexpected(Status::config_error);
            binding->authorized=[policies,admitted,principal,ref,id,lifecycle]{
                return policies->authorize_session_dispatch(*admitted,principal,id,lifecycle,ref,[]{return true;});};
            binding->gate=[policies,admitted,principal,ref,id,lifecycle](const std::function<bool()>& dispatch){
                return policies->authorize_session_dispatch(*admitted,principal,id,lifecycle,ref,dispatch);};
            if(!binding->authorized())return std::unexpected(Status::access_denied);
            const auto material=c.material;
            binding->provisioned_endpoint=contract->provisioned_endpoint;
            if(contract->provision){
                // Broker выдаёт только явно зарегистрированные REST lifecycle
                // операции. Не создаёт дополнительный transport/worker pool.
                auto busy=std::make_shared<std::atomic<bool>>(false);
                auto broker=make_session_http(policies,admitted,snapshot,contract,id,principal,ref,
                    material,binding->quota,transport,limiter,resources,response_limit,busy,lifecycle);
                if(!broker)return std::unexpected(broker.error());
                auto guards=lifecycle;guards.push_back(id);
                auto command=make_session_command(policies,admitted,clock,snapshot,contract,id,principal,ref,std::move(guards),
                    std::move(transport),std::move(limiter),resources,response_limit,std::move(runtime),std::move(busy));
                auto provision=contract->provision(material,SessionProviderServices{std::move(*broker),std::move(command)});
                if(!provision||!*provision)return std::unexpected(provision?Status::config_error:provision.error());
                binding->upgrade=std::move(*provision);
            }
            auto poll=std::make_shared<LoginPoll>();
            if(contract->login)binding->login=[poll,clock,contract,material,id,tid,&http](std::uint64_t token,ex::Clock::time_point deadline)
                ->std::expected<std::optional<ex::WsLoginRequest>,Status>{
                if(ex::Clock::now()>=deadline)return std::unexpected(Status::timeout);
                if(poll->token!=token){(void)poll->stop.request_stop();poll->stop=std::stop_source{};poll->time.reset();poll->token=token;}
                if(poll->time){
                    if(poll->time->wait_for(0ms)!=std::future_status::ready)return std::optional<ex::WsLoginRequest>{};
                    auto sample=poll->time->get();poll->time.reset();
                    if(sample.status!=Status::ok||!sample.payload||!sample.payload->server_time)return std::unexpected(Status::unavailable);
                    (void)clock->publish(tid,*sample.payload->server_time);
                }
                auto estimate=clock->estimate(id,contract->time_profile,contract->max_sample_age,contract->max_uncertainty);
                if(!estimate){
                    if(estimate.error()!=Status::unavailable)return std::unexpected(estimate.error());
                    auto f=http.submit(tid.id,"{}",{"qxg.internal.clock",deadline,poll->stop.get_token(),{},true});
                    if(!f)return std::unexpected(f.error());
                    poll->time.emplace(std::move(*f));return std::optional<ex::WsLoginRequest>{};
                }
                auto login=contract->login(material->view(),*estimate,token);
                if(!login)return std::unexpected(login.error());
                return std::optional<ex::WsLoginRequest>{std::move(*login)};
            };
            binding->login_result=contract->classify_login;
            if(contract->sign_command){
                auto refresh=std::make_shared<LoginPoll>();
                binding->signing_ready=[refresh,clock,contract,id,tid,&http](std::uint64_t session,
                    ex::Clock::time_point deadline,std::stop_token stop)->std::expected<bool,Status>{
                    if(stop.stop_requested())return std::unexpected(Status::unavailable);
                    if(ex::Clock::now()>=deadline)return std::unexpected(Status::timeout);
                    if(refresh->token!=session){refresh->time.reset();refresh->token=session;}
                    if(refresh->time){
                        if(refresh->time->wait_for(0ms)!=std::future_status::ready)return false;
                        auto sample=refresh->time->get();refresh->time.reset();
                        if(sample.status==Status::overloaded||sample.status==Status::rate_limited)return false;
                        if(sample.status!=Status::ok||!sample.payload||!sample.payload->server_time)return std::unexpected(Status::unavailable);
                        (void)clock->publish(tid,*sample.payload->server_time);
                    }
                    auto estimate=clock->estimate(id,contract->time_profile,contract->max_sample_age,contract->max_uncertainty);
                    if(estimate)return true;
                    if(estimate.error()!=Status::unavailable)return std::unexpected(estimate.error());
                    auto f=http.submit(tid.id,"{}",{"qxg.internal.clock",deadline,stop,{},true});
                    if(!f){if(f.error()==Status::overloaded||f.error()==Status::rate_limited)return false;return std::unexpected(f.error());}
                    refresh->time.emplace(std::move(*f));return false;
                };
            }
            if(contract->sign_command)binding->sign=[clock,contract,material,id](const ex::WsWireCommand& command)->std::expected<std::string,Status>{
                auto estimate=clock->estimate(id,contract->time_profile,contract->max_sample_age,contract->max_uncertainty);
                if(!estimate)return std::unexpected(estimate.error());
                return contract->sign_command(id,command,material->view(),*estimate);
            };
            return binding;
        }catch(...){return std::unexpected(Status::unavailable);}
    }
    PrivateResult execute_private_ws(ex::WsEngine& engine,CommandJournal* journal,
        const ex::WsOperationContract& contract,std::shared_ptr<ex::WsBinding> binding,
        std::string_view params,std::string_view command_id,qxs::ops::Control control){
        std::optional<CommandTicket> ticket;
        bool admitted=false;
        const auto finish=[&](PrivateResult r,CommandState state){
            if(ticket){
                // New bounded DB control: record evidence even after caller
                // timeout/cancel. Failure never grants permission to resend.
                auto persisted=journal->finish(*ticket,state,{ex::Clock::now()+3s,{}});
                ticket.reset();r.command_state=persisted?*persisted:CommandState::unknown_outcome;
                if(*r.command_state==CommandState::unknown_outcome){r.result.status=Status::unknown_outcome;r.result.payload.reset();}
            }
            if(!binding||!binding->authorized()){r.result.status=Status::access_denied;r.result.payload.reset();r.command_state.reset();}
            return r;
        };
        try{
            const auto& id=contract.identity;const bool write=id.effect!=Effect::read;
            if(!binding||!binding->authorized()||id.kind!=OperationKind::websocket_rpc||!contract.prepare||!contract.classify)
                return failure(Status::access_denied);
            if(write!=!command_id.empty()||params.empty()||params.size()>4096||
                (write&&(!valid_identifier(command_id)||!contract.evidence||!contract.reconciliation_ref)))return failure(Status::invalid_request);
            if(!qxs::ops::check(control))return failure(stopped(control));
            auto validated=contract.prepare(params,1,false);if(!validated)return failure(validated.error());
            if(write){
                if(!journal)return failure(Status::unavailable);
                auto ref=contract.reconciliation_ref(params,command_id);if(!ref)return failure(ref.error());
                if(!valid_identifier(*ref))return failure(Status::config_error);
                // Exact unsigned parameters + versioned operation identity.
                // Credential generation excluded to keep idempotency stable.
                std::string canonical;append(canonical,"qxg-private-ws-v1");append(canonical,id.id);
                append(canonical,id.catalog_revision);append(canonical,std::to_string(static_cast<int>(id.effect)));
                append(canonical,params);append(canonical,*ref);
                const auto& q=binding->quota;
                CommandScope scope{binding->principal,q.exchange,id.profile,q.account,q.environment,std::string(command_id)};
                auto prior=journal->lookup(scope,canonical,{control.deadline,control.stop});
                if(!prior)return failure(prior.error());
                if(*prior)return finish(previous((**prior).state),(**prior).state);
                auto gate=journal->begin(scope,canonical,{control.deadline,control.stop},id.id,*ref,id.catalog_revision,q.uid,q.master_account);
                if(!gate)return failure(gate.error());
                if(!gate->dispatch)return finish(previous(gate->state),gate->state);
                ticket.emplace(std::move(gate->ticket));binding->write_admitted=true;
            }
            if(!qxs::ops::check(control)||!binding->authorized())return finish(failure(binding->authorized()?stopped(control):Status::access_denied),CommandState::not_sent);
            auto consumer=engine.trusted(binding->principal,id.id,params,control.deadline,binding);
            if(!consumer)return finish(failure(consumer.error()),CommandState::not_sent);
            admitted=true;ConsumerLease lease{engine,binding->principal,*consumer};
            // No replay or automatic resend. A loss after admission is
            // conservatively UNKNOWN until independent read reconciliation.
            while(true){
                // Атомарно читаем пакет и terminal-state.
                auto observed=engine.poll_rpc(binding->principal,*consumer);
                if(observed&&observed->packet&&observed->packet->raw){
                    const auto& packet=observed->packet;
                    auto r=failure(packet->status,DeliveryState::response_received);r.result.attempts=1;
                    auto payload=std::make_shared<ex::Payload>();payload->raw=*packet->raw;
                    payload->json_valid=!packet->binary&&qxs::parse_json(payload->raw).has_value();
                    payload->content_type=payload->json_valid?"application/json":"application/octet-stream";
                    r.result.payload=std::move(payload);
                    auto state=CommandState::unknown_outcome;
                    if(write){const auto proof=contract.evidence(*packet->raw,packet->binary);
                        if((proof==CommandState::confirmed&&packet->status==Status::ok)||
                           (proof==CommandState::rejected&&packet->status==Status::exchange_rejected))state=proof;}
                    return finish(std::move(r),state);
                }
                if(!observed||observed->state.terminal){
                    (void)engine.unsubscribe(binding->principal,*consumer);
                    const bool sent=binding->wire_admitted.load(std::memory_order_acquire);
                    return finish(failure(observed?observed->state.status:Status::unavailable,sent?DeliveryState::possibly_sent:DeliveryState::not_sent),
                        sent?CommandState::unknown_outcome:CommandState::not_sent);
                }
                if(!qxs::ops::check(control)||!binding->authorized()){
                    // Scheduler mutex synchronizes removal with send admission.
                    (void)engine.unsubscribe(binding->principal,*consumer);
                    const bool sent=binding->wire_admitted.load(std::memory_order_acquire);
                    return finish(failure(binding->authorized()?stopped(control):Status::access_denied,
                        sent?DeliveryState::possibly_sent:DeliveryState::not_sent),sent?CommandState::unknown_outcome:CommandState::not_sent);
                }
                std::this_thread::sleep_for(10ms);
            }
        }catch(...){return finish(failure(admitted?Status::unknown_outcome:Status::internal_error,admitted?DeliveryState::possibly_sent:DeliveryState::not_sent),
            admitted?CommandState::unknown_outcome:CommandState::not_sent);}
    }
}
