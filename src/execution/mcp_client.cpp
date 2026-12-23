#include "execution/mcp_client.hpp"
#include "catalog/advanced_contract.hpp"
#include "catalog/schema.hpp"
#include <qxs/json.hpp>
#include <algorithm>
#include <openssl/crypto.h>
#include <limits>

namespace quaxis::gateway::execution {
    namespace bj=boost::json;
    namespace {
        McpFailure fail(Status s,DeliveryState d=DeliveryState::not_sent,unsigned h=0){return {s,d,h,{}};}
        constexpr auto received=DeliveryState::response_received;
        std::string lower(std::string_view s){std::string r(s);for(auto& c:r)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');return r;}
        bool header_equals(std::string_view a,std::string_view b) noexcept{
            if(a.size()!=b.size())return false;
            for(std::size_t i=0;i<a.size();++i){
                unsigned char x=static_cast<unsigned char>(a[i]),y=static_cast<unsigned char>(b[i]);
                if(x>='A'&&x<='Z')x=static_cast<unsigned char>(x-'A'+'a');
                if(y>='A'&&y<='Z')y=static_cast<unsigned char>(y-'A'+'a');
                if(x!=y)return false;
            }
            return true;
        }
        std::string_view trim(std::string_view s){while(!s.empty()&&(s.front()==' '||s.front()=='\t'))s.remove_prefix(1);while(!s.empty()&&(s.back()==' '||s.back()=='\t'||s.back()=='\r'))s.remove_suffix(1);return s;}
        McpResult<std::optional<std::string>> header(const WireResponse& r,std::string_view name){
            std::optional<std::string> v;for(const auto& [n,x]:r.headers)if(lower(n)==name){if(v)return std::unexpected(fail(Status::protocol_error,received,r.status));v=std::string(trim(x));}return v;
        }
        bool token(std::string_view s){return !s.empty()&&s.size()<=1024&&std::ranges::all_of(s,[](unsigned char c){return c>=0x21&&c<=0x7e;});}
        std::string str(const bj::value* v){return v&&v->is_string()?std::string(v->as_string()):std::string{};}
        bool content_block(const bj::value& value){
            if(!value.is_object())return false;
            const auto& block=value.as_object();
            const auto string_field=[](const bj::object& o,std::string_view key){
                const auto* field=o.if_contains(key);
                return field&&field->is_string();
            };
            const auto type=str(block.if_contains("type"));
            if(type=="text")return string_field(block,"text");
            if(type=="image"||type=="audio")
                return string_field(block,"data")&&string_field(block,"mimeType");
            if(type=="resource_link")return string_field(block,"uri")&&string_field(block,"name");
            if(type!="resource")return false;
            const auto* resource=block.if_contains("resource");
            if(!resource||!resource->is_object())return false;
            const auto& contents=resource->as_object();
            const bool has_text=contents.contains("text"),has_blob=contents.contains("blob");
            return string_field(contents,"uri")&&(has_text!=has_blob)&&
                (has_text?string_field(contents,"text"):string_field(contents,"blob"));
        }
        struct Pending {std::promise<WireOutcome> promise;std::shared_ptr<RateLimiter> limiter;QuotaContext quota;std::uint64_t ticket;std::stop_source stop;};
        // SSE конечного HTTP-ответа: RFC event boundaries, несколько data
        // lines, comments; не исполняем серверные запросы и неизвестные events.
        McpResult<std::vector<std::string>> frames(const WireResponse& r){
            auto h=header(r,"content-type");if(!h||!*h)return std::unexpected(fail(Status::protocol_error,received,r.status));
            auto type=lower(trim(std::string_view(**h).substr(0,(**h).find(';'))));
            if(type=="application/json")return std::vector<std::string>{r.body};
            if(type!="text/event-stream")return std::unexpected(fail(Status::protocol_error,received,r.status));
            std::vector<std::string> out;std::string data,event;std::string_view rest=r.body;
            bool event_id=false;
            std::size_t events=0;
            if(rest.starts_with("\xEF\xBB\xBF"))rest.remove_prefix(3);
            while(!rest.empty()){
                const auto end=rest.find_first_of("\r\n");
                if(end==rest.npos)return std::unexpected(fail(Status::protocol_error,received,r.status));
                const auto line=rest.substr(0,end);
                rest.remove_prefix(end+(rest.substr(end).starts_with("\r\n")?2U:1U));
                if(line.empty()){
                    if(!data.empty()){
                        if((!event.empty()&&event!="message")||++events>256)
                            return std::unexpected(fail(Status::protocol_error,received,r.status));
                        data.pop_back();
                        // Streamable HTTP can prime the stream with an ID and empty data.
                        // It is not a JSON-RPC response or a reason to resend the POST.
                        if(!data.empty()||!event_id)out.push_back(std::move(data));
                        data.clear();
                    }
                    event.clear();
                    event_id=false;
                    continue;
                }
                if(line.front()==':')continue;
                const auto colon=line.find(':');auto key=line.substr(0,colon);auto v=colon==line.npos?std::string_view{}:line.substr(colon+1);if(v.starts_with(' '))v.remove_prefix(1);
                if(key=="data"){data.append(v);data+='\n';}else if(key=="event")event=v;
                else if(key=="id")event_id=!v.empty()&&v.find('\0')==v.npos;
            }
            if(!data.empty()||out.empty())return std::unexpected(fail(Status::protocol_error,received,r.status));
            return out;
        }
    }
    boost::json::value mcp_validation_schema(const bj::value& schema){
        // Вход уже прошёл bounded strict JSON parse. Не изменяем значения
        // const/enum, имена properties, неизвестные keywords или ограничения.
        if(!schema.is_object())return schema;
        bj::object projected;
        for(const auto& item:schema.as_object()){
            const std::string_view key=item.key();const auto& value=item.value();
            if(key=="default"||(key=="examples"&&value.is_array()))continue;
            if(key=="properties"&&value.is_object()){
                bj::object properties;
                for(const auto& property:value.as_object())properties.emplace(property.key(),mcp_validation_schema(property.value()));
                projected.emplace(item.key(),std::move(properties));
            }else if(key=="items"||key=="additionalProperties"||key=="not"){
                projected.emplace(item.key(),mcp_validation_schema(value));
            }else if((key=="prefixItems"||key=="allOf"||key=="anyOf"||key=="oneOf")&&value.is_array()){
                bj::array alternatives;for(const auto& child:value.as_array())alternatives.push_back(mcp_validation_schema(child));
                projected.emplace(item.key(),std::move(alternatives));
            }else projected.emplace(item.key(),value);
        }
        return projected;
    }
    McpClient::McpClient(McpProfile p,Transport& t,std::shared_ptr<RateLimiter> l,std::string egress,DispatchGuard guard)
        :guard_(std::move(guard)),profile_(std::move(p)),transport_(t),limiter_(std::move(l)),quota_{profile_.exchange,"live",std::move(egress),{},{},{},{},{}}{}
    McpResult<void> McpClient::set_bearer(qxs::crypto::Secret value){
        std::scoped_lock lock(mutex_);auto bytes=value.view();
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        if(text.empty()||text.size()>8192||!std::ranges::all_of(text,[](unsigned char c){return c>=0x21&&c<=0x7e;}))return std::unexpected(fail(Status::invalid_request));
        if(initialized_)return std::unexpected(fail(Status::config_error));
        bearer_=std::move(value);bearer_required_=true;return {};
    }
    void McpClient::invalidate() noexcept {initialized_=false;invalidated_=true;tools_.clear();version_.clear();session_.clear();}
    McpResult<WireResponse> McpClient::send(catalog::Method method,std::string body,Clock::time_point end,std::stop_token stop){
        if(!limiter_||profile_.origin.empty()||profile_.path.empty()||profile_.rates.empty()||body.size()>profile_.max_bytes)return std::unexpected(fail(Status::config_error));
        if(stop.stop_requested()||Clock::now()>=end)return std::unexpected(fail(Status::timeout));
        auto state=std::make_shared<Pending>();state->limiter=limiter_;state->quota=quota_;auto future=state->promise.get_future();
        std::stop_callback cancel(stop,[state]{state->stop.request_stop();});
        catalog::PreparedHttp p{};p.identity={"mcp.internal",profile_.exchange,profile_.profile,profile_.revision,Environment::live,OperationKind::mcp,Access::public_data,Effect::read,false};
        p.method=method;p.origin=profile_.origin;p.path=profile_.path;p.body=std::move(body);if(method==catalog::Method::post)p.content_type="application/json";
        p.headers.emplace_back("Accept","application/json, text/event-stream");if(!version_.empty())p.headers.emplace_back("MCP-Protocol-Version",version_);if(!session_.empty())p.headers.emplace_back("Mcp-Session-Id",session_);
        if(bearer_){const auto bytes=bearer_->view();p.headers.emplace_back("Authorization","Bearer "+std::string(reinterpret_cast<const char*>(bytes.data()),bytes.size()));}
        struct CleanHeader {catalog::PreparedHttp& p;~CleanHeader(){for(auto& [n,v]:p.headers)if(n=="Authorization")OPENSSL_cleanse(v.data(),v.size());}} clean{p};
        auto reservation=limiter_->reserve_live(quota_,profile_.rates);if(!reservation)return std::unexpected(fail(Status::config_error));if(!reservation->admitted)return std::unexpected(fail(Status::rate_limited));state->ticket=reservation->ticket;
        // Линеаризация revoke и admission, как у private REST. Lock не
        // удерживается во время ожидания HTTP completion.
        std::expected<void,WireFailure> admission=std::unexpected(WireFailure{Status::access_denied});
        auto dispatch=[&]{
            if(stop.stop_requested()||Clock::now()>=end){admission=std::unexpected(WireFailure{Status::timeout});return false;}
            admission=transport_.send(p,end,state->stop.get_token(),[state](WireOutcome r){
                // Publish even for a late completion after caller cancellation.
                if(r&&r->status==429){
                    std::chrono::milliseconds delay{60000};
                    const auto wall=std::chrono::system_clock::now();
                    for(const auto& [key,value]:r->headers){
                        if(header_equals(key,"retry-after"))
                            if(auto d=retry_after(value,wall))delay=std::max(delay,*d);
                    }
                    const auto until=Clock::now()+delay;
                    if(!state->limiter->block_ticket_live(state->ticket,until,catalog::Scope::ip))
                        (void)state->limiter->block_live(state->quota,until);
                }
                (void)state->limiter->complete_live(state->ticket);
                state->promise.set_value(std::move(r));
            });
            return admission.has_value();
        };
        const bool sent=guard_?guard_(dispatch):dispatch();
        if(!sent){(void)limiter_->complete_live(state->ticket);return std::unexpected(fail(admission?Status::internal_error:admission.error().status,admission?DeliveryState::possibly_sent:admission.error().delivery));}
        if(future.wait_until(end)!=std::future_status::ready){state->stop.request_stop();return std::unexpected(fail(Status::timeout,DeliveryState::possibly_sent));}
        auto outcome=future.get();if(!outcome)return std::unexpected(fail(outcome.error().status,outcome.error().delivery));
        if(outcome->status==401||outcome->status==403){invalidate();bearer_.reset();return std::unexpected(fail(outcome->status==401?Status::auth_required:Status::access_denied,received,outcome->status));}
        if(outcome->status==429)return std::unexpected(fail(Status::rate_limited,received,429));
        if(outcome->status==404&&!session_.empty()){
            invalidate();
            return std::unexpected(fail(Status::upstream_error,received,404));
        }
        if(outcome->body.size()>profile_.max_bytes)return std::unexpected(fail(Status::overloaded,received,outcome->status));
        return std::move(*outcome);
    }
    McpResult<bj::object> McpClient::request(std::string_view method,bj::object params,Clock::time_point end,std::stop_token stop,std::string* raw_reply){
        if(raw_reply)raw_reply->clear();
        if(next_==std::numeric_limits<std::uint64_t>::max())return std::unexpected(fail(Status::overloaded));
        const auto id=std::to_string(next_++);bj::object message{{"jsonrpc","2.0"},{"id",id},{"method",bj::string(method)},{"params",std::move(params)}};
        auto wire=send(catalog::Method::post,bj::serialize(message),end,stop);if(!wire)return std::unexpected(wire.error());
        if(wire->status!=200)return std::unexpected(fail(Status::upstream_error,received,wire->status));
        auto sid=header(*wire,"mcp-session-id");if(!sid||(*sid&&!token(**sid))||(*sid&&!session_.empty()&&**sid!=session_)||(*sid&&session_.empty()&&method!="initialize")){invalidate();return std::unexpected(fail(Status::protocol_error,received,200));}
        if(*sid)session_=**sid;
        auto messages=frames(*wire);if(!messages)return std::unexpected(messages.error());
        std::optional<bj::object> result;std::optional<McpFailure> rpc_error;
        // Не публикуем RAW до проверки всех сообщений: повторный ответ,
        // чужой ID или malformed frame отменяет однозначность корреляции.
        const std::string* correlated=nullptr;
        for(const auto& raw:*messages){
            auto parsed=qxs::parse_json(raw);if(!parsed||!parsed->is_object())return std::unexpected(fail(Status::protocol_error,received,200));
            const auto& o=parsed->as_object();auto kind=catalog::classify_mcp_response(id,*parsed);
            if(kind==catalog::McpFrame::error){if(result||rpc_error)return std::unexpected(fail(Status::protocol_error,received,200));auto e=fail(Status::exchange_rejected,received,200);const auto& code=o.at("error").as_object().at("code");if(code.is_int64())e.rpc_error=code.as_int64();rpc_error=e;correlated=&raw;continue;}
            if(kind==catalog::McpFrame::result){if(result||rpc_error||!o.at("result").is_object())return std::unexpected(fail(Status::protocol_error,received,200));result=o.at("result").as_object();correlated=&raw;continue;}
            // Только уведомления, не JSON-RPC requests от сервера. Любой
            // неизвестный response ID означает потерю корреляции.
            const auto* notification_params=o.if_contains("params");
            if(o.contains("id")||o.contains("result")||o.contains("error")||
                (notification_params&&!notification_params->is_object())||
                str(o.if_contains("jsonrpc"))!="2.0"||
                !str(o.if_contains("method")).starts_with("notifications/"))
                return std::unexpected(fail(Status::protocol_error,received,200));
            if(str(o.if_contains("method"))=="notifications/tools/list_changed"){invalidated_=true;tools_.clear();}
        }
        if(raw_reply&&correlated)*raw_reply=*correlated;
        if(rpc_error)return std::unexpected(*rpc_error);
        if(!result)return std::unexpected(fail(Status::protocol_error,received,200));
        return std::move(*result);
    }
    McpResult<std::string> McpClient::initialize(Clock::time_point end,std::stop_token stop){
        std::scoped_lock lock(mutex_);if(initialized_)return version_;invalidate();
        if(bearer_required_&&!bearer_)return std::unexpected(fail(Status::auth_required));
        if(profile_.versions.empty())return std::unexpected(fail(Status::config_error));
        auto edition=catalog::mcp_edition(profile_.versions.front());if(!edition||edition->lifecycle!=catalog::McpLifecycle::initialized_session)return std::unexpected(fail(Status::unsupported_operation));
        auto r=request("initialize",{{"protocolVersion",profile_.versions.front()},{"capabilities",bj::object{}},{"clientInfo",bj::object{{"name","QXSGateway"},{"version","1"}}}},end,stop);
        if(!r){invalidate();return std::unexpected(r.error());}
        const auto version=str(r->if_contains("protocolVersion"));const auto* caps=r->if_contains("capabilities");const auto* info=r->if_contains("serverInfo");
        edition=catalog::mcp_edition(version);
        if(!edition||edition->lifecycle!=catalog::McpLifecycle::initialized_session||std::ranges::find(profile_.versions,version)==profile_.versions.end()||!caps||!caps->is_object()||!caps->as_object().contains("tools")||!caps->as_object().at("tools").is_object()||!info||!info->is_object()||str(info->as_object().if_contains("name")).empty()||str(info->as_object().if_contains("version")).empty()){invalidate();return std::unexpected(fail(Status::unsupported_operation,received,200));}
        version_=version;auto ack=send(catalog::Method::post,R"({"jsonrpc":"2.0","method":"notifications/initialized"})",end,stop);
        if(!ack||ack->status!=202||!ack->body.empty()){auto error=ack?fail(Status::protocol_error,received,ack->status):ack.error();invalidate();return std::unexpected(error);}
        initialized_=true;return version_;
    }
    McpResult<std::vector<bj::object>> McpClient::discover(Clock::time_point end,std::stop_token stop){
        std::scoped_lock lock(mutex_);if(!initialized_)return std::unexpected(fail(Status::auth_required));
        tools_.clear();invalidated_=false;std::vector<bj::object> out;std::set<std::string,std::less<>> seen,cursors;std::string cursor;std::size_t bytes=0;
        for(std::size_t page=0;page<profile_.max_pages;++page){
            bj::object params;if(!cursor.empty())params["cursor"]=cursor;auto r=request("tools/list",std::move(params),end,stop);if(!r){invalidated_=true;return std::unexpected(r.error());}
            if(invalidated_)return std::unexpected(fail(Status::resync_required,received,200));
            const auto* list=r->if_contains("tools");if(!list||!list->is_array()){invalidated_=true;return std::unexpected(fail(Status::schema_mismatch,received,200));}
            for(const auto& value:list->as_array()){
                if(!value.is_object()){invalidated_=true;return std::unexpected(fail(Status::schema_mismatch,received,200));}const auto& t=value.as_object();auto n=str(t.if_contains("name"));const auto* input=t.if_contains("inputSchema");
                bytes+=bj::serialize(t).size();if(n.empty()||n.size()>256||!input||!input->is_object()||str(input->as_object().if_contains("type"))!="object"||!seen.emplace(n).second||seen.size()>profile_.max_tools||bytes>profile_.max_bytes){invalidated_=true;return std::unexpected(fail(Status::schema_mismatch,received,200));}out.push_back(t);
            }
            auto next=r->if_contains("nextCursor");if(!next){for(const auto& t:out)tools_.emplace(str(t.if_contains("name")),t);return out;}
            if(!next->is_string()||next->as_string().empty()||next->as_string().size()>4096){invalidated_=true;return std::unexpected(fail(Status::schema_mismatch,received,200));}cursor=std::string(next->as_string());if(!cursors.emplace(cursor).second){invalidated_=true;return std::unexpected(fail(Status::protocol_error,received,200));}
        }
        invalidated_=true;return std::unexpected(fail(Status::overloaded,received,200));
    }
    McpResult<bj::object> McpClient::call_tool(const McpApprovedTool& approved,const bj::object& args,Clock::time_point end,std::stop_token stop,std::string* raw_reply){
        std::scoped_lock lock(mutex_);if(raw_reply)raw_reply->clear();const auto name=str(approved.descriptor.if_contains("name"));auto it=tools_.find(name);
        // Только явно проверенный локальный descriptor, никогда не readOnlyHint.
        if(!initialized_||invalidated_||it==tools_.end()||it->second!=approved.descriptor)return std::unexpected(fail(Status::access_denied));
        catalog::Documents docs{{"input.json",mcp_validation_schema(it->second.at("inputSchema"))}};if(auto output=it->second.if_contains("outputSchema"))docs.emplace("output.json",mcp_validation_schema(*output));
        auto schemas=catalog::Schemas::compile(std::move(docs));if(!schemas||schemas->validate("input.json",args)!=catalog::Verdict::valid)return std::unexpected(fail(Status::invalid_request));
        auto r=request("tools/call",{{"name",name},{"arguments",args}},end,stop,raw_reply);
        if(!r){
            if(r.error().status==Status::protocol_error){invalidated_=true;tools_.clear();}
            return r;
        }
        const auto* content=r->if_contains("content");const auto* error=r->if_contains("isError");
        if(!content||!content->is_array()||!std::ranges::all_of(content->as_array(),content_block)||
            (error&&!error->is_bool()))return std::unexpected(fail(Status::schema_mismatch,received,200));
        if(error&&error->as_bool())return std::unexpected(fail(Status::exchange_rejected,received,200));
        if(schemas->contains("output.json")){const auto* value=r->if_contains("structuredContent");if(!value||schemas->validate("output.json",*value)!=catalog::Verdict::valid)return std::unexpected(fail(Status::schema_mismatch,received,200));}
        return r;
    }
    McpResult<void> McpClient::close(Clock::time_point end,std::stop_token stop){
        std::scoped_lock lock(mutex_);if(session_.empty()){invalidate();return {};}
        auto r=send(catalog::Method::delete_,{},end,stop);invalidate();if(!r)return std::unexpected(r.error());if(r->status!=200&&r->status!=202&&r->status!=204&&r->status!=405)return std::unexpected(fail(Status::upstream_error,received,r->status));return {};
    }
}
