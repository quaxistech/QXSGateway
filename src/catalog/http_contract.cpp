#include "catalog/http_contract.hpp"
#include <qxs/encoding.hpp>
#include <algorithm>
#include <new>

namespace quaxis::gateway::catalog
{
    namespace {
        namespace bj=boost::json;
        constexpr std::size_t hard_limit=2U*1024U*1024U;
        struct Invalid {};
        struct Precision {};
        struct Limit {};
        void require(bool ok) { if (!ok) throw Invalid{}; }
        // Ограничиваем каждый накопительный буфер до append, а не после
        // построения гигантского request. Лимит общий проверяется ниже.
        void append(std::string& out,std::string_view s,std::size_t limit) {
            if (out.size()>limit || s.size()>limit-out.size()) throw Limit{};
            out.append(s);
        }
        std::string_view view(const bj::string& s) noexcept {return {s.data(),s.size()};}
        void exact(const bj::value& v) {
            if (v.is_double()) throw Precision{};
            if (v.is_object()) for (const auto& item:v.as_object()) exact(item.value());
            if (v.is_array()) for (const auto& item:v.as_array()) exact(item);
        }
        std::string scalar(const bj::value& v) {
            if (v.is_string()) return std::string(view(v.as_string()));
            if (v.is_int64()) return std::to_string(v.as_int64());
            if (v.is_uint64()) return std::to_string(v.as_uint64());
            if (v.is_bool()) return v.as_bool()?"true":"false";
            // null не превращается неявно в пустую строку; если API
            // принимает JSON null, нужен json_value в JSON body.
            if (v.is_double()) throw Precision{};
            throw Invalid{};
        }
        std::string percent(std::string_view s,std::size_t limit) {
            if (s.size()>limit) throw Limit{};
            auto encoded=qxs::encoding::percent_encode(qxs::encoding::bytes(s));
            if (!encoded) throw Limit{};
            if (encoded->size()>limit) throw Limit{};
            return std::move(*encoded);
        }
        // Form: стандартная семантика application/x-www-form-urlencoded,
        // в отличие от URI query, кодирует пробел '+'; настоящий '+' уже %2B.
        std::string component(std::string_view s,bool form,std::size_t limit) {
            auto result=percent(s,limit);
            if (form) {
                std::string converted;
                for (std::size_t i=0;i<result.size();) {
                    if (result.compare(i,3,"%20")==0) {converted+='+';i+=3;}
                    else {converted+=result[i];++i;}
                }
                return converted;
            }
            return result;
        }
        void pair(std::string& out,std::string_view name,std::string_view value,bool form,std::size_t limit) {
            if (!out.empty()) append(out,"&",limit);
            append(out,component(name,form,limit),limit); append(out,"=",limit);
            append(out,component(value,form,limit),limit);
        }
        void mapped_value(std::string& out,const Parameter& p,const bj::value& v,bool form,std::size_t limit) {
            switch (p.serialization) {
            case Serialization::scalar: pair(out,p.name,scalar(v),form,limit); return;
            case Serialization::scalar_or_json_array:
                if (!v.is_array()) {pair(out,p.name,scalar(v),form,limit);return;}
                [[fallthrough]];
            case Serialization::json_array:
                require(v.is_array() && !v.as_array().empty());
                pair(out,p.name,bj::serialize(v),form,limit); return;
            case Serialization::repeated:
                require(v.is_array() && !v.as_array().empty());
                for (const auto& item:v.as_array()) pair(out,p.name,scalar(item),form,limit);
                return;
            case Serialization::comma_separated: {
                require(v.is_array() && !v.as_array().empty());
                std::string list;
                bool first=true;
                for (const auto& item:v.as_array()) {
                    const auto text=scalar(item);
                    // Никакой двусмысленности: запятая не может быть частью
                    // элемента, потому что она служит разделителем формата.
                    require(!text.empty() && text.find(',')==text.npos);
                    if (!first) append(list,",",limit);
                    first=false; append(list,text,limit);
                }
                pair(out,p.name,list,form,limit); return;
            }
            case Serialization::json_value: throw Invalid{};
            }
            throw Invalid{};
        }
        std::string path_value(const bj::value& value) {
            const auto s=scalar(value);
            // В path допускаем только literal safe segment. Даже percent-
            // encoded slash/dot/backslash запрещены: upstream proxy может
            // выполнить вторичное decoding и изменить маршрут.
            require(valid_identifier(s) && s!="." && s!="..");
            return s;
        }
        bool safe_header_value(std::string_view v) noexcept {
            return !v.empty() && v.size()<=4096 && v.front()!=' ' && v.back()!=' ' &&
                std::ranges::all_of(v,[](char c){return c>=' ' && c<='~';});
        }
        void charge(std::vector<QuotaCharge>& out,const RateLimit& r,const bj::object& params) {
            const auto* supplied=r.when_present?params.if_contains(r.when_present->parameter):nullptr;
            // Presence rule применяется только после полной валидации и
            // сериализации. Null/empty не дают скидку.
            const bool present=supplied && !supplied->is_null() &&
                (!supplied->is_string() || !supplied->as_string().empty());
            std::uint64_t cost=r.weight;
            const auto* counted=r.by_count?params.if_contains(r.by_count->parameter):nullptr;
            const bool count_present=counted && counted->is_array() && !counted->as_array().empty();
            // Если обе ветви активны, не выбираем выгоднейшую; schema
            // обязана запретить несовместимые варианты. Fail-closed max.
            if (present && !count_present) cost=r.when_present->weight;
            if (count_present && !present) {
                const auto count=static_cast<std::uint64_t>(counted->as_array().size());
                const auto per=r.by_count->per_item;
                cost=count>r.weight/per ? r.weight : count*per;
            }
            out.push_back({r.group,r.scope,r.maximum,cost,r.window});
        }
    }
    std::string PreparedHttp::target() const {
        return query.empty()?path:path+"?"+query;
    }
    std::expected<std::optional<std::string>,CursorIssue> read_next_cursor(
        const PreparedHttp& prepared,const bj::value& response,std::size_t max_bytes) {
        if (!prepared.cursor) return std::unexpected(CursorIssue::disabled);
        const auto& cursor=*prepared.cursor;
        // hasNext=false является явным признаком конца даже при непустом
        // cursor. Отсутствие или неверный тип флага не считаем концом.
        if(!cursor.has_more_path.empty()){
            const auto* more=&response;
            for(const auto& key:cursor.has_more_path){
                if(!more->is_object())return std::unexpected(CursorIssue::malformed);
                more=more->as_object().if_contains(key);
                if(!more)return std::unexpected(CursorIssue::malformed);
            }
            if(!more->is_bool())return std::unexpected(CursorIssue::malformed);
            if(!more->as_bool())return std::optional<std::string>{};
        }
        const auto* value=&response;
        auto normalize=[](std::string_view s){const auto i=s.find_first_not_of('0');return i==s.npos?s.substr(s.size()-1):s.substr(i);};
        for (std::size_t i=0;i<cursor.response_path.size();++i) {
            // Сравниваем orderId как десятичные целые произвольной длины,
            // без uint64 overflow и без преобразования в double. Не считаем
            // последний элемент минимальным: биржа не обещает сортировку.
            // У некоторых ответов cursor повторяется в каждой записи. Без
            // документированной сортировки нельзя выбирать произвольный.
            if(cursor.uniform_array_item && i+1==cursor.response_path.size()){
                if(!value->is_array())return std::unexpected(CursorIssue::malformed);
                const auto& entries=value->as_array();
                if(entries.empty())return std::optional<std::string>{};
                std::string_view token;
                for(const auto& entry:entries){
                    if(!entry.is_object())return std::unexpected(CursorIssue::malformed);
                    const auto* field=entry.as_object().if_contains(cursor.response_path[i]);
                    if(!field||!field->is_string())return std::unexpected(CursorIssue::malformed);
                    const auto candidate=view(field->as_string());
                    if(candidate.size()>max_bytes||candidate.size()>4096)return std::unexpected(CursorIssue::too_large);
                    if(candidate.empty()||(!token.empty()&&token!=candidate))return std::unexpected(CursorIssue::malformed);
                    token=candidate;
                }
                try{return std::optional<std::string>{std::string(token)};}
                catch(const std::bad_alloc&){return std::unexpected(CursorIssue::memory_limit);}
            }
            if(cursor.min_array_item && i+1==cursor.response_path.size()){
                if(!value->is_array())return std::unexpected(CursorIssue::malformed);
                const auto& entries=value->as_array();
                if(entries.empty())return std::optional<std::string>{};
                std::string_view minimum;
                for(const auto& entry:entries){
                    if(!entry.is_object())return std::unexpected(CursorIssue::malformed);
                    const auto* field=entry.as_object().if_contains(cursor.response_path[i]);
                    if(!field||!field->is_string())return std::unexpected(CursorIssue::malformed);
                    const auto candidate=view(field->as_string());
                    if(candidate.size()>max_bytes||candidate.size()>4096)return std::unexpected(CursorIssue::too_large);
                    if(candidate.empty()||!std::ranges::all_of(candidate,[](char c){return c>='0'&&c<='9';}))return std::unexpected(CursorIssue::malformed);
                    if(minimum.empty()){minimum=candidate;continue;}
                    const auto a=normalize(candidate),b=normalize(minimum);
                    if(a.size()<b.size()||(a.size()==b.size()&&a<b))minimum=candidate;
                }
                try{return std::optional<std::string>{std::string(minimum)};}
                catch(const std::bad_alloc&){return std::unexpected(CursorIssue::memory_limit);}
            }
            if(cursor.last_array_item && i+1==cursor.response_path.size()){
                if(!value->is_array())return std::unexpected(CursorIssue::malformed);
                if(value->as_array().empty())return std::optional<std::string>{};
                value=&value->as_array().back();
            }
            if (!value->is_object()) return std::unexpected(CursorIssue::malformed);
            value=value->as_object().if_contains(cursor.response_path[i]);
            if (!value) return std::unexpected(CursorIssue::malformed);
        }
        // Числовой cursor строго целочисленный, не конвертируем double.
        if(cursor.value_type==CursorValueType::uint64||
            (cursor.value_type==CursorValueType::string_or_uint64&&!value->is_string())){
            std::uint64_t numeric=0;
            if(value->is_uint64())numeric=value->as_uint64();
            else if(value->is_int64()&&value->as_int64()>=0)numeric=static_cast<std::uint64_t>(value->as_int64());
            else return std::unexpected(CursorIssue::malformed);
            try{
                auto token=std::to_string(numeric);
                if(token.size()>max_bytes||token.size()>4096)return std::unexpected(CursorIssue::too_large);
                return std::optional<std::string>{std::move(token)};
            }catch(const std::bad_alloc&){return std::unexpected(CursorIssue::memory_limit);}
        }
        if(cursor.null_is_terminal&&value->is_null())return std::optional<std::string>{};
        if (!value->is_string()) return std::unexpected(CursorIssue::malformed);
        const auto token=view(value->as_string());
        if (token.size()>max_bytes || token.size()>4096) return std::unexpected(CursorIssue::too_large);
        if (token.empty()) {
            if(cursor.last_array_item||!cursor.has_more_path.empty())return std::unexpected(CursorIssue::malformed);
            return std::optional<std::string>{};
        }
        try {return std::optional<std::string>{std::string(token)};}
        catch (const std::bad_alloc&) {return std::unexpected(CursorIssue::memory_limit);}
    }
    namespace {
    std::expected<PreparedHttp,PrepareIssue> prepare_http(const Revision& revision,
        std::string_view operation_id,std::string_view raw_params,std::size_t max_bytes,bool private_request) {
        try {
            if (max_bytes==0 || max_bytes>hard_limit || raw_params.size()>max_bytes)
                return std::unexpected(PrepareIssue::resource_limit);
            const auto* op=revision.find(operation_id);
            if (!op) return std::unexpected(PrepareIssue::unknown_operation);
            const auto& id=op->identity;
            // Private compiler не даёт разрешения send. Вызывается только
            // private gate после выбора проверенного adapter contract.
            if (id.kind!=OperationKind::rest || (private_request
                ? (id.access!=Access::private_account || op->auth=="none" || id.effect==Effect::unspecified)
                : (id.access!=Access::public_data || id.effect!=Effect::read || op->auth!="none")))
                return std::unexpected(PrepareIssue::unsupported);
            const auto* profile=revision.profile(id.profile);
            if (!profile || profile->environment!=id.environment)
                return std::unexpected(PrepareIssue::unsupported);
            qxs::JsonLimits limits; limits.max_bytes=max_bytes; limits.max_depth=32;
            auto parsed=qxs::parse_json(raw_params,limits);
            if (!parsed) {
                if (parsed.error()==qxs::make_error_code(qxs::JsonErrc::limit_exceeded))
                    return std::unexpected(PrepareIssue::resource_limit);
                return std::unexpected(PrepareIssue::invalid_parameters);
            }
            require(parsed->is_object()); exact(*parsed);
            const auto verdict=revision.validate_request(operation_id,*parsed);
            if (verdict==Verdict::resource_limit) return std::unexpected(PrepareIssue::resource_limit);
            if (verdict==Verdict::indeterminate) return std::unexpected(PrepareIssue::indeterminate_precision);
            require(verdict==Verdict::valid);
            const auto& params=parsed->as_object();
            PreparedHttp prepared{id,op->method,profile->origin,{},{},{},{},profile->fixed_headers,{}};
            // Параметры обрабатываются в порядке descriptor, а не порядке
            // ключей клиентского JSON. Для signature hooks сохраняем этот
            // результат как единое владеющее представление.
            bj::object body;
            for (const auto& p:op->parameters) {
                const auto* v=params.if_contains(p.name);
                if (!v) {require(p.location!=Location::path);continue;}
                switch (p.location) {
                case Location::query: mapped_value(prepared.query,p,*v,false,max_bytes); break;
                case Location::body:
                    if (op->body_format==BodyFormat::json) body.emplace(p.name,*v);
                    else if (op->body_format==BodyFormat::json_array) {
                        require(v->is_array() && !v->as_array().empty());
                        prepared.body=bj::serialize(*v);
                    }
                    else if (op->body_format==BodyFormat::form) mapped_value(prepared.body,p,*v,true,max_bytes);
                    else throw Invalid{};
                    break;
                case Location::header: {
                    auto value=scalar(*v); require(safe_header_value(value));
                    prepared.headers.emplace_back(p.name,std::move(value)); break;
                }
                case Location::path: break;
                }
            }
            std::string_view rest=op->path;
            require(!rest.empty() && rest.front()=='/'); rest.remove_prefix(1);
            while (!rest.empty()) {
                const auto slash=rest.find('/'); auto segment=rest.substr(0,slash);
                append(prepared.path,"/",max_bytes);
                if (segment.size()>=3 && segment.front()=='{' && segment.back()=='}') {
                    segment.remove_prefix(1); segment.remove_suffix(1);
                    const auto* v=params.if_contains(segment); require(v!=nullptr);
                    append(prepared.path,path_value(*v),max_bytes);
                } else append(prepared.path,segment,max_bytes);
                if (slash==rest.npos) break;
                rest.remove_prefix(slash+1);
            }
            if (op->body_format==BodyFormat::json) {
                prepared.body=bj::serialize(body); prepared.content_type="application/json";
            } else if (op->body_format==BodyFormat::json_array) {
                require(!prepared.body.empty()); prepared.content_type="application/json";
            } else if (op->body_format==BodyFormat::form) prepared.content_type="application/x-www-form-urlencoded";
            std::size_t remaining=max_bytes;
            const auto debit=[&](std::string_view s){if(s.size()>remaining)throw Limit{};remaining-=s.size();};
            debit(prepared.origin);debit(prepared.path);debit(prepared.query);debit(prepared.body);debit(prepared.content_type);
            for (const auto& [name,value]:prepared.headers) {debit(name);debit(value);}
            prepared.cursor=op->cursor;
            prepared.pagination_mode=op->pagination_mode;
            if (prepared.cursor && prepared.cursor->disabled_when) {
                const auto& [key,expected]=*prepared.cursor->disabled_when;
                const auto* value=params.if_contains(key);
                if (value && value->is_string() && view(value->as_string())==expected) {
                    require(!params.if_contains(prepared.cursor->request_parameter));
                    prepared.cursor.reset();
                    prepared.pagination_mode=PaginationMode::none;
                }
            }
            for (const auto& r:profile->rate_limits) charge(prepared.charges,r,params);
            for (const auto& r:op->rate_limits) charge(prepared.charges,r,params);
            return prepared;
        } catch (const Invalid&) {return std::unexpected(PrepareIssue::invalid_parameters);}
        catch (const Precision&) {return std::unexpected(PrepareIssue::indeterminate_precision);}
        catch (const Limit&) {return std::unexpected(PrepareIssue::resource_limit);}
        catch (const std::bad_alloc&) {return std::unexpected(PrepareIssue::memory_limit);}
    }
    }
    std::expected<PreparedHttp,PrepareIssue> prepare_public_http(const Revision& revision,
        std::string_view operation_id,std::string_view raw_params,std::size_t max_bytes) {
        return prepare_http(revision,operation_id,raw_params,max_bytes,false);
    }
    std::expected<PreparedHttp,PrepareIssue> prepare_private_http(const Revision& revision,
        std::string_view operation_id,std::string_view raw_params,std::size_t max_bytes) {
        return prepare_http(revision,operation_id,raw_params,max_bytes,true);
    }
}
