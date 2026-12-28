#include "access/private_execution.hpp"
#include <algorithm>
#include <future>
#include <condition_variable>
#include <random>
#include <limits>
#include <set>
#include <openssl/crypto.h>

namespace quaxis::gateway::access {
    namespace {
        namespace ex=execution;namespace cat=catalog;
        using namespace std::chrono_literals;
        using Wall=std::chrono::system_clock;
        constexpr std::size_t max_wire=2U*1024U*1024U;
        std::string_view env(Environment e){return e==Environment::live?"live":e==Environment::demo?"demo":"";}
        bool same_binding(const Authorization& a,const Authorization& b){
            if(!a.account||!b.account||!a.credential||!b.credential||!a.master||!b.master||
                a.master->uid!=b.master->uid)return false;
            const auto& x=*a.account;const auto& y=*b.account;
            return x.id==y.id&&x.uid==y.uid&&x.master==y.master&&x.exchange==y.exchange&&x.profile==y.profile&&x.environment==y.environment&&
                a.credential->id==b.credential->id&&a.credential->generation==b.credential->generation&&a.credential->material&&b.credential->material&&
                qxs::crypto::constant_time_equal(a.credential->material->view(),b.credential->material->view());
        }
        bool same_access(const Policy& old,const Policy& next,std::string_view principal,const OperationIdentity& identity,std::string_view ref){
            if(!old.same_authentication(principal,next))return false;
            auto a=old.authorize(principal,identity,ref);auto b=next.authorize(principal,identity,ref);
            if(!a||!b||!a->grant||!b->grant||*a->grant!=*b->grant)return false;
            if(identity.access==Access::public_data&&identity.effect==Effect::read&&ref.empty())return true;
            return same_binding(*a,*b);
        }
        bool same_invocation(const Policy& old,const Policy& next,const PrivateInvocation& call,const OperationIdentity& id){
            if(!same_access(old,next,call.principal,id,call.account_ref))return false;
            if(call.session_guards.empty())return true;
            auto a=old.authorize(call.principal,id,call.account_ref);if(!a)return false;
            for(const auto& guard:call.session_guards){
                auto b=old.authorize(call.principal,guard,call.account_ref);
                if(!b||!same_binding(*a,*b)||!same_access(old,next,call.principal,guard,call.account_ref))return false;
            }
            return true;
        }
        void append(std::string& out,std::string_view value){
            // Prefix length, not delimiter escaping; includes empty fields.
            out+=std::to_string(value.size());out.push_back(':');out+=value;
        }
        std::string canonical(const cat::PreparedHttp& p,std::string_view reference,std::string_view revision_override={}){
            std::string out;append(out,"qxg-private-http-v1");
            append(out,p.identity.id);append(out,p.identity.exchange);append(out,p.identity.profile);append(out,revision_override.empty()?std::string_view(p.identity.catalog_revision):revision_override);
            append(out,env(p.identity.environment));append(out,std::to_string(static_cast<int>(p.identity.effect)));
            append(out,std::to_string(static_cast<int>(p.method)));append(out,p.origin);append(out,p.path);append(out,p.query);append(out,p.body);append(out,p.content_type);
            append(out,std::to_string(p.headers.size()));for(const auto& [key,value]:p.headers){append(out,key);append(out,value);}append(out,reference);
            return out;
        }
        std::string lower(std::string_view value){std::string s(value);for(char& c:s)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');return s;}
        bool header_name(std::string_view value){return !value.empty()&&value.size()<=128&&std::ranges::all_of(value,[](char c){
            return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||std::string_view("!#$%&'*+-.^_`|~").find(c)!=std::string_view::npos;});}
        bool signed_valid(const cat::PreparedHttp& p,const SignedFields& s){
            // Query must remain an encoded origin-form suffix; no fragment,
            // whitespace, backslash or raw control characters.
            if(!std::ranges::all_of(s.query,[](char c){return c>='!'&&c<='~'&&c!='#'&&c!='\\';})||s.query.starts_with('?')||s.headers.size()>64)return false;
            if((p.method==cat::Method::get||p.method==cat::Method::head||p.method==cat::Method::options)&&!s.body.empty())return false;
            if(p.content_type.empty()&&!s.body.empty())return false;
            std::size_t budget=max_wire;auto debit=[&](std::string_view v){if(v.size()>budget)return false;budget-=v.size();return true;};
            if(!debit(p.origin)||!debit(p.path)||!debit(p.content_type)||!debit(s.query)||!debit(s.body))return false;
            std::set<std::string,std::less<>> seen;
            for(const auto& [key,value]:s.headers){
                const auto k=lower(key);
                if(!header_name(key)||!debit(key)||!debit(value)||value.empty()||value.size()>16384||value.front()==' '||value.back()==' '||
                    !std::ranges::all_of(value,[](char c){return c>=' '&&c<='~';})||!seen.insert(k).second||
                    k=="host"||k=="connection"||k=="content-length"||k=="transfer-encoding"||k=="content-type"||k=="content-encoding"||k=="expect"||k=="upgrade"||k=="trailer"||k.starts_with("proxy-")||k=="cookie"||k=="set-cookie")return false;
            }
            // Signer не может удалить/переписать бизнес-заголовок из schema.
            for(const auto& h:p.headers)if(std::find(s.headers.begin(),s.headers.end(),h)==s.headers.end())return false;
            return true;
        }
        void wipe(std::string& s)noexcept{if(!s.empty())OPENSSL_cleanse(s.data(),s.size());}
        struct WipeFields {SignedFields& fields;~WipeFields(){wipe(fields.query);wipe(fields.body);for(auto& h:fields.headers)wipe(h.second);}};
        struct WipePrepared {cat::PreparedHttp& request;~WipePrepared(){wipe(request.query);wipe(request.body);for(auto& h:request.headers)wipe(h.second);}};
        PrivateResult failure(Status s,DeliveryState d=DeliveryState::not_sent){PrivateResult r;r.result.status=s;r.result.delivery=d;return r;}
        PrivateResult previous(CommandState state){
            auto r=failure(state==CommandState::confirmed?Status::ok:state==CommandState::rejected?Status::exchange_rejected:
                state==CommandState::not_sent?Status::unavailable:Status::unknown_outcome,
                state==CommandState::not_sent?DeliveryState::not_sent:DeliveryState::possibly_sent);r.command_state=state;return r;
        }
        Status stopped(qxs::ops::Control c){return c.stop.stop_requested()?Status::unavailable:Status::timeout;}
        Status preparation(cat::PrepareIssue e){switch(e){case cat::PrepareIssue::unknown_operation:case cat::PrepareIssue::unsupported:return Status::unsupported_operation;
            case cat::PrepareIssue::memory_limit:case cat::PrepareIssue::resource_limit:return Status::overloaded;default:return Status::invalid_request;}}
        struct QuotaLease {ex::RateLimiter& limiter;std::uint64_t ticket;~QuotaLease(){if(ticket)(void)limiter.complete_live(ticket);}};
    }
    PolicySlot::PolicySlot(std::shared_ptr<const Policy> initial):current_(std::move(initial)){
        // Parser limits the initial snapshot to 256 principals.
        if(current_)for(const auto& [id,p]:current_->principals())
            if(!p.token_hash.empty())token_owners_.emplace(p.token_hash,id);
    }
    std::shared_ptr<const Policy> PolicySlot::snapshot()const{std::shared_lock lock(mutex_);return current_;}
    bool PolicySlot::check_bindings(const Policy& next,TokenBindings* additions)const{
        auto count=token_owners_.size();
        for(const auto& [id,p]:next.principals()){
            if(p.token_hash.empty())continue;
            if(auto it=token_owners_.find(p.token_hash);it!=token_owners_.end()){
                if(it->second!=id)return false;
                continue;
            }
            // Policy::parse guarantees unique nonempty hashes within a snapshot.
            if(++count>kMaxTokenBindings)return false;
            if(additions)additions->emplace(p.token_hash,id);
        }
        return true;
    }
    bool PolicySlot::can_publish(const std::shared_ptr<const Policy>& expected,const Policy& next)const{
        if(!expected||!expected->reload_compatible(next))return false;
        std::shared_lock lock(mutex_);
        return current_==expected&&check_bindings(next,nullptr);
    }
    bool PolicySlot::publish(const std::shared_ptr<const Policy>& expected,std::shared_ptr<const Policy> next){
        if(!expected||!next||!expected->reload_compatible(*next))return false;
        TokenBindings additions;
        std::unique_lock lock(mutex_);
        if(current_!=expected)return false;
        try{
            if(!check_bindings(*next,&additions))return false;
        }catch(const std::bad_alloc&){return false;}
        // Commit only complete candidates. Revocation never frees a binding.
        token_owners_.merge(additions);
        current_=std::move(next);proofs_.clear();return true;
    }
    bool PolicySlot::still_authorized(const Policy& admitted,std::string_view principal,const OperationIdentity& identity,std::string_view ref)const{
        std::shared_lock lock(mutex_);return current_&&same_access(admitted,*current_,principal,identity,ref);
    }
    bool PolicySlot::authorize_dispatch(const Policy& admitted,std::string_view principal,
        const OperationIdentity& identity,std::string_view ref,const std::function<bool()>& dispatch)const{
        std::shared_lock lock(mutex_);return current_&&same_access(admitted,*current_,principal,identity,ref)&&dispatch&&dispatch();
    }
    bool PolicySlot::authorize_session_dispatch(const Policy& admitted,std::string_view principal,
        const OperationIdentity& primary,std::span<const OperationIdentity> lifecycle,std::string_view ref,
        const std::function<bool()>& dispatch)const{
        std::shared_lock lock(mutex_);
        if(!current_||!same_access(admitted,*current_,principal,primary,ref)||!dispatch)return false;
        auto a=admitted.authorize(principal,primary,ref);if(!a)return false;
        for(const auto& id:lifecycle){
            auto b=admitted.authorize(principal,id,ref);
            if(!b||!same_binding(*a,*b)||!same_access(admitted,*current_,principal,id,ref))return false;
        }
        return dispatch();
    }
    std::optional<bool> PolicySlot::cached_claim(const Policy& admitted,std::string_view principal,
        const OperationIdentity& identity,std::string_view ref,std::string_view permission)const{
        std::shared_lock lock(mutex_);
        if(!current_||!same_access(admitted,*current_,principal,identity,ref))return false;
        // publish clears proofs. A compatible long-lived binding can use
        // only a proof populated under the current policy.
        const auto a=current_->authorize(principal,identity,ref);
        if(!a||!a->account||!a->credential)return false;
        const auto i=proofs_.find({a->account->id,a->credential->id,a->credential->generation});
        if(i==proofs_.end()||i->second.expires<=ex::Clock::now())return {};
        return i->second.claims.contains(permission);
    }
    bool valid_session_signed_fields(const catalog::PreparedHttp& p,const SignedFields& fields){
        return signed_valid(p,fields);
    }
    bool SigningClock::publish(const OperationIdentity& identity,const ex::TimeSample& sample){
        if(identity.access!=Access::public_data||identity.effect!=Effect::read||identity.kind!=OperationKind::rest||env(identity.environment).empty()||
            !valid_identifier(identity.exchange)||!valid_identifier(identity.profile)||sample.server_ms<946684800000LL||sample.server_ms>4102444800000LL||
            sample.uncertainty<0ms||sample.uncertainty>10s||sample.observed>ex::Clock::now())return false;
        std::lock_guard lock(mutex_);Key key{identity.exchange,identity.environment,identity.profile};auto i=samples_.find(key);
        if(i!=samples_.end()){if(sample.observed<=i->second.observed)return false;i->second=sample;return true;}
        if(samples_.size()>=128)return false;
        samples_.emplace(std::move(key),sample);return true;
    }
    std::expected<SigningTime,Status> SigningClock::estimate(const OperationIdentity& identity,std::string_view profile,
        std::chrono::milliseconds max_age,std::chrono::milliseconds max_uncertainty,ex::Clock::time_point now)const{
        if(max_age<=0ms||max_age>5min||max_uncertainty<=0ms||max_uncertainty>20s)return std::unexpected(Status::config_error);
        std::lock_guard lock(mutex_);auto i=samples_.find(Key{identity.exchange,identity.environment,std::string(profile)});
        if(i==samples_.end()||now<i->second.observed)return std::unexpected(Status::unavailable);
        const auto age=std::chrono::duration_cast<std::chrono::milliseconds>(now-i->second.observed);
        if(age>max_age)return std::unexpected(Status::unavailable);
        // server_ms взят в пределах RTT, observed — конец RTT. Двойная
        // uncertainty консервативно включает этот сдвиг; drift budget 1000 ppm.
        const auto uncertainty=2*i->second.uncertainty+age/1000+1ms;
        if(uncertainty>max_uncertainty)return std::unexpected(Status::unavailable);
        return SigningTime{i->second.server_ms+age.count(),uncertainty};
    }
    bool PrivateContract::matches(const cat::ResolvedOperation& op)const{
        if(!op.revision||!op.operation)return false;
        const auto& id=op.operation->identity;
        return op.revision->find(id.id)==op.operation&&id.kind==OperationKind::rest&&id.access==Access::private_account&&id.effect!=Effect::unspecified&&
            id.id==operation&&id.exchange==exchange&&id.profile==profile&&id.catalog_revision==revision&&id.environment==environment&&
            op.operation->method==method&&op.operation->path==path&&id.effect==effect&&op.operation->auth==auth&&auth!="none"&&!auth.empty()&&valid_identifier(time_profile)&&valid_identifier(time_operation)&&sign&&
            max_sample_age>0ms&&max_sample_age<=5min&&max_uncertainty>0ms&&max_uncertainty<=20s&&(id.effect==Effect::read||evidence||external_reconciliation)&&
            (!external_reconciliation||((id.effect==Effect::write||id.effect==Effect::admin||id.effect==Effect::transfer||id.effect==Effect::withdraw||id.effect==Effect::credential)&&binding&&bind_write&&!reconciliation&&!evidence))&&
            (!binding||((id.effect==Effect::read||bind_write)&&binding->validate&&valid_identifier(binding->read_operation)&&!binding->read_path.empty()&&op.operation->permissions.size()==1&&op.operation->permissions.front()==binding->permission))&&
            (!bind_write||(id.effect!=Effect::read&&binding&&(external_reconciliation||
                (reconciliation&&reconciliation->parameters&&reconciliation->evidence))));
    }
    // Generic binding proof: reads and explicitly bound writes.
    // Account proof and recovery read grants must use the SAME credential.
    PrivateResult PrivateExecutor::execute(const PrivateInvocation& call,const PrivateContract& contract,qxs::ops::Control control){
        if(!contract.binding)return execute_unchecked(call,contract,control);
        try{
            if(!contract.matches(call.resolved)||!call.admitted||!qxs::ops::check(control))
                return failure(!qxs::ops::check(control)?stopped(control):Status::unsupported_operation);
            const auto& rule=*contract.binding;
            const auto& id=call.resolved.operation->identity;
            const auto auth=call.admitted->authorize(call.principal,id,call.account_ref);
            if(!auth||!auth->account||!auth->credential||!auth->credential->material)return failure(Status::access_denied);
            const auto* master=call.admitted->account_by_id(auth->account->master);
            if(!master)return failure(Status::config_error);
            const auto* read=call.resolved.revision->find(rule.read_operation);
            if(!read||read->identity.access!=Access::private_account||read->identity.effect!=Effect::read||
                read->auth!=contract.auth||read->permissions.size()!=1||read->permissions.front()!="signed-key")return failure(Status::config_error);
            const auto& guard=read->identity;
            // Validate the internal Bybit route even on a cached proof, where
            // execute_unchecked will not run the proof contract's matches().
            if(id.exchange=="bybit"&&(guard.kind!=OperationKind::rest||read->method!=cat::Method::get||
                read->path!=rule.read_path||guard.exchange!=id.exchange||guard.profile!=id.profile||
                guard.environment!=id.environment||guard.catalog_revision!=id.catalog_revision))
                return failure(Status::config_error);
            const auto proof_auth=call.admitted->authorize(call.principal,guard,call.account_ref);
            if(!proof_auth||!same_binding(*auth,*proof_auth))return failure(Status::access_denied);
            // Проверяем команду и обе ACL до первого upstream вызова.
            const bool write=id.effect!=Effect::read;
            if(write?!valid_identifier(call.command_id):!call.command_id.empty())return failure(Status::invalid_request);
            if(write&&!journal_)return failure(Status::unavailable);
            auto request=cat::prepare_private_http(*call.resolved.revision,id.id,call.params);
            if(!request)return failure(preparation(request.error()));
            WipePrepared wipe_request{*request};
            if(contract.authorize_request&&!contract.authorize_request(*auth,*request))return failure(Status::access_denied);
            auto checked=call;
            if(guard.id!=id.id)checked.session_guards.push_back(guard);
            if(write){
                if(!contract.bind_write||(!contract.reconciliation&&!contract.external_reconciliation))return failure(Status::config_error);
                if(contract.reconciliation){
                    const auto* recovery=call.resolved.revision->find(contract.reconciliation->read_operation);
                    if(!recovery||recovery->identity.access!=Access::private_account||recovery->identity.effect!=Effect::read||recovery->auth!=contract.auth||recovery->identity.profile!=id.profile)return failure(Status::config_error);
                    checked.session_guards.push_back(recovery->identity);
                }
                const CommandScope scope{call.principal,auth->account->exchange,id.profile,auth->account->id,std::string(env(auth->account->environment)),call.command_id};
                auto reference=contract.bind_write(*request,scope,auth->account->uid);
                if(!reference)return failure(reference.error());
                if(contract.reconciliation&&contract.reconciliation->authorize_reference&&!contract.reconciliation->authorize_reference(*auth,*reference))return failure(Status::access_denied);
                if(!valid_identifier(*reference,contract.reconciliation&&contract.reconciliation->expand_references?
                    reconciliation_reference_limit:single_reference_limit))return failure(Status::config_error);
            }
            if(!policies_.authorize_session_dispatch(*call.admitted,call.principal,id,checked.session_guards,call.account_ref,[]{return true;}))
                return failure(Status::access_denied);
            const PolicySlot::ProofKey key{auth->account->id,auth->credential->id,auth->credential->generation};
            const auto cache_claims=[&](std::set<std::string,std::less<>> claims){
                std::unique_lock lock(policies_.mutex_);
                if(policies_.current_!=call.admitted)return;
                const auto now=ex::Clock::now();
                std::erase_if(policies_.proofs_,[&](const auto& entry){return entry.second.expires<=now;});
                if(policies_.proofs_.size()<8192U||policies_.proofs_.contains(key))
                    policies_.proofs_.insert_or_assign(key,PolicySlot::ProofEntry{std::move(claims),now+30s});
            };
            // An explicit account.info always fetches fresh information;
            // verification must happen before returning any private payload.
            if(id.id==guard.id){
                auto result=execute_unchecked(checked,contract,control);
                if(result.result.status!=Status::ok){result.result.payload.reset();return result;}
                auto claims=rule.validate(*auth->account,*master,result.result);
                if(!claims||!claims->contains(rule.permission)){
                    result.result.status=claims?Status::access_denied:claims.error();result.result.payload.reset();return result;
                }
                cache_claims(std::move(*claims));return result;
            }
            bool cached=false;
            {
                std::shared_lock lock(policies_.mutex_);
                if(!write&&policies_.current_==call.admitted){
                    const auto entry=policies_.proofs_.find(key);
                    if(entry!=policies_.proofs_.end()&&entry->second.expires>ex::Clock::now()){
                        if(!entry->second.claims.contains(rule.permission))return failure(Status::access_denied);
                        cached=true;
                    }
                }
            }
            const auto prove=[&]()->ProofOutcome{
                // No new transport, pool, key, time domain or quota engine.
                // Proof is itself a trusted private read on the same account.
                auto proof_contract=contract;proof_contract.operation=rule.read_operation;proof_contract.path=rule.read_path;
                proof_contract.binding.reset();proof_contract.authorize_request={};proof_contract.authorize_response={};proof_contract.bind_write={};proof_contract.reconciliation.reset();
                proof_contract.reconciliation_ref={};proof_contract.evidence={};proof_contract.external_reconciliation=false;proof_contract.external_compatible_revisions.clear();proof_contract.method=cat::Method::get;proof_contract.effect=Effect::read;
                PrivateInvocation proof{{call.resolved.revision,read,call.resolved.envelope},call.admitted,call.principal,call.account_ref,{},"{}",checked.session_guards};
                proof.session_guards.push_back(id);
                auto result=execute_unchecked(proof,proof_contract,control);
                if(result.result.status!=Status::ok)return {result.result.status,result.result.http_status};
                auto claims=rule.validate(*auth->account,*master,result.result);
                if(!claims)return {claims.error(),result.result.http_status};
                const bool permitted=claims->contains(rule.permission);
                cache_claims(std::move(*claims));
                return {permitted?Status::ok:Status::access_denied,result.result.http_status};
            };
            if(write){
                // A journal replay needs local ACL checks but no upstream I/O.
                Retry retry;
                return execute_once(checked,contract,control,retry,prove);
            }
            if(!cached){
                if(const auto proved=prove();proved.status!=Status::ok){
                    auto denied=failure(proved.status);
                    denied.result.http_status=proved.http_status;
                    return denied;
                }
            }
            // ACL/session guards are rechecked under lock immediately before
            // signing/send and after completion by the existing executor.
            return execute_unchecked(checked,contract,control);
        }catch(const std::bad_alloc&){return failure(Status::overloaded);}
        catch(...){return failure(Status::internal_error);}
    }

