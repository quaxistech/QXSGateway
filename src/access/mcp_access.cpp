#include "access/mcp_access.hpp"
#include "exchanges/bitget/agent_hub.hpp"
#include "catalog/schema.hpp"
#include <qxs/json.hpp>
#include <qxs/secrets.hpp>
#include <qxs/encoding.hpp>
#include <openssl/crypto.h>
#include <charconv>
#include <stdexcept>

namespace quaxis::gateway::access {
    namespace bj=boost::json;namespace ex=execution;
    namespace {
        constexpr std::string_view resource="https://agent.bitget.com/mcp";
        constexpr std::string_view format="QXG-BITGET-AGENT-OAUTH-1";
        void require(bool b){if(!b)throw std::invalid_argument("MCP contract");}
        std::string str(const bj::value* v){return v&&v->is_string()?std::string(v->as_string()):std::string{};}
        void fields(const bj::object& o,std::initializer_list<std::string_view> names){
            for(const auto& item:o)require(std::ranges::find(names,std::string_view(item.key()))!=names.end());
        }
        bool issuer_valid(std::string_view s){return s=="https://agent.bitget.com/oauth";}
        bool exact(const bj::object& values,const bj::object& fixed){
            for(const auto& item:fixed){const auto* v=values.if_contains(item.key());if(!v||*v!=item.value())return false;}return true;
        }
        bool args_valid(const McpContract& c,const bj::object& args){
            if(!exact(args,c.fixed_arguments))return false;
            if(c.proof_operation==c.identity.id&&args!=c.proof_arguments)return false;
            if(c.identity.effect==Effect::write){
                const auto& input=c.tool.descriptor.at("inputSchema").as_object();
                const auto* properties=input.if_contains("properties");
                // The hosted write tool defaults to a real operation. Without a
                // reviewed confirmation binding, only an explicit preview is safe.
                if(properties&&properties->is_object()&&properties->as_object().contains("dry_run")){
                    const auto* preview=args.if_contains("dry_run");
                    const auto* confirm=args.if_contains("confirm");
                    if(!preview||!preview->is_bool()||!preview->as_bool()||
                        (confirm&&(!confirm->is_bool()||confirm->as_bool())))return false;
                }
            }
            if(c.action_schemas&&c.action_schemas->contains("action-request.json")&&
                c.action_schemas->validate("action-request.json",args)!=catalog::Verdict::valid)return false;
            if(str(c.fixed_arguments.if_contains("name"))=="getOrderbook"){
                // Agent Hub принимает строковый limit. Сверяем границу
                // из search-контракта без преобразования отправляемых байтов.
                const auto* params=args.if_contains("params");
                if(!params||!params->is_object())return false;
                if(const auto* value=params->as_object().if_contains("limit")){
                    if(!value->is_string())return false;
                    const auto& text=value->as_string();
                    unsigned limit=0;
                    const auto* end=text.data()+text.size();
                    const auto [last,error]=std::from_chars(text.data(),end,limit);
                    if(error!=std::errc{}||last!=end||limit<1||limit>1000)return false;
                }
            }
            catalog::Documents docs{{"input.json",ex::mcp_validation_schema(c.tool.descriptor.at("inputSchema"))}};
            auto schemas=catalog::Schemas::compile(std::move(docs));return schemas&&schemas->validate("input.json",args)==catalog::Verdict::valid;
        }
        Status action_result(const McpContract& c,const bj::object& result){
            if(!c.action_schemas)return Status::ok;
            const auto* payload=result.if_contains("structuredContent");
            if(!payload||!payload->is_object())return Status::schema_mismatch;
            const auto* success=payload->as_object().if_contains("success");
            if(success&&success->is_bool()&&!success->as_bool())return Status::exchange_rejected;
            return c.action_schemas->validate("action-success.json",*payload)==catalog::Verdict::valid
                ?Status::ok:Status::schema_mismatch;
        }
        // Reject IEEE-754 double values fail-closed on all MCP calls (SPEC §5.2);
        // exact decimal strings remain allowed. Key-sorted canonicalization runs
        // only for write fingerprints.
        bool has_double(const bj::value& v) noexcept{
            if(v.is_double())return true;
            if(v.is_array()){for(const auto& x:v.as_array())if(has_double(x))return true;}
            if(v.is_object()){for(const auto& x:v.as_object())if(has_double(x.value()))return true;}
            return false;
        }
        bool canonicalize(bj::value& v){
            if(v.is_double())return false;
            if(v.is_array()){for(auto& x:v.as_array())if(!canonicalize(x))return false;}
            if(v.is_object()){
                std::map<std::string,bj::value,std::less<>> sorted;
                for(auto& x:v.as_object()){if(!canonicalize(x.value()))return false;sorted.emplace(std::string(x.key()),std::move(x.value()));}
                bj::object obj;for(auto& [key,value]:sorted)obj.emplace(key,std::move(value));v=std::move(obj);
            }return true;
        }
        void cleanse(bj::value& v)noexcept{
            if(v.is_string()){auto& s=v.as_string();OPENSSL_cleanse(s.data(),s.size());}
            else if(v.is_array()){for(auto& x:v.as_array())cleanse(x);}
            else if(v.is_object()){for(auto& x:v.as_object())cleanse(x.value());}
        }
        std::expected<qxs::crypto::Secret,Status> bearer(const Policy& p,const Authorization& a,std::string_view issuer,ex::Clock::time_point deadline){
            if(!a.credential||!a.account||a.account->profile!="uta-agent-hub"||issuer.empty())return std::unexpected(Status::access_denied);
            auto material=p.secret(*a.credential);if(!material)return std::unexpected(material.error());
            return agent_bearer(material->view(),issuer,a.account->uid,deadline);
        }
        PrivateResult failure(Status status,DeliveryState delivery=DeliveryState::not_sent,
            std::optional<CommandState> command={},unsigned http_status=0){
            PrivateResult r{};r.result.status=status;r.result.delivery=delivery;
            r.result.http_status=http_status;r.command_state=command;return r;
        }
        PrivateResult previous(CommandState state){
            if(state==CommandState::not_sent)return failure(Status::unavailable,DeliveryState::not_sent,state);
            return failure(state==CommandState::confirmed?Status::ok:
                state==CommandState::rejected?Status::exchange_rejected:Status::unknown_outcome,
                DeliveryState::possibly_sent,state);
        }
        bool uid_matches(const bj::object& result,const McpContract& c,std::string_view uid){
            // Только проверенный путь внутри structuredContent; произвольный
            // текст/описание инструмента не доказательство identity.
            const bj::value* node=result.if_contains("structuredContent");
            for(const auto& k:c.uid_path){if(!node||!node->is_object())return false;node=node->as_object().if_contains(k);}
            return node&&node->is_string()&&std::string_view(node->as_string())==uid;
        }
        std::vector<OperationIdentity> proof_guards(const McpContracts& contracts,const McpContract& c){
            if(const auto* proof=contracts.find(c.proof_operation))return {proof->identity};
            return {};
        }
    }
    std::expected<qxs::crypto::Secret,Status> agent_bearer(qxs::crypto::ByteView view,std::string_view issuer,std::string_view uid,ex::Clock::time_point deadline){
            const std::string_view raw(reinterpret_cast<const char*>(view.data()),view.size());
            qxs::JsonLimits limits;limits.max_bytes=16384;auto parsed=qxs::parse_json(raw,limits);
            if(!parsed)return std::unexpected(Status::auth_failed);
            struct Clear {bj::value& v;~Clear(){cleanse(v);}} clear{*parsed};
            if(!parsed->is_object())return std::unexpected(Status::auth_failed);
            const auto& o=parsed->as_object();
            if(str(o.if_contains("format"))!=format||str(o.if_contains("resource"))!=resource||!issuer_valid(str(o.if_contains("issuer")))||
                (!issuer.empty()&&str(o.if_contains("issuer"))!=issuer)||
                (!uid.empty()&&str(o.if_contains("account_uid"))!=uid)||str(o.if_contains("client_id")).empty())return std::unexpected(Status::auth_failed);
            const auto account_uid=str(o.if_contains("account_uid"));
            if(account_uid.empty()||account_uid.size()>64||!std::ranges::all_of(account_uid,[](unsigned char c){return c>='0'&&c<='9';}))return std::unexpected(Status::auth_failed);
            const auto* exp=o.if_contains("expires_at");const auto* value=o.if_contains("access_token");
            const auto now=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            const auto remaining=std::chrono::ceil<std::chrono::seconds>(deadline-ex::Clock::now()).count();
            if(remaining<=0||!exp||!exp->is_int64()||exp->as_int64()<=now+remaining+30||!value||!value->is_string())return std::unexpected(Status::auth_required);
            const std::string_view token=value->as_string();if(token.empty()||token.size()>8192||!std::ranges::all_of(token,[](unsigned char c){return c>=0x21&&c<=0x7e;}))return std::unexpected(Status::auth_failed);
            auto copied=qxs::crypto::Secret::copy(qxs::encoding::bytes(token));if(!copied)return std::unexpected(Status::unavailable);return std::move(*copied);
        }
    const McpContract* McpContracts::find(std::string_view id)const{
        auto it=operations.find(id);return it==operations.end()?nullptr:&it->second;
    }
    std::expected<McpContracts,Status> McpContracts::parse(std::string_view raw,std::string_view revision){
        try{
            qxs::JsonLimits limits;limits.max_bytes=4U*1024U*1024U;auto value=qxs::parse_json(raw,limits);
            require(value&&value->is_object()&&valid_identifier(revision));const auto& root=value->as_object();fields(root,{"catalog_revision","issuer","operations"});
            require(str(root.if_contains("catalog_revision"))==revision);
            McpContracts out;
            if(const auto* issuer=root.if_contains("issuer")){
                require(issuer->is_string());
                out.issuer=str(issuer);
                require(out.issuer.empty()||issuer_valid(out.issuer));
            }
            const auto& entries=root.at("operations").as_array();require(entries.size()<=1024);
            for(const auto& v:entries){
                const auto& o=v.as_object();fields(o,{"id","access","effect","descriptor","fixed_arguments",
                    "action_request_schema","action_success_schema","proof_operation","proof_arguments","uid_path"});
                const auto id=str(o.if_contains("id"));const auto access=str(o.if_contains("access"));const auto effect=str(o.if_contains("effect"));
                require(valid_identifier(id)&&id.starts_with("bitget.uta.mcp.")&&(access=="public"||access=="private")&&(effect=="read"||effect=="trade"));
                const bool priv=access=="private",write=effect=="trade";require(priv||!write);
                McpContract c;c.identity={id,"bitget","uta-agent-hub",std::string(revision),Environment::live,OperationKind::mcp,priv?Access::private_account:Access::public_data,write?Effect::write:Effect::read,false};
                c.tool.descriptor=o.at("descriptor").as_object();c.fixed_arguments=o.at("fixed_arguments").as_object();
                const auto name=str(c.tool.descriptor.if_contains("name"));require(valid_identifier(name,256));
                // Generic read/write требуют точного selector и обеих схем.
                // Search уже имеет отдельную входную схему в tools/list.
                const bool selector=name=="read"||name=="write";
                require(selector||name=="search");
                const auto* request=o.if_contains("action_request_schema");
                const auto* success=o.if_contains("action_success_schema");
                catalog::Documents action_docs;
                if(selector){
                    require(valid_identifier(str(c.fixed_arguments.if_contains("name")),256));
                    require(request&&request->is_object()&&success&&str(request->as_object().if_contains("type"))=="object");
                    const auto* extras=request->as_object().if_contains("additionalProperties");
                    require(extras&&extras->is_bool()&&!extras->as_bool());
                    action_docs.emplace("action-request.json",*request);
                }else require(!request&&success);
                if(success){
                    require(success->is_object()&&str(success->as_object().if_contains("type"))=="object");
                    c.request_schema=request?request->as_object():c.tool.descriptor.at("inputSchema").as_object();
                    c.success_schema=success->as_object();
                    action_docs.emplace("action-success.json",*success);
                    auto action=catalog::Schemas::compile(std::move(action_docs));
                    require(action.has_value());c.action_schemas=std::move(*action);
                }
                if(name=="write")require(write&&priv);
                if(name=="read")require(!write);
                if(name=="search")require(!priv);
                catalog::Documents docs{{"input.json",ex::mcp_validation_schema(c.tool.descriptor.at("inputSchema"))}};
                require(c.tool.descriptor.at("inputSchema").is_object()&&str(c.tool.descriptor.at("inputSchema").as_object().if_contains("type"))=="object");
                if(auto output=c.tool.descriptor.if_contains("outputSchema"))docs.emplace("output.json",ex::mcp_validation_schema(*output));
                require(catalog::Schemas::compile(std::move(docs)).has_value());
                if(priv){
                    require(!out.issuer.empty());c.proof_operation=str(o.if_contains("proof_operation"));require(valid_identifier(c.proof_operation));
                    c.proof_arguments=o.at("proof_arguments").as_object();
                    for(const auto& key:o.at("uid_path").as_array()){auto s=str(&key);require(!s.empty()&&s.size()<=128&&c.uid_path.size()<16);c.uid_path.push_back(std::move(s));}
                    require(!c.uid_path.empty());
                }else require(!o.contains("proof_operation")&&!o.contains("proof_arguments")&&!o.contains("uid_path"));
                require(out.operations.emplace(id,std::move(c)).second);
            }
            for(const auto& [id,c]:out.operations){(void)id;if(c.identity.access==Access::private_account){
                const auto* proof=out.find(c.proof_operation);require(proof&&proof->identity.access==Access::private_account&&proof->identity.effect==Effect::read&&
                    proof->proof_operation==proof->identity.id&&proof->uid_path==c.uid_path&&
                    proof->action_schemas&&args_valid(*proof,c.proof_arguments));
            }}
            return out;
        }catch(...){return std::unexpected(Status::config_error);}
    }
    std::expected<McpContracts,Status> McpContracts::load(const std::filesystem::path& path,std::string_view revision){
        auto raw=qxs::read_secret_file(path,4U*1024U*1024U);if(!raw)return std::unexpected(Status::config_error);return parse(*raw,revision);
    }
    bool mcp_authorized(const McpContracts& contracts,const McpContract& c,PolicySlot& policies,const Policy& admitted,std::string_view principal,std::string_view ref){
        const auto guards=proof_guards(contracts,c);
        if(c.identity.access==Access::private_account){if(guards.size()!=1)return false;return policies.authorize_session_dispatch(admitted,principal,c.identity,guards,ref,[]{return true;});}
        return policies.still_authorized(admitted,principal,c.identity,ref);
    }
    PrivateResult execute_mcp(const McpContracts& contracts,const McpInvocation& call,PolicySlot& policies,
        ex::Transport& transport,std::shared_ptr<ex::RateLimiter> limiter,CommandJournal* journal,qxs::ops::Control ctl,std::size_t response_limit){
        const auto* c=contracts.find(call.operation);if(!c||!call.admitted||!limiter)return failure(Status::unsupported_operation);
        const bool write=c->identity.effect!=Effect::read,priv=c->identity.access==Access::private_account;
        if(write!=!call.command_id.empty()||priv!=!call.account_ref.empty()||
            has_double(call.arguments)||!args_valid(*c,call.arguments))return failure(Status::invalid_request);
        if(!mcp_authorized(contracts,*c,policies,*call.admitted,call.principal,call.account_ref))return failure(Status::access_denied);
        auto auth=call.admitted->authorize(call.principal,c->identity,call.account_ref);if(!auth)return failure(auth.error());
        std::string canonical;CommandScope scope;const qxs::db::Control db{ctl.deadline,ctl.stop};
        if(write){
            if(!journal||!auth->account)return failure(Status::unavailable);
            bj::value normalized_args=call.arguments;
            if(!canonicalize(normalized_args))return failure(Status::invalid_request);
            bj::value descriptor=c->tool.descriptor;
            if(!canonicalize(descriptor))return failure(Status::invalid_request);
            canonical=bj::serialize(bj::array{c->identity.id,c->identity.catalog_revision,descriptor,normalized_args});
            scope={call.principal,"bitget","uta-agent-hub",auth->account->id,"live",call.command_id};
            auto old=journal->lookup(scope,canonical,db);if(!old)return failure(old.error());if(*old)return previous((**old).state);
        }
        const auto guards=proof_guards(contracts,*c);
        auto guard=[&](const std::function<bool()>& dispatch){
            if(priv)return policies.authorize_session_dispatch(*call.admitted,call.principal,c->identity,guards,call.account_ref,dispatch);
            return policies.authorize_dispatch(*call.admitted,call.principal,c->identity,call.account_ref,dispatch);
        };
        auto profile=bitget::agent_hub_profile();profile.max_bytes=std::min(profile.max_bytes,response_limit);
        ex::McpClient client(std::move(profile),transport,limiter,"default-egress",guard);
        if(priv){auto secret=bearer(*call.admitted,*auth,contracts.issuer,ctl.deadline);if(!secret)return failure(secret.error());auto set=client.set_bearer(std::move(*secret));if(!set)return failure(set.error().status);}
        auto close=[&]{(void)client.close(ctl.deadline,ctl.stop);};
        auto init=client.initialize(ctl.deadline,ctl.stop);
        if(!init){close();return failure(init.error().status,DeliveryState::not_sent,{},init.error().http_status);}
        auto list=client.discover(ctl.deadline,ctl.stop);
        if(!list){close();return failure(list.error().status,DeliveryState::not_sent,{},list.error().http_status);}
        std::string raw;
        std::optional<bj::object> proven_result;
        if(priv){
            const auto* proof=contracts.find(c->proof_operation);if(!proof||!auth->account){close();return failure(Status::access_denied);}
            // Если вызван сам identity proof, клиент получает именно ответ,
            // в котором проверен UID. Повторный вызов не нужен.
            const bool return_proof=proof==c&&c->proof_arguments==call.arguments;
            auto checked=client.call_tool(proof->tool,c->proof_arguments,ctl.deadline,ctl.stop,return_proof?&raw:nullptr);
            if(!checked||action_result(*proof,*checked)!=Status::ok||!uid_matches(*checked,*c,auth->account->uid)){
                close();return failure(checked?Status::auth_failed:checked.error().status,
                    !return_proof?DeliveryState::not_sent:checked?DeliveryState::response_received:checked.error().delivery,
                    {},checked?200U:checked.error().http_status);
            }
            if(return_proof)proven_result.emplace(std::move(*checked));
        }
        std::optional<CommandAdmission> intent;
        if(write){
            if(!mcp_authorized(contracts,*c,policies,*call.admitted,call.principal,call.account_ref)){close();return failure(Status::access_denied);}
            auto ref=digest(canonical);if(!ref){close();return failure(ref.error());}
            auto started=journal->begin(scope,canonical,db,c->identity.id,*ref,c->identity.catalog_revision,auth->account->uid,auth->account->master);
            if(!started){close();return failure(started.error());}if(!started->dispatch){close();return previous(started->state);}intent=std::move(*started);
        }
        // Даже exception после COMMIT снимает in-process active flag,
        // оставляя durable UNKNOWN_OUTCOME (никогда retry).
        struct FinishOnException {
            CommandJournal* journal;std::optional<CommandAdmission>& intent;
            ~FinishOnException(){if(journal&&intent)(void)journal->finish(intent->ticket,CommandState::unknown_outcome,{});}
        } finish_on_exception{journal,intent};
        auto result=proven_result?ex::McpResult<bj::object>(std::move(*proven_result)):
            client.call_tool(c->tool,call.arguments,ctl.deadline,ctl.stop,&raw);
        auto delivery=result?DeliveryState::response_received:result.error().delivery;
        std::optional<CommandState> command;
        if(intent){
            // ACK/JSON-RPC tool result не доказывает финансовый эффект.
            // Без reviewed read-back external reconciliation, без resend.
            const auto state=delivery==DeliveryState::not_sent?CommandState::not_sent:CommandState::unknown_outcome;
            auto finished=journal->finish(intent->ticket,state,{});command=finished?*finished:CommandState::unknown_outcome;intent.reset();
        }
        close();
        const unsigned http_code=result?200U:result.error().http_status;
        if(!mcp_authorized(contracts,*c,policies,*call.admitted,call.principal,call.account_ref))
            return failure(Status::access_denied,delivery,command,http_code);
        const auto status=result?(write?Status::unknown_outcome:action_result(*c,*result)):
            (command&&*command==CommandState::unknown_outcome?Status::unknown_outcome:result.error().status);
        // Никогда не сериализуем DOM для ответа: сохраняем точные числа,
        // escape sequences и все поля коррелированного upstream JSON-RPC.
        // При schema mismatch/JSON-RPC error RAW также доступен авторизованному
        // клиенту, но не меняет классификацию и durable command state.
        if(raw.empty())return failure(result?Status::protocol_error:status,delivery,command,http_code);
        if(raw.size()>response_limit)return failure(Status::overloaded,delivery,command,http_code);
        auto payload=std::make_shared<ex::Payload>();payload->http_status=http_code;payload->json_valid=true;payload->content_type="application/json";payload->raw=std::move(raw);
        PrivateResult out{};out.result.status=status;out.result.delivery=delivery;out.result.http_status=http_code;out.result.payload=std::move(payload);out.result.attempts=1;out.command_state=command;return out;
    }
}
