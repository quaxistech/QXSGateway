#include "access/private_ws.hpp"
#include <qxs/json.hpp>
#include <thread>

namespace quaxis::gateway::access {
    namespace ex=execution;
    using namespace std::chrono_literals;
    namespace {
        Status stopped(qxs::ops::Control control){return control.stop.stop_requested()?Status::unavailable:Status::timeout;}
        void append(std::string& value,std::string_view part){value+=std::to_string(part.size());value+=':';value+=part;}
        PrivateResult failure(Status status,DeliveryState delivery=DeliveryState::not_sent){PrivateResult r;r.result.status=status;r.result.delivery=delivery;return r;}
        PrivateResult previous(CommandState state){
            auto r=failure(state==CommandState::confirmed?Status::ok:state==CommandState::rejected?Status::exchange_rejected:
                state==CommandState::not_sent?Status::unavailable:Status::unknown_outcome,
                state==CommandState::not_sent?DeliveryState::not_sent:DeliveryState::possibly_sent);
            r.command_state=state;return r;
        }
        struct ConsumerLease {
            ex::WsEngine& engine;std::string_view principal;std::uint64_t id;
            ~ConsumerLease(){(void)engine.unsubscribe(principal,id);}
        };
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
                if(*r.command_state==CommandState::unknown_outcome){
                    const bool keep=contract.retain_ack&&r.result.status==Status::ok&&r.result.delivery==DeliveryState::response_received&&r.result.payload&&r.result.payload->json_valid;
                    r.result.status=Status::unknown_outcome;if(!keep)r.result.payload.reset();
                }
            }
            if(!binding||!binding->authorized()){r.result.status=Status::access_denied;r.result.payload.reset();r.command_state.reset();}
            return r;
        };
        try{
            const auto& id=contract.identity;const bool write=id.effect!=Effect::read;
            if(!binding||!binding->authorized()||id.kind!=OperationKind::websocket_rpc||!contract.prepare||!contract.classify)
                return failure(Status::access_denied);
            if(write!=!command_id.empty()||params.empty()||params.size()>(contract.bind_request?65536U:4096U)||
                (write&&(!valid_identifier(command_id)||!contract.evidence||(!contract.reconciliation_ref&&!contract.bind_request))))return failure(Status::invalid_request);
            if(!qxs::ops::check(control))return failure(stopped(control));
            std::optional<ex::BoundWsRequest> bound;
            if(write&&contract.bind_request){
                auto result=contract.bind_request(params,*binding,command_id);if(!result)return failure(result.error());
                bound.emplace(std::move(*result));params=bound->params;binding->command_rates=bound->rates;
                if(binding->command_rates.empty())return failure(Status::config_error);
            }
            auto validated=contract.prepare(params,1,false);if(!validated)return failure(validated.error());
            if(write){
                if(!journal)return failure(Status::unavailable);
                auto ref=bound?std::expected<std::string,Status>{bound->reference}:contract.reconciliation_ref(params,command_id);if(!ref)return failure(ref.error());
                if(!valid_identifier(*ref,bound&&bound->batch?reconciliation_reference_limit:single_reference_limit))return failure(Status::config_error);
                // Exact unsigned parameters + versioned operation identity.
                // Credential generation excluded to keep idempotency stable.
                std::string canonical;append(canonical,"qxg-private-ws-v1");append(canonical,id.id);
                append(canonical,id.catalog_revision);append(canonical,std::to_string(static_cast<int>(id.effect)));
                append(canonical,params);append(canonical,*ref);
                const auto& q=binding->quota;
                CommandScope scope{binding->principal,q.exchange,contract.journal_profile.empty()?id.profile:contract.journal_profile,q.account,q.environment,std::string(command_id)};
                auto prior=journal->lookup(scope,canonical,{control.deadline,control.stop});
                if(!prior)return failure(prior.error());
                if(*prior)return finish(previous((**prior).state),(**prior).state);
                auto gate=journal->begin(scope,canonical,{control.deadline,control.stop},id.id,*ref,id.catalog_revision,q.uid,q.master_account,bound&&bound->batch?RecoveryReferenceKind::batch:RecoveryReferenceKind::single);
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