    PrivateResult PrivateExecutor::execute_unchecked(const PrivateInvocation& call,const PrivateContract& contract,qxs::ops::Control control){
        // Повтор возможен только для явно объявленного safe_read GET/HEAD.
        // Каждый attempt снова проходит ACL, quota, clock и signer. Никакого
        // reuse старого signed payload и никаких retry для side effects.
        const bool safe=contract.matches(call.resolved)&&call.resolved.operation->safe_read_retry&&
            contract.effect==Effect::read&&(contract.method==cat::Method::get||contract.method==cat::Method::head);
        std::size_t attempts=0;bool previously_sent=false;
        for(std::size_t n=0;;++n){
            Retry retry;auto result=execute_once(call,contract,control,retry);
            attempts+=result.result.attempts;result.result.attempts=attempts;
            if(previously_sent&&result.result.delivery==DeliveryState::not_sent)result.result.delivery=DeliveryState::possibly_sent;
            previously_sent=previously_sent||result.result.delivery!=DeliveryState::not_sent;
            if(!safe||!retry.allowed||n>=read_retries_||!qxs::ops::check(control))return result;
            const auto upper=250LL*(1LL<<static_cast<unsigned>(n));
            // Локальный RNG; недоступность entropy не превращает read в write.
            thread_local std::mt19937_64 random(std::random_device{}());
            std::uniform_int_distribution<long long> jitter(upper/2,upper);
            const auto delay=std::max(std::chrono::milliseconds(jitter(random)),retry.cooldown);
            if(control.deadline-ex::Clock::now()<=delay)return result;
            std::mutex mutex;std::unique_lock lock(mutex);std::condition_variable_any wait;
            (void)wait.wait_for(lock,control.stop,delay,[]{return false;});
            if(!qxs::ops::check(control)){result.result.status=stopped(control);result.result.payload.reset();return result;}
        }
    }
    PrivateResult PrivateExecutor::execute_once(const PrivateInvocation& call,const PrivateContract& contract,
        qxs::ops::Control control,Retry& retry,const std::function<ProofOutcome()>& prove_write){
        std::optional<CommandTicket> intent;bool may_have_sent=false;
        // Journal completion deliberately has independent DB deadline: client
        // disconnect/timeout never cancels recording of a possibly sent write.
        auto finish=[&](PrivateResult r,CommandState state){
            if(intent){auto saved=journal_->finish(*intent,state,{ex::Clock::now()+3s,{}});intent.reset();if(!saved){r.result.status=Status::unknown_outcome;r.command_state=CommandState::unknown_outcome;r.result.payload.reset();}
                else r.command_state=*saved;}
            return r;
        };
        try{
            if(!contract.matches(call.resolved)||!call.admitted)return failure(Status::unsupported_operation);
            const auto& identity=call.resolved.operation->identity;
            const bool write=identity.effect!=Effect::read;
            if(call.account_ref.empty()||(write&&!valid_identifier(call.command_id))||(!write&&!call.command_id.empty()))return failure(Status::invalid_request);
            if(!qxs::ops::check(control))return failure(stopped(control));
            auto authorized=call.admitted->authorize(call.principal,identity,call.account_ref);
            if(!authorized||!authorized->account||!authorized->credential||!authorized->credential->material||
                !policies_.authorize_session_dispatch(*call.admitted,call.principal,identity,call.session_guards,call.account_ref,[]{return true;}))return failure(Status::access_denied);
            auto prepared=cat::prepare_private_http(*call.resolved.revision,identity.id,call.params);
            if(!prepared)return failure(preparation(prepared.error()));
            WipePrepared wipe_prepared{*prepared};
            if(contract.authorize_request&&!contract.authorize_request(*authorized,*prepared))return failure(Status::access_denied);
            const auto& a=*authorized->account;const auto& c=*authorized->credential;
            CommandScope scope{call.principal,a.exchange,identity.profile,a.id,std::string(env(a.environment)),call.command_id};
            const bool batch=write&&contract.reconciliation&&contract.reconciliation->expand_references;
            const auto reference_limit=batch?reconciliation_reference_limit:single_reference_limit;
            std::string ref;
            if(write&&contract.bind_write){auto r=contract.bind_write(*prepared,scope,a.uid);if(!r)return failure(r.error());ref=std::move(*r);if(!valid_identifier(ref,reference_limit))return failure(Status::config_error);}
            else if(write&&contract.reconciliation_ref){auto r=contract.reconciliation_ref(*prepared,call.command_id);if(!r)return failure(r.error());ref=std::move(*r);if(!ref.empty()&&!valid_identifier(ref,reference_limit))return failure(Status::config_error);}
            if(write&&contract.reconciliation&&contract.reconciliation->authorize_reference&&
                !contract.reconciliation->authorize_reference(*authorized,ref))return failure(Status::access_denied);
            std::string unsigned_bytes;
            struct WipeCanonical {std::string& value;~WipeCanonical(){wipe(value);}} wipe_canonical{unsigned_bytes};
            if(write){
                if(!journal_)return failure(Status::unavailable);
                unsigned_bytes=canonical(*prepared,ref);
                if(identity.effect==Effect::credential){
                    // Хеш с ключом, чтобы fingerprint не служил oracle для
                    // перебора нового passphrase по украденной базе журнала.
                    // Ротация master credential делает старую команду конфликтной,
                    // но никогда не разрешает повторное отправление.
                    auto mac=qxs::crypto::hmac(qxs::crypto::Mac::hmac_sha256,c.material->view(),
                        {reinterpret_cast<const std::byte*>(unsigned_bytes.data()),unsigned_bytes.size()});
                    wipe(unsigned_bytes);
                    if(!mac)return failure(Status::auth_failed);
                    unsigned_bytes.assign(reinterpret_cast<const char*>(mac->data()),mac->size());
                    OPENSSL_cleanse(mac->data(),mac->size());
                }
                auto old=journal_->lookup(scope,unsigned_bytes,{control.deadline,control.stop});
                // Только для явно совместимых ревизий проверяем старый fingerprint.
                // Совпадение возвращает старый outcome; конфликт никогда не разрешает send.
                if(!old&&old.error()==Status::command_conflict&&identity.effect!=Effect::credential&&(contract.reconciliation||contract.external_reconciliation)){
                    const auto& compatible=contract.reconciliation?contract.reconciliation->compatible_revisions:contract.external_compatible_revisions;
                    for(const auto& rev:compatible){
                        if(rev==identity.catalog_revision)continue;
                        auto prior=journal_->lookup(scope,canonical(*prepared,ref,rev),{control.deadline,control.stop});
                        if(prior&&*prior)return previous((**prior).state);
                        if(!prior&&prior.error()!=Status::command_conflict)return failure(prior.error());
                    }
                }
                if(!old)return failure(old.error());
                if(*old)return previous((**old).state);
                if(prove_write){
                    if(const auto proved=prove_write();proved.status!=Status::ok){
                        auto denied=failure(proved.status);
                        denied.result.http_status=proved.http_status;
                        return denied;
                    }
                }
            }
            // Check clock prior to consuming quota/journal. Recheck again just
            // before send, because durable SQLite commit may be slow.
            auto estimate=clock_.estimate(identity,contract.time_profile,contract.max_sample_age,contract.max_uncertainty);
            if(!estimate&&estimate.error()==Status::unavailable&&refresh_){
                // Public time проходит тот же HTTP engine и тот же limiter,
                // а не отдельный HTTP client. Ни один write ещё не зарезервирован.
                auto refreshed=refresh_(contract,control);
                if(!refreshed)return failure(refreshed.error());
                estimate=clock_.estimate(identity,contract.time_profile,contract.max_sample_age,contract.max_uncertainty);
            }
            if(!estimate)return failure(estimate.error());
            if(!qxs::ops::check(control))return failure(stopped(control));
            ex::QuotaContext quota{a.exchange,std::string(env(a.environment)),"default-egress",a.uid,a.id,c.id,{},a.master};
            auto reserved=limiter_.reserve_live(quota,prepared->charges);if(!reserved)return failure(Status::overloaded);
            if(!reserved->admitted)return failure(Status::rate_limited);
            QuotaLease lease{limiter_,reserved->ticket};
            if(write){auto gate=journal_->begin(scope,unsigned_bytes,{control.deadline,control.stop},identity.id,ref,identity.catalog_revision,a.uid,a.master,
                batch?RecoveryReferenceKind::batch:RecoveryReferenceKind::single);
                if(!gate)return failure(gate.error());
                if(!gate->dispatch)return previous(gate->state);
                intent.emplace(std::move(gate->ticket));}
            auto completion=std::make_shared<std::promise<ex::WireOutcome>>();auto future=completion->get_future();
            const auto started=ex::Clock::now();const auto wall_started=Wall::now();
            std::expected<void,ex::WireFailure> sent=std::unexpected(ex::WireFailure{Status::internal_error});
            Status denied=Status::ok;
            {
                // Publication/revocation is serialized with nonblocking
                // send admission, not with DB/transport completion.
                std::shared_lock lock(policies_.mutex_);const auto& current=policies_.current_;
                if(!current||!same_invocation(*call.admitted,*current,call,identity))denied=Status::access_denied;
                else if(!qxs::ops::check(control))denied=stopped(control);
                else{
                    auto time=clock_.estimate(identity,contract.time_profile,contract.max_sample_age,contract.max_uncertainty);
                    if(!time)denied=time.error();else{
                        auto signed_fields=contract.sign(*prepared,c.material->view(),*time);
                        if(!signed_fields)denied=signed_fields.error();else{
                            WipeFields wipe_signed{*signed_fields};
                            if(!signed_valid(*prepared,*signed_fields))denied=Status::config_error;
                            else if(!qxs::ops::check(control))denied=stopped(control);
                            else{
                                // Copy only the final fields into the immutable
                                // wire request. Old unsigned buffers are wiped.
                                wipe(prepared->query);wipe(prepared->body);for(auto& h:prepared->headers)wipe(h.second);
                                prepared->query=std::move(signed_fields->query);prepared->body=std::move(signed_fields->body);prepared->headers=std::move(signed_fields->headers);
                                may_have_sent=true;
                                ex::Transport::Completion done=[completion](ex::WireOutcome outcome){completion->set_value(std::move(outcome));};
                                if(control_lane_)sent=transport_.send_control(*prepared,control.deadline,control.stop,std::move(done));
                                else sent=transport_.send(*prepared,control.deadline,control.stop,std::move(done));
                            }
                        }
                    }
                }
            }
            if(denied!=Status::ok)return finish(failure(denied),CommandState::not_sent);
            // Один attempt: повтор рассматривается только внешним safe-read loop.
            // The Transport contract guarantees completion even on cancellation.
            ex::WireOutcome outcome=sent?future.get():ex::WireOutcome(std::unexpected(sent.error()));
            const auto received=ex::Clock::now();
            auto inspected=ex::inspect_response(call.resolved,std::move(outcome),response_limit_,started,received,wall_started,Wall::now());
            inspected.result.attempts=1;
            if(contract.authorize_response&&inspected.result.status==Status::ok&&!contract.authorize_response(*prepared,inspected)){
                inspected.result.status=Status::schema_mismatch;inspected.result.payload.reset();
            }
            if(contract.redact_unverified_response&&inspected.result.status!=Status::ok){
                inspected.result.payload.reset();
            }
            bool quota_ok=true;
            if(inspected.cooldown){
                const auto until=received+*inspected.cooldown;
                if(inspected.banned)quota_ok=limiter_.ban_live(quota,until).has_value();
                else if(inspected.uid_only)
                    quota_ok=limiter_.block_uid_live(reserved->ticket,until).has_value();
                else quota_ok=limiter_.block_live(quota,until).has_value();
                retry.cooldown=*inspected.cooldown;
            }
            // Ошибка публикации cooldown не разрешает повтор. Terminal
            // evidence уже полученного write оценивается независимо.
            retry.allowed=!write&&quota_ok&&inspected.retry;
            CommandState terminal=CommandState::unknown_outcome;
            if(inspected.result.delivery==DeliveryState::not_sent)terminal=CommandState::not_sent;
            else if(write&&!contract.external_reconciliation&&inspected.result.delivery==DeliveryState::response_received){
                const auto proof=contract.evidence(inspected);
                if(proof==CommandState::confirmed&&inspected.result.status==Status::ok)terminal=proof;
                else if(proof==CommandState::rejected&&inspected.result.status==Status::exchange_rejected)terminal=proof;
            }
            auto r=finish(PrivateResult{std::move(inspected.result),{}},terminal);
            // Никогда не возвращаем сырой ошибочный ответ credential API:
            // upstream может отразить passphrase или секрет в тексте ошибки.
            if(identity.effect==Effect::credential&&r.result.status!=Status::ok)r.result.payload.reset();
            if(write&&r.command_state==CommandState::unknown_outcome){
                // Only a schema-validated success envelope from a reviewed,
                // non-secret external-reconciliation operation is returned as
                // evidence for the caller. It is never a confirmed result.
                const bool keep_ack=contract.external_reconciliation&&r.result.status==Status::ok&&
                    r.result.delivery==DeliveryState::response_received&&r.result.payload&&r.result.payload->json_valid;
                r.result.status=Status::unknown_outcome;
                if(!keep_ack)r.result.payload.reset();
            }
            // Revoke/rotation after send suppresses response; journal outcome
            // has already been saved. Service must recheck once more at reply.
            if(!policies_.authorize_session_dispatch(*call.admitted,call.principal,identity,call.session_guards,call.account_ref,[]{return true;})){
                r.result.status=Status::access_denied;r.result.payload.reset();r.command_state.reset();retry.allowed=false;}
            return r;
        }catch(...){retry.allowed=false;return finish(failure(intent&&may_have_sent?Status::unknown_outcome:Status::internal_error,may_have_sent?DeliveryState::possibly_sent:DeliveryState::not_sent),
            may_have_sent?CommandState::unknown_outcome:CommandState::not_sent);}
    }
    std::expected<CommandState,Status> PrivateExecutor::reconcile(const RecoveryCommand& item,
        const cat::MultiRevision& snapshot,const PrivateContracts& contracts,qxs::ops::Control control){
        auto write=snapshot.resolve(item.operation_id);auto rule=contracts.find(item.operation_id);
        if(!write||rule==contracts.end()||!rule->second.matches(*write)||!rule->second.reconciliation)return CommandState::unknown_outcome;
        return reconcile_known(item,snapshot,contracts,write->operation->identity,*rule->second.reconciliation,control);
    }
    std::expected<CommandState,Status> PrivateExecutor::reconcile_known(const RecoveryCommand& item,
        const cat::MultiRevision& snapshot,const PrivateContracts& contracts,const OperationIdentity& id,
        const ReconciliationRule& rec,qxs::ops::Control control){
        try{
            if(!journal_)return std::unexpected(Status::unavailable);
            if(item.active)return CommandState::pending;
            // Legacy reserved остаётся unknown: из него нельзя вывести
            // внешний client order ID. Никогда не преобразуем в новую write.
            if(item.operation.state!=qxs::db::OperationState::uncertain||item.reconciliation_ref.empty()||item.revision.empty()||item.uid.empty()||item.master.empty())return CommandState::unknown_outcome;
            if(!qxs::ops::check(control))return std::unexpected(stopped(control));
            auto scope=decode_scope(item.scope);if(!scope)return CommandState::unknown_outcome;
            if(id.id!=item.operation_id||id.access!=Access::private_account||
                (id.kind!=OperationKind::rest&&id.kind!=OperationKind::websocket_rpc)||id.effect==Effect::unspecified||id.effect==Effect::read||id.exchange!=scope->exchange||(rec.journal_profile.empty()?id.profile:rec.journal_profile)!=scope->profile||(id.catalog_revision!=item.revision&&!rec.compatible_revisions.contains(item.revision))||env(id.environment)!=scope->environment||!rec.parameters||!rec.evidence)return CommandState::unknown_outcome;
            auto read=snapshot.resolve(rec.read_operation);auto read_contract=contracts.find(rec.read_operation);
            if(!read||read_contract==contracts.end()||!read_contract->second.matches(*read))return CommandState::unknown_outcome;
            const auto& ri=read->operation->identity;
            if(ri.effect!=Effect::read||ri.exchange!=id.exchange||(id.kind==OperationKind::rest&&ri.profile!=id.profile)||ri.environment!=id.environment||ri.catalog_revision!=id.catalog_revision)return CommandState::unknown_outcome;
            auto policy=policies_.snapshot();if(!policy)return CommandState::unknown_outcome;
            const auto* principal=policy->principal(scope->principal);if(!principal)return CommandState::unknown_outcome;
            // Используем только исходный principal и текущие явные read/write
            // grants на тот же account; root/master не является fallback.
            std::string write_ref,read_ref;
            for(const auto& grant:principal->grants){
                const bool w=grant.operation==id.id;const bool r=grant.operation==ri.id;if(!w&&!r)continue;
                const auto& target=w?id:ri;auto auth=policy->authorize(principal->id,target,grant.account_ref);
                if(!auth||!auth->account||!auth->credential||auth->account->id!=scope->account||auth->account->uid!=item.uid||auth->account->master!=item.master)continue;
                auto& ref=w?write_ref:read_ref;if(ref.empty()||grant.account_ref<ref)ref=grant.account_ref;
            }
            if(rec.authorize_reference){
                write_ref.clear();read_ref.clear();
                for(const auto& grant:principal->grants){
                    if(grant.operation!=id.id)continue;
                    auto a=policy->authorize(principal->id,id,grant.account_ref);
                    auto b=policy->authorize(principal->id,ri,grant.account_ref);
                    if(!a||!b||!same_binding(*a,*b)||a->account->id!=scope->account||a->account->uid!=item.uid||a->account->master!=item.master||!rec.authorize_reference(*a,item.reconciliation_ref))continue;
                    if(write_ref.empty()||grant.account_ref<write_ref)write_ref=read_ref=grant.account_ref;
                }
            }
            if(write_ref.empty()||read_ref.empty())return CommandState::unknown_outcome;
            auto refs=rec.expand_references?rec.expand_references(item.reconciliation_ref):
                std::expected<std::vector<std::string>,Status>{std::vector<std::string>{item.reconciliation_ref}};
            if(!refs||refs->empty()||refs->size()>20U)return CommandState::unknown_outcome;
            std::set<std::string,std::less<>> unique;
            for(const auto& ref:*refs)if(!valid_identifier(ref,256U)||!unique.insert(ref).second)return CommandState::unknown_outcome;
            std::optional<CommandState> terminal;
            for(const auto& ref:*refs){
                if(!qxs::ops::check(control))return CommandState::unknown_outcome;
                auto params=rec.parameters(ref);if(!params)return CommandState::unknown_outcome;
                PrivateInvocation read_call{*read,policy,principal->id,read_ref,{},std::move(*params)};
                if(rec.authorize_reference)read_call.session_guards.push_back(id);
                auto result=execute(read_call,read_contract->second,control);
                if(result.result.status!=Status::ok||result.result.delivery!=DeliveryState::response_received)return CommandState::unknown_outcome;
                if(!policies_.still_authorized(*policy,principal->id,id,write_ref)||!policies_.still_authorized(*policy,principal->id,ri,read_ref))return CommandState::unknown_outcome;
                const auto proof=rec.evidence(result.result,ref);
                if(proof!=CommandState::confirmed&&proof!=CommandState::rejected)return CommandState::unknown_outcome;
                if(terminal&&*terminal!=proof)return CommandState::unknown_outcome;
                terminal=proof;
            }
            return journal_->reconcile({item.operation.id,item.operation.fingerprint},*terminal);
        }catch(...){return std::unexpected(Status::unavailable);}
    }

}
