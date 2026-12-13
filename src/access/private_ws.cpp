#include "access/private_ws.hpp"
#include <qxs/json.hpp>
#include <thread>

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
        struct ConsumerLease {
            ex::WsEngine& engine;std::string_view principal;std::uint64_t id;
            ~ConsumerLease(){(void)engine.unsubscribe(principal,id);}
        };
    }
    std::string ws_session_key(std::string_view exchange,std::string_view profile){
        std::string out;append(out,exchange);append(out,profile);return out;
    }
    std::expected<std::shared_ptr<ex::WsBinding>,Status> bind_private_ws(
        std::shared_ptr<PolicySlot> policies,std::shared_ptr<const Policy> admitted,std::shared_ptr<SigningClock> clock,
        ex::HttpEngine& http,catalog::MultiRevision::Ptr snapshot,std::shared_ptr<const PrivateWsSessionContract> contract,
        const OperationIdentity& id,std::string principal,std::string ref){
        try{
            if(!policies||!admitted||!clock||!snapshot||!contract||!contract->login||!contract->classify_login||
                id.access!=Access::private_account||id.exchange!=contract->exchange||id.profile!=contract->profile||
                id.catalog_revision!=contract->revision||id.environment!=contract->environment||env(id.environment).empty()||
                contract->max_sample_age<=0ms||contract->max_sample_age>5min||contract->max_uncertainty<=0ms||contract->max_uncertainty>20s)
                return std::unexpected(Status::config_error);
            const auto revision=snapshot->exchange(id.exchange);
            const auto* profile=revision?revision->protocols().profile(id.profile):nullptr;
            auto time=snapshot->resolve(contract->time_operation);
            if(!profile||profile->auth!=contract->auth||!time||time->operation->auth!="none")return std::unexpected(Status::config_error);
            const auto tid=time->operation->identity;
            if(tid.kind!=OperationKind::rest||tid.access!=Access::public_data||tid.effect!=Effect::read||
                tid.exchange!=id.exchange||tid.environment!=id.environment||tid.profile!=contract->time_profile)return std::unexpected(Status::config_error);
            auto auth=admitted->authorize(principal,id,ref);
            if(!auth||!auth->account||!auth->credential||!auth->credential->material||
                !policies->still_authorized(*admitted,principal,id,ref))return std::unexpected(Status::access_denied);
            const auto& a=*auth->account;const auto& c=*auth->credential;
            auto binding=std::make_shared<ex::WsBinding>();
            binding->quota={a.exchange,std::string(env(a.environment)),"default-egress",a.uid,a.id,c.id,{},a.master};
            binding->principal=principal;binding->account_ref=ref;binding->generation=c.generation;
            binding->auth_identity=contract;binding->operation=id;
            binding->authorized=[policies,admitted,principal,ref,id]{return policies->still_authorized(*admitted,principal,id,ref);};
            binding->gate=[policies,admitted,principal,ref,id](const std::function<bool()>& dispatch){
                return policies->authorize_dispatch(*admitted,principal,id,ref,dispatch);};
            const auto material=c.material;
            auto poll=std::make_shared<LoginPoll>();
            binding->login=[poll,clock,contract,material,id,tid,&http](std::uint64_t token,ex::Clock::time_point deadline)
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
                    auto f=http.submit(tid.id,"{}",{"qxg.internal.clock",deadline,poll->stop.get_token(),{}});
                    if(!f)return std::unexpected(f.error());
                    poll->time.emplace(std::move(*f));return std::optional<ex::WsLoginRequest>{};
                }
                auto login=contract->login(material->view(),*estimate,token);
                if(!login)return std::unexpected(login.error());
                return std::optional<ex::WsLoginRequest>{std::move(*login)};
            };
            binding->login_result=contract->classify_login;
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
                if(auto packet=engine.next(binding->principal,*consumer);packet&&packet->raw){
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
                auto state=engine.state(binding->principal,*consumer);
                if(!state||state->terminal){
                    (void)engine.unsubscribe(binding->principal,*consumer);
                    const bool sent=binding->wire_admitted.load(std::memory_order_acquire);
                    return finish(failure(state?state->status:Status::unavailable,sent?DeliveryState::possibly_sent:DeliveryState::not_sent),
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
