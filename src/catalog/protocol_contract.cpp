#include "catalog/protocol_contract.hpp"
#include <algorithm>
#include <limits>
#include <new>
#include <set>

namespace quaxis::gateway::catalog
{
    namespace {
        namespace bj=boost::json;
        std::string_view sv(const bj::string& s) noexcept { return {s.data(),s.size()}; }
        const bj::value* field(const bj::value& v,std::string_view key) {
            return v.is_object()?v.as_object().if_contains(bj::string_view(key.data(),key.size())):nullptr;
        }
        bool eq(const bj::value* v,std::string_view expected) {
            return v && v->is_string() && sv(v->as_string())==expected;
        }
        bool numeric_eq(const bj::value* v,std::uint64_t n) {
            return v && ((v->is_uint64() && v->as_uint64()==n) ||
                (v->is_int64() && v->as_int64()>=0 && static_cast<std::uint64_t>(v->as_int64())==n));
        }
        bool integer(const bj::value* v) { return v && (v->is_int64() || v->is_uint64()); }
        bool str(const bj::value* v) { return v && v->is_string(); }
        bool obj(const bj::value* v) { return v && v->is_object(); }
        bool arr(const bj::value* v) { return v && v->is_array(); }
        bool positive_integer(const bj::value* v) {
            return v && ((v->is_int64() && v->as_int64()>0) ||
                (v->is_uint64() && v->as_uint64()>0));
        }
        // Limited depth5 — не delta и не произвольный массив объектов.
        // Проверяем форму; не преобразуем финансовые строки в double.
        bool depth5_side(const bj::value* v) {
            return arr(v) && v->as_array().size()<=5 &&
                std::ranges::all_of(v->as_array(),[](const auto& level){
                    if(!level.is_array() || level.as_array().size()!=2)return false;
                    return std::ranges::all_of(level.as_array(),[](const auto& item){
                        return item.is_string() && !item.as_string().empty();
                    });
                });
        }
        bool boolean(const bj::value* v) { return v && v->is_bool(); }
        bool upper(char c) { return (c>='A' && c<='Z') || (c>='0' && c<='9'); }
        bool symbol_ok(std::string_view symbol,SymbolFormat format) {
            // Консервативный baseline: только ASCII пары, не произвольный
            // URL/topic. Новые форматы вводятся после review инструмента.
            if (symbol.empty() || symbol.size()>64) return false;
            if (format==SymbolFormat::upper_alnum) return std::ranges::all_of(symbol,upper);
            const char sep=format==SymbolFormat::upper_dash_pair?'-':'_';
            const auto split=symbol.find(sep);
            return split!=symbol.npos && split>0 && split+1<symbol.size() &&
                std::ranges::all_of(symbol.substr(0,split),upper) &&
                std::ranges::all_of(symbol.substr(split+1),upper);
        }
        std::string lower(std::string_view s) {
            std::string out(s);
            for (char& c:out) if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
            return out;
        }
        bool valid_profile(const ProtocolProfile& p) {
            if (!valid_identifier(p.id) || p.source.size()>2048 || !p.source.starts_with("https://") ||
                p.endpoint.size()>512 || (p.environment!=Environment::live && p.environment!=Environment::demo) ||
                (p.access!=Access::public_data && p.access!=Access::private_account)) return false;
            if (!p.provisioned_path.empty()) {
                return p.endpoint.empty() && p.protocol!=Protocol::fix && p.protocol!=Protocol::mcp &&
                    p.access==Access::private_account && p.provisioned_path.starts_with('/') &&
                    p.provisioned_path.find("..") == std::string::npos &&
                    std::ranges::all_of(p.provisioned_path,[](char c){return upper(c) || (c>='a'&&c<='z') || c=='/' || c=='-';});
            }
            // Endpoint приходит исключительно из статического trust. Даже
            // доверенный профиль не должен иметь userinfo/query/fragment.
            const auto scheme=p.protocol==Protocol::fix?"tcp+tls://":p.protocol==Protocol::mcp?"https://":"wss://";
            return p.endpoint.starts_with(scheme) && p.endpoint.size()>std::string_view(scheme).size() &&
                std::ranges::all_of(p.endpoint,[](char c){return c>' ' && c<'~' && c!='@' && c!='?' && c!='#' && c!='\\';});
        }
        bool public_stream(const ProtocolProfile& p) {
            return p.protocol==Protocol::websocket_stream && p.auth==SessionAuth::none &&
                p.access==Access::public_data && (p.encoding==FrameEncoding::json || p.encoding==FrameEncoding::gzip_json ||
                    (p.encoding==FrameEncoding::json_sbe && p.sbe_frame && p.binary_decoder));
        }
        auto invalid() { return std::unexpected(ProtocolIssue::invalid_catalog); }
        bool same_identity(const OperationIdentity& a,const OperationIdentity& b) {
            return a.id==b.id && a.exchange==b.exchange && a.profile==b.profile && a.environment==b.environment &&
                a.kind==b.kind && a.access==b.access && a.effect==b.effect && a.cacheable==b.cacheable;
        }
        bj::object bitget_arg(const PreparedStream& r) {
            return {{"instType",r.instrument_type},{"topic",r.rule.channel},{"symbol",r.symbol}};
        }
        bool bg_arg(const bj::value* v,const PreparedStream& r) {
            return obj(v) && eq(field(*v,"instType"),r.instrument_type) && eq(field(*v,"topic"),r.rule.channel) &&
                eq(field(*v,"symbol"),r.symbol);
        }
        std::string_view verb(StreamCommand command) { return command==StreamCommand::subscribe?"subscribe":"unsubscribe"; }
        FrameKind data_kind(const PreparedStream& r) { return r.rule.data==StreamData::snapshot?FrameKind::snapshot:FrameKind::event; }
    }
    std::expected<ProtocolCatalog,ProtocolIssue> ProtocolCatalog::compile(std::string_view exchange,
        std::string_view revision,const ProtocolTrust& trust,const bj::value& doc) {
        try {
            if (!valid_identifier(exchange) || !valid_identifier(revision) || !doc.is_object() || doc.as_object().size()!=3 ||
                !arr(field(doc,"profiles")) || !arr(field(doc,"streams")) || !arr(field(doc,"rpcs")) || trust.profiles.size()>128 || trust.streams.size()>4096 || trust.rpcs.size()>4096) return invalid();
            const auto& profiles=field(doc,"profiles")->as_array();
            const auto& streams=field(doc,"streams")->as_array();
            const auto& rpcs=field(doc,"rpcs")->as_array();
            if (profiles.size()!=trust.profiles.size() || streams.size()!=trust.streams.size() || rpcs.size()!=trust.rpcs.size()) return invalid();
            ProtocolCatalog result;
            QuotaDefinitions quotas;
            for (const auto& value:profiles) {
                if (!value.is_string()) return invalid();
                const auto id=sv(value.as_string()); const auto it=trust.profiles.find(id);
                if (it==trust.profiles.end() || it->second.id!=id || !valid_profile(it->second) || !valid_advanced_profile(it->second) ||
                    !quotas.add(it->second.quotas) || !result.profiles_.emplace(it->first,it->second).second) return invalid();
            }
            for (const auto& value:streams) {
                if (!value.is_object() || value.as_object().size()!=3 || !str(field(value,"id")) ||
                    !str(field(value,"profile")) || !str(field(value,"channel"))) return invalid();
                auto id=std::string(sv(field(value,"id")->as_string()));
                const auto it=trust.streams.find(id);
                if (!valid_identifier(id) || !id.starts_with(std::string(exchange)+".") || it==trust.streams.end() ||
                    !eq(field(value,"profile"),it->second.profile) || !eq(field(value,"channel"),it->second.channel) ||
                    !it->second.source.starts_with("https://")) return invalid();
                const auto* p=result.profile(it->second.profile);
                if (!p || !public_stream(*p) || !quota_plan(p->quotas,QuotaAction::connect) ||
                    !quota_plan(p->quotas,QuotaAction::subscribe) || !quota_plan(p->quotas,QuotaAction::unsubscribe)) return invalid();
                StreamDescriptor d{{id,std::string(exchange),p->id,std::string(revision),p->environment,
                    OperationKind::websocket_subscription,Access::public_data,Effect::read,false},it->second};
                if (!result.streams_.emplace(std::move(id),std::move(d)).second) return invalid();
            }
            for (const auto& value:rpcs) {
                if (!value.is_object() || value.as_object().size()!=3 || !str(field(value,"id")) ||
                    !str(field(value,"profile")) || !str(field(value,"method"))) return invalid();
                auto id=std::string(sv(field(value,"id")->as_string()));
                const auto it=trust.rpcs.find(id);
                if (!valid_identifier(id) || !id.starts_with(std::string(exchange)+".") || it==trust.rpcs.end() ||
                    result.stream(id) || !eq(field(value,"profile"),it->second.profile) ||
                    !eq(field(value,"method"),it->second.method) || !it->second.source.starts_with("https://") ||
                    it->second.wire!=RpcWire::binance_time || it->second.method!="time" || it->second.request_weight!=1) return invalid();
                const auto* p=result.profile(it->second.profile);
                if (!p || p->protocol!=Protocol::websocket_rpc || p->encoding!=FrameEncoding::json ||
                    p->auth!=SessionAuth::none || p->access!=Access::public_data ||
                    !quota_plan(p->quotas,QuotaAction::connect) || !quota_plan(p->quotas,QuotaAction::rpc)) return invalid();
                RpcDescriptor d{{id,std::string(exchange),p->id,std::string(revision),p->environment,
                    OperationKind::websocket_rpc,Access::public_data,Effect::read,false},it->second};
                if (!result.rpcs_.emplace(std::move(id),std::move(d)).second) return invalid();
            }
            return result;
        } catch (const std::bad_alloc&) { return std::unexpected(ProtocolIssue::resource_limit); }
    }
    const ProtocolProfile* ProtocolCatalog::profile(std::string_view id) const {
        const auto it=profiles_.find(id); return it==profiles_.end()?nullptr:&it->second;
    }
    const StreamDescriptor* ProtocolCatalog::stream(std::string_view id) const {
        const auto it=streams_.find(id); return it==streams_.end()?nullptr:&it->second;
    }
    const RpcDescriptor* ProtocolCatalog::rpc(std::string_view id) const {
        const auto it=rpcs_.find(id); return it==rpcs_.end()?nullptr:&it->second;
    }
    bool ProtocolCatalog::compatible_with(const ProtocolCatalog& previous) const {
        if (profiles_!=previous.profiles_ || streams_.size()!=previous.streams_.size() || rpcs_.size()!=previous.rpcs_.size()) return false;
        for (const auto& [id,old]:previous.streams_) {
            const auto* now=stream(id);
            if (!now || !same_identity(now->identity,old.identity) || now->rule!=old.rule) return false;
        }
        for (const auto& [id,old]:previous.rpcs_) {
            const auto* now=rpc(id);
            if (!now || !same_identity(now->identity,old.identity) || now->rule!=old.rule) return false;
        }
        return true;
    }
    std::expected<PreparedRpc,ProtocolIssue> prepare_rpc(const ProtocolCatalog& catalog,
        std::string_view operation,const bj::value& params,std::uint64_t request_id) {
        try {
            const auto* d=catalog.rpc(operation);
            if (!d) return std::unexpected(ProtocolIssue::unsupported);
            const auto* p=catalog.profile(d->identity.profile);
            if (!p || p->auth!=SessionAuth::none || p->access!=Access::public_data ||
                p->protocol!=Protocol::websocket_rpc || d->rule.wire!=RpcWire::binance_time)
                return std::unexpected(ProtocolIssue::unsupported);
            if (!params.is_object() || !params.as_object().empty()) return std::unexpected(ProtocolIssue::invalid_params);
            if (!request_id || request_id>9007199254740991ULL) return std::unexpected(ProtocolIssue::invalid_context);
            auto id=std::to_string(request_id);
            auto message=bj::serialize(bj::object{{"id",id},{"method",d->rule.method}});
            auto quota=quota_plan(p->quotas,QuotaAction::rpc);
            if (!quota) return std::unexpected(quota.error()==QuotaIssue::memory_limit?ProtocolIssue::resource_limit:ProtocolIssue::unsupported);
            return PreparedRpc{d->identity,*p,d->rule,std::move(id),std::move(message),std::move(*quota)};
        } catch (const std::bad_alloc&) { return std::unexpected(ProtocolIssue::resource_limit); }
    }
    RpcFrame classify_rpc_frame(const PreparedRpc& r,const bj::value& v) {
        if (!v.is_object()) return RpcFrame::malformed;
        if (!eq(field(v,"id"),r.request_id)) return RpcFrame::unrelated;
        const auto* status=field(v,"status");
        if (!integer(status)) return RpcFrame::malformed;
        const auto* result=field(v,"result"); const auto* error=field(v,"error");
        if (numeric_eq(status,200)) {
            if (error || !obj(result)) return RpcFrame::malformed;
            const auto* time=field(*result,"serverTime");
            return integer(time) && (time->is_uint64()?time->as_uint64()>0:time->as_int64()>0)?RpcFrame::success:RpcFrame::malformed;
        }
        const auto n=status->is_uint64()?status->as_uint64():status->as_int64()<0?0ULL:static_cast<std::uint64_t>(status->as_int64());
        return n>=400 && n<=599 && !result && obj(error) && integer(field(*error,"code")) && str(field(*error,"msg"))?
            RpcFrame::error:RpcFrame::malformed;
    }
    std::expected<PreparedStream,ProtocolIssue> prepare_stream(const ProtocolCatalog& catalog,
        std::string_view operation,const bj::value& params,StreamCommand command,StreamContext context) {
        try {
            const auto* d=catalog.stream(operation);
            if (!d) return std::unexpected(ProtocolIssue::unsupported);
            const auto* p=catalog.profile(d->identity.profile);
            if (!p || !public_stream(*p)) return std::unexpected(ProtocolIssue::unsupported);
            const auto* symbol=field(params,"symbol");
            const bool binary=p->encoding==FrameEncoding::json_sbe;
            if (!symbol || !symbol->is_string() || params.as_object().size()!=(binary?2U:1U) ||
                !symbol_ok(sv(symbol->as_string()),d->rule.symbol_format)) return std::unexpected(ProtocolIssue::invalid_params);
            // 2^53-1 — совместимый с JSON consumers верхний предел ID,
            // не биржевая квота. Повтор ID/epoch контролирует менеджер.
            if (context.request_id==0 || context.request_id>9007199254740991ULL ||
                (command!=StreamCommand::subscribe && command!=StreamCommand::unsubscribe) ||
                (d->rule.wire==StreamWire::gate_channel && context.utc_seconds<=0)) return std::unexpected(ProtocolIssue::invalid_context);
            PreparedStream r{d->identity,*p,d->rule,command,std::string(sv(symbol->as_string())),{},
                std::to_string(context.request_id),{},context.request_id};
            if(binary){
                const auto* category=field(params,"instrument_type");
                if(d->rule.wire!=StreamWire::bitget_args || !(eq(category,"spot")||eq(category,"usdt-futures")||eq(category,"coin-futures")||eq(category,"usdc-futures")))
                    return std::unexpected(ProtocolIssue::invalid_params);
                r.instrument_type=std::string(sv(category->as_string()));
            }
            const auto op=std::string(verb(command));
            bj::object msg;
            switch (r.rule.wire) {
            case StreamWire::bitget_args:
                r.topic=r.rule.channel; msg={{"op",op},{"args",bj::array{bitget_arg(r)}}}; break;
            case StreamWire::binance_stream:
                r.topic=lower(r.symbol)+"@"+r.rule.channel;
                msg={{"method",command==StreamCommand::subscribe?"SUBSCRIBE":"UNSUBSCRIBE"},
                    {"params",bj::array{r.topic}},{"id",r.request_id}}; break;
            case StreamWire::bingx_data_type:
                r.topic=r.symbol+"@"+r.rule.channel;
                msg={{"id",r.request_id},{"reqType",command==StreamCommand::subscribe?"sub":"unsub"},{"dataType",r.topic}}; break;
            case StreamWire::bybit_args:
                r.topic=r.rule.channel+"."+r.symbol;
                msg={{"req_id",r.request_id},{"op",op},{"args",bj::array{r.topic}}}; break;
            case StreamWire::gate_channel:
                r.topic=r.rule.channel;
                msg={{"time",context.utc_seconds},{"id",r.numeric_id},{"channel",r.topic},{"event",op},{"payload",bj::array{r.symbol}}}; break;
            default: return std::unexpected(ProtocolIssue::unsupported);
            }
            auto quota=quota_plan(p->quotas,command==StreamCommand::subscribe?QuotaAction::subscribe:QuotaAction::unsubscribe);
            if (!quota) return std::unexpected(quota.error()==QuotaIssue::memory_limit?ProtocolIssue::resource_limit:ProtocolIssue::unsupported);
            r.quota=std::move(*quota);
            r.message=bj::serialize(msg); return r;
        } catch (const std::bad_alloc&) { return std::unexpected(ProtocolIssue::resource_limit); }
    }
    FrameKind classify_stream_frame(const PreparedStream& r,const bj::value& v) {
        if (!v.is_object()) return FrameKind::malformed;
        const auto* id=field(v,"id"); const auto* code=field(v,"code");
        const auto* event=field(v,"event"); const auto* data=field(v,"data");
        const auto op=verb(r.command);
        switch (r.rule.wire) {
        case StreamWire::bitget_args:
            if (!bg_arg(field(v,"arg"),r)) return FrameKind::unrelated;
            if (eq(event,op)) return code?FrameKind::malformed:FrameKind::ack;
            if (eq(event,"error")) return FrameKind::nack;
            if(r.profile.encoding==FrameEncoding::json_sbe)return FrameKind::malformed;
            if (eq(field(v,"action"),"snapshot")) return arr(data) && !data->as_array().empty() &&
                std::ranges::all_of(data->as_array(),[](const auto& x){return x.is_object() && str(field(x,"lastPrice"));})?data_kind(r):FrameKind::malformed;
            return FrameKind::unrelated;
        case StreamWire::binance_stream:
            if (id) {
                if (!eq(id,r.request_id)) return FrameKind::unrelated;
                if (integer(code)) return FrameKind::nack;
                const auto* result=field(v,"result");
                return result && result->is_null()?FrameKind::ack:FrameKind::malformed;
            }
            // Используем документированный /stream (combined), а не
            // неявное переключение на raw mode. Оба идентификатора важны.
            if (!eq(field(v,"stream"),r.topic)) return FrameKind::unrelated;
            if (!obj(data) || !eq(field(*data,"s"),r.symbol)) return FrameKind::malformed;
            return integer(field(*data,"u")) && str(field(*data,"b")) && str(field(*data,"B")) &&
                str(field(*data,"a")) && str(field(*data,"A"))?data_kind(r):FrameKind::malformed;
        case StreamWire::bingx_data_type:
            if (id) {
                if (!eq(id,r.request_id)) return FrameKind::unrelated;
                if (integer(code) && !numeric_eq(code,0)) return FrameKind::nack;
                const auto* topic=field(v,"dataType");
                // Live capture (2026-12-11): успешный ACK BingX содержит
                // string id, code=0, msg="", dataType="", data=null.
                // Пустой topic в ACK означает отсутствие echo, а не
                // рыночные данные. Корреляция остаётся по точному ID
                // текущей команды; непустой topic обязан совпадать.
                // Для snapshot ниже по-прежнему требуется точный topic.
                if ((topic && !eq(topic,"") && !eq(topic,r.topic)) ||
                    (data && !data->is_null())) return FrameKind::malformed;
                return numeric_eq(code,0)?FrameKind::ack:FrameKind::malformed;
            }
            if (!eq(field(v,"dataType"),r.topic)) return FrameKind::unrelated;
            // Для выбранного 500 ms limited-depth контракта push содержит
            // code, top-level ts и два массива пар price/quantity. Пустая
            // сторона допустима; неизвестный topic и delta не заменяют снимок.
            return numeric_eq(code,0) && positive_integer(field(v,"ts")) && obj(data) &&
                depth5_side(field(*data,"bids")) && depth5_side(field(*data,"asks"))?data_kind(r):FrameKind::malformed;
        case StreamWire::bybit_args:
            if (const auto* req=field(v,"req_id")) {
                if (!eq(req,r.request_id) || !eq(field(v,"op"),op)) return FrameKind::unrelated;
                const auto* success=field(v,"success");
                return boolean(success)?(success->as_bool()?FrameKind::ack:FrameKind::nack):FrameKind::malformed;
            }
            if (!eq(field(v,"topic"),r.topic)) return FrameKind::unrelated;
            return eq(field(v,"type"),"snapshot") && obj(data) && eq(field(*data,"symbol"),r.symbol) &&
                str(field(*data,"lastPrice"))?data_kind(r):FrameKind::malformed;
        case StreamWire::gate_channel:
            if (!eq(field(v,"channel"),r.topic)) return FrameKind::unrelated;
            if (id && eq(event,op)) {
                if (!numeric_eq(id,r.numeric_id)) return FrameKind::unrelated;
                const auto* error=field(v,"error");
                if (obj(error)) return FrameKind::nack;
                const auto* result=field(v,"result");
                return (!error || error->is_null()) && obj(result) && eq(field(*result,"status"),"success")?
                    FrameKind::ack:FrameKind::malformed;
            }
            if (!eq(event,"update")) return FrameKind::unrelated;
            const auto* result=field(v,"result");
            if (!obj(result)) return FrameKind::malformed;
            if (!eq(field(*result,"currency_pair"),r.symbol)) return FrameKind::unrelated;
            return str(field(*result,"last"))?data_kind(r):FrameKind::malformed;
        }
        return FrameKind::malformed;
    }
}
