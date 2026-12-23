#include "execution/http_response.hpp"
#include "catalog/protocol_contract.hpp"
#include "exchanges/http_policy.hpp"
#include <algorithm>
#include <charconv>
#include <ctime>
#include <limits>

namespace quaxis::gateway::execution {
    namespace {
        using namespace std::chrono_literals;
        namespace bj=boost::json;
        using Ms=std::chrono::milliseconds;
        using Wall=std::chrono::system_clock;
        // Большое значение Retry-After нельзя уменьшить до нашего backoff.
        // Ограничиваем представление безопасным горизонтом ~ 100 лет.
        constexpr auto max_delay=std::chrono::duration_cast<Ms>(std::chrono::hours(24*365*100));
        std::string_view trim(std::string_view s) {
            while(!s.empty()&&(s.front()==' '||s.front()=='\t'))s.remove_prefix(1);
            while(!s.empty()&&(s.back()==' '||s.back()=='\t'))s.remove_suffix(1);
            return s;
        }
        std::string lower(std::string_view s) {
            std::string r(s);
            for(auto& c:r)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
            return r;
        }
        std::optional<TimeSample> time_sample(const OperationIdentity& id,const bj::value& v,
            std::span<const std::pair<std::string,std::string>> headers,
            Clock::time_point start,Clock::time_point end,Wall::time_point ws,Wall::time_point we) {
            const auto server=exchanges::server_time_ms(id,v,headers);
            const auto elapsed=std::chrono::duration_cast<Ms>(end-start);
            const auto wall_elapsed=std::chrono::duration_cast<Ms>(we-ws);
            // Wall clock jump или подозрительный epoch -> не публикуем sample.
            if(!server||*server<946684800000LL||*server>4102444800000LL||elapsed<0ms||
                elapsed>10s||wall_elapsed<elapsed-100ms||wall_elapsed>elapsed+100ms)return {};
            const auto local=std::chrono::duration_cast<Ms>(ws.time_since_epoch()).count();
            if(local<946684800000LL||local>4102444800000LL)return {};
            return TimeSample{*server,*server-local-elapsed.count()/2,elapsed/2+101ms,end};
        }
        bool safe_header(std::string_view s) {
            return s.size()<=1024&&std::ranges::all_of(s,[](char c){return c>=32&&c<=126;});
        }
        bool allowed_header(std::string_view s) {
            return s=="retry-after"||s=="x-bapi-limit"||s=="x-bapi-limit-status"||
                s=="x-bapi-limit-reset-timestamp"||s=="x-gate-ratelimit-requests-remain"||
                s=="x-gate-ratelimit-limit"||s=="x-gate-ratelimit-reset-timestamp"||
                s.starts_with("x-mbx-used-weight-")||s.starts_with("x-mbx-order-count-");
        }
    }
    std::optional<std::chrono::milliseconds> retry_after(std::string_view input,Wall::time_point now) noexcept {
        const auto s=trim(input);if(s.empty()||s.size()>128)return {};
        if(std::ranges::all_of(s,[](char c){return c>='0'&&c<='9';})) {
            std::uint64_t seconds=0;const auto [p,e]=std::from_chars(s.data(),s.data()+s.size(),seconds);
            if(e==std::errc::result_out_of_range)return max_delay;
            if(e!=std::errc{}||p!=s.data()+s.size())return {};
            if(seconds>static_cast<std::uint64_t>(max_delay.count()/1000))return max_delay;
            return Ms(static_cast<Ms::rep>(seconds)*1000);
        }
        // Linux timegm: UTC, независимо от locale TZ. Проверяем roundtrip,
        // чтобы не принимать нормализованные даты вроде 31 февраля.
        if(s.size()!=29||s.substr(25)!=" GMT")return {};
        char buffer[30]{};std::ranges::copy(s,buffer);
        std::tm tm{};const char* end=strptime(buffer,"%a, %d %b %Y %H:%M:%S GMT",&tm);
        if(!end||*end!='\0')return {};
        const auto timestamp=timegm(&tm);if(timestamp<0)return {};
        char checked[30]{};if(std::strftime(checked,sizeof(checked),"%a, %d %b %Y %H:%M:%S GMT",&tm)!=29||s!=checked)return {};
        const auto now_s=std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
        if(timestamp<=now_s)return 0ms;
        // Seconds granularity: ещё 1 s защищает от округления wall time.
        const auto delta=static_cast<std::uint64_t>(timestamp)-static_cast<std::uint64_t>(now_s<0?0:now_s);
        if(delta>=static_cast<std::uint64_t>(max_delay.count()/1000))return max_delay;
        return Ms(static_cast<Ms::rep>(delta+1)*1000);
    }
    Inspected inspect_response(const catalog::ResolvedOperation& op,WireOutcome outcome,
        std::size_t max_bytes,Clock::time_point started,Clock::time_point received,
        Wall::time_point wall_started,Wall::time_point wall_received) {
        Inspected out;
        if(!outcome){
            const auto& e=outcome.error();out.result.status=e.status;out.result.delivery=e.delivery;
            out.result.cause=e.cause;out.result.http_status=e.http_status;out.retry=e.transient;
            if(e.response_limit){
                out.retry=false;
                const auto& identity=op.operation->identity;
                if(e.http_status==0){
                    // Статус достоверно не определён при жёстком лимите: fail closed для Bybit.
                    if(identity.exchange=="bybit"){out.banned=true;out.cooldown=10min;}
                }else{
                    const auto throttle=exchanges::throttle(identity,e.http_status,{});
                    const bool banned=throttle==exchanges::Throttle::blocked;
                    const bool limited=e.http_status==429||throttle==exchanges::Throttle::limited;
                    if(banned){
                        out.banned=true;
                        out.cooldown=e.http_status==418?std::chrono::duration_cast<Ms>(std::chrono::hours(72)):
                            std::chrono::duration_cast<Ms>(10min);
                    }else if(limited){
                        out.cooldown=60s;
                    }
                }
            }
            return out;
        }
        auto& response=*outcome;
        out.result.delivery=DeliveryState::response_received;
        out.result.http_status=response.status;
        // HTTP status and Retry-After remain authoritative without an envelope.
        const bool oversized=response.body.size()>max_bytes;
        auto payload=std::make_shared<Payload>();payload->http_status=response.status;
        if(!oversized)payload->raw=std::move(response.body);
        payload->new_connections=response.new_connections;
        for(const auto& [key,value]:response.headers){
            if(key.size()>128||!safe_header(value))continue;
            const auto name=lower(key);
            if(name=="content-type"&&payload->content_type.empty())payload->content_type=value;
            if(name=="retry-after")if(auto d=retry_after(value,wall_received))
                payload->retry_after=std::max(payload->retry_after.value_or(0ms),*d);
            if(allowed_header(name)&&payload->allowed_headers.size()<64)
                payload->allowed_headers.emplace_back(name,value);
        }
        qxs::JsonLimits limits;limits.max_bytes=max_bytes;
        limits.max_nodes=op.operation->identity.id=="bybit.v5.market.full-ob"?650000U:500000U;
        auto parsed=qxs::parse_json(payload->raw,limits);
        payload->json_valid=parsed.has_value();
        auto c=catalog::classify_response(op.envelope,response.status,parsed?&*parsed:nullptr);
        payload->exchange_code=std::move(c.exchange_code);
        const auto& identity=op.operation->identity;
        if(parsed&&parsed->is_object()){
            const auto field=identity.exchange=="bybit"?"retMsg":
                identity.exchange=="gate"?"message":"msg";
            if(const auto* value=parsed->as_object().if_contains(field);
               value&&value->is_string()&&value->as_string().size()<=4096)
                payload->exchange_message=std::string(value->as_string());
        }
        const auto code=payload->exchange_code.value_or("");
        const auto* rule=op.revision->error(identity.profile,code);
        const auto throttle=exchanges::throttle(identity,response.status,code);
        const bool banned=throttle==exchanges::Throttle::blocked;
        const bool limited=response.status==429||throttle==exchanges::Throttle::limited||
            (rule&&rule->status==Status::rate_limited);
        if(limited||banned){
            out.result.status=limited?Status::rate_limited:Status::upstream_error;
            const auto fallback=banned?10min:60s;
            const auto missing_ban_header=throttle==exchanges::Throttle::blocked&&response.status==418&&!payload->retry_after;
            const auto floor=missing_ban_header?std::chrono::duration_cast<Ms>(std::chrono::hours(72)):
                std::chrono::duration_cast<Ms>(fallback);
            // Даже Retry-After:0 не создаёт retry storm.
            out.cooldown=std::max(floor,payload->retry_after.value_or(0ms));
            payload->retry_after=out.cooldown;
            out.banned=banned;
            out.uid_only=!banned&&response.status!=429&&identity.exchange=="bybit"&&code=="10006";
            out.retry=limited&&!banned;
        }else switch(c.kind){
        case catalog::ResponseKind::success:
            if(!parsed||op.revision->validate_response(identity.id,"success",*parsed)!=catalog::Verdict::valid)
                out.result.status=Status::schema_mismatch;
            else {
                out.result.status=Status::ok;
                payload->server_time=time_sample(identity,*parsed,response.headers,started,received,wall_started,wall_received);
                if(identity.id=="bybit.v5.market.full-ob"){
                    // Extract once from the validated DOM, never parse a large
                    // REST response under the WS scheduler lock.
                    const auto* result=parsed->as_object().if_contains("result");
                    if(result&&catalog::bybit_full_snapshot(*result)){
                        const auto& book=result->as_object();
                        const auto* sym=book.if_contains("s");
                        const auto* u=book.if_contains("u");
                        const auto* seq=book.if_contains("seq");
                        if(sym&&sym->is_string()&&u&&seq){
                            payload->book=Payload::BookVersion{std::string(sym->as_string()),
                                u->to_number<std::uint64_t>(),seq->to_number<std::uint64_t>(),received,
                                std::chrono::duration_cast<Ms>(wall_received.time_since_epoch()).count()};
                        }else out.result.status=Status::schema_mismatch;
                    }else out.result.status=Status::schema_mismatch;
                }
            }
            break;
        case catalog::ResponseKind::exchange_error:
            out.result.status=rule?rule->status:Status::exchange_rejected;
            out.retry=rule&&rule->retryable_read;
            break;
        case catalog::ResponseKind::http_error:
            out.result.status=rule?rule->status:Status::upstream_error;
            out.retry=response.status>=500&&response.status<=599&&
                (!payload->exchange_code||payload->exchange_code==op.envelope.success_code);
            if(rule)out.retry=rule->retryable_read;
            if(response.status==503&&payload->retry_after){out.cooldown=payload->retry_after;}
            break;
        case catalog::ResponseKind::malformed:out.result.status=Status::schema_mismatch;break;
        }
        if(oversized){
            out.result.status=Status::overloaded;
            out.retry=false;
        }else out.result.payload=std::move(payload);
        return out;
    }
}
