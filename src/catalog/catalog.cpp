#include "catalog/catalog.hpp"
#include <qxs/config.hpp>
#include <qxs/crypto.hpp>
#include <qxs/encoding.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <tuple>
#include <utility>

namespace quaxis::gateway::catalog
{
    namespace {
        namespace bj = boost::json;
        using namespace std::chrono_literals;
        constexpr std::size_t max_file = 2U * 1024U * 1024U;
        constexpr std::size_t max_catalog = 64U * 1024U * 1024U;
        constexpr std::size_t max_files = 8192;
        constexpr std::size_t max_operations = 4096;
        constexpr std::size_t max_profiles = 128;
        struct Invalid {};
        struct Unsupported {};
        void require(bool value) { if (!value) throw Invalid{}; }
        std::string_view view(const bj::string& s) noexcept { return {s.data(),s.size()}; }
        // Канонизация согласована с offline compiler: UTF-8, сортировка
        // ключей, целые числа без потери точности. Неизвестные схемы с
        // дробями или ссылками требуют отдельного review формата.
        bj::value canonical_review(const bj::value& v,bool schema=false) {
            require(!v.is_double());
            if (v.is_object()) {
                std::map<std::string,const bj::value*,std::less<>> ordered;
                for (const auto& member:v.as_object()) {
                    const std::string key(member.key());
                    require(!schema || key!="$ref");
                    ordered.emplace(key,&member.value());
                }
                bj::object out;
                for (const auto& [key,value]:ordered) out.emplace(key,canonical_review(*value,schema));
                return out;
            }
            if (v.is_array()) {
                bj::array out;out.reserve(v.as_array().size());
                for (const auto& item:v.as_array()) out.emplace_back(canonical_review(item,schema));
                return out;
            }
            return v;
        }
        std::string review_digest(const bj::value& value,bool schema=false) {
            auto canonical=bj::serialize(canonical_review(value,schema));
            auto hash=qxs::crypto::hash(qxs::crypto::Digest::sha256,qxs::encoding::bytes(canonical));
            require(hash.has_value());
            auto hex=qxs::encoding::hex_encode(*hash);require(hex.has_value());return *hex;
        }
        bool registered_coverage(Coverage status) noexcept {
            return status==Coverage::documented || status==Coverage::ready ||
                status==Coverage::live_verified || status==Coverage::access_required;
        }
        std::string string(const bj::value& v) {
            require(v.is_string()); return std::string(view(v.as_string()));
        }
        const bj::object& object(const bj::value& v) { require(v.is_object()); return v.as_object(); }
        const bj::array& array(const bj::value& v) { require(v.is_array()); return v.as_array(); }
        const bj::value& at(const bj::object& o, const char* key) {
            const auto* value = o.if_contains(key); require(value != nullptr); return *value;
        }
        std::string text(const bj::object& o, const char* key) { return string(at(o,key)); }
        std::string identifier(const bj::object& o, const char* key) {
            auto s = text(o,key); require(valid_identifier(s)); return s;
        }
        void fields(const bj::object& o, std::initializer_list<qxs::FieldRule> rules) {
            require(qxs::validate_fields(o,{rules.begin(),rules.size()}).has_value());
        }
        std::uint64_t number(const bj::value& v, std::uint64_t lo, std::uint64_t hi) {
            const auto n = qxs::integer_as_uint64(v,lo,hi); require(n.has_value()); return *n;
        }
        std::chrono::milliseconds duration(const bj::value& v, std::uint64_t max = 86400000) {
            return std::chrono::milliseconds(static_cast<std::int64_t>(number(v,1,max)));
        }
        bool valid_relative(std::string_view path) {
            if (path.empty() || path.size() > 256 || path.front() == '/' || !path.ends_with(".json")) return false;
            while (!path.empty()) {
                const auto slash = path.find('/'); const auto part = path.substr(0,slash);
                if (part.empty() || part == "." || part == ".." || !valid_identifier(part)) return false;
                if (slash == path.npos) return true;
                path.remove_prefix(slash+1);
            }
            return false;
        }
        // В шаблоне разрешён только ЦЕЛЫЙ сегмент {name}. Отдельно строим
        // каноническую форму маршрута для выявления aliases с другим именем
        // placeholder. Никаких URI-escape, dot segments, query или fragment.
        using Names = std::set<std::string,std::less<>>;
        bool valid_path(std::string_view p, Names* placeholders = nullptr,
                        std::string* shape = nullptr) {
            if (p.size() < 2 || p.size() > 512 || p.front() != '/' || p.back() == '/') return false;
            p.remove_prefix(1);
            while (!p.empty()) {
                const auto slash = p.find('/'); auto part = p.substr(0,slash);
                if (part.empty() || part == "." || part == "..") return false;
                if (placeholders && part.size() >= 3 && part.front() == '{' && part.back() == '}') {
                    part.remove_prefix(1); part.remove_suffix(1);
                    if (!valid_identifier(part) || !placeholders->emplace(part).second) return false;
                    if (shape) *shape += "/{}";
                } else {
                    if (!valid_identifier(part)) return false;
                    if (shape) { *shape += '/'; shape->append(part); }
                }
                if (slash == p.npos) return true;
                p.remove_prefix(slash+1);
            }
            return false;
        }
        // Два route templates перекрываются, если каждый сегмент равен
        // соответствующему или является placeholder. Не разрешаем разный
        // ID для совпадающего потенциального wire path, пока нет отдельной
        // проверенной модели endpoint variants и общих квот.
        bool overlapping_routes(std::string_view a,std::string_view b) noexcept {
            a.remove_prefix(1); b.remove_prefix(1);
            for (;;) {
                const auto ai=a.find('/'), bi=b.find('/');
                const auto as=a.substr(0,ai), bs=b.substr(0,bi);
                if (as!=bs && as!="{}" && bs!="{}") return false;
                if (ai==a.npos || bi==b.npos) return ai==a.npos && bi==b.npos;
                a.remove_prefix(ai+1); b.remove_prefix(bi+1);
            }
        }
        bool valid_origin(std::string_view s) {
            if (!s.starts_with("https://")) return false;
            s.remove_prefix(8);
            return !s.empty() && s.size() <= 253 && s.front() != '.' && s.back() != '.' &&
                s.find("..") == s.npos && std::ranges::all_of(s,[](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
                });
        }
        // Служебные и auth headers принадлежат транспортному/подписывающему
        // коду. Дополнительный header доступен только в policy конкретного
        // профиля. Регистр нормализуется, чтобы нельзя было обойти allowlist.
        std::string lower_header(std::string_view s) {
            require(!s.empty() && s.size() <= 128);
            std::string result;
            for (char c : s) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                require((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-');
                result += c;
            }
            return result;
        }
        bool forbidden_header(std::string_view s) {
            constexpr std::array<std::string_view,20> forbidden{"host","authorization","proxy-authorization",
                "cookie","set-cookie","content-length","content-type","transfer-encoding","connection",
                "upgrade","te","trailer","expect","accept-encoding","user-agent","key","sign","timestamp",
                "x-mbx-apikey","x-bx-apikey"};
            return std::ranges::find(forbidden,s)!=forbidden.end() || s.starts_with("access-") ||
                s.starts_with("x-bapi-") || s.starts_with("proxy-") || s.starts_with("sec-");
        }
        bool date_valid(std::string_view s) {
            if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
            auto part = [&](std::size_t pos, std::size_t len) -> unsigned {
                unsigned result = 0;
                const auto* first = s.data()+pos;
                const auto parsed = std::from_chars(first,first+len,result);
                require(parsed.ec == std::errc{} && parsed.ptr == first+len); return result;
            };
            const auto y = part(0,4); const auto m = part(5,2); const auto d = part(8,2);
            return y >= 2000 && std::chrono::year_month_day{std::chrono::year(static_cast<int>(y)),
                std::chrono::month(m),std::chrono::day(d)}.ok();
        }
        void evidence(const std::string& source, const std::string& date, const Trust& trust) {
            const bool official = std::ranges::any_of(trust.documentation_prefixes,
                [&](const std::string& prefix) {
                    return !prefix.empty() && prefix.ends_with('/') &&
                        source.starts_with(prefix) && source.size() > prefix.size();
                });
            require(official && source.size() <= 2048 &&
                std::ranges::all_of(source,[](char c){ return c > ' ' && c < '~'; }) && date_valid(date));
        }
        struct Reader {
            std::filesystem::path root;
            std::size_t total = 0;
            std::set<std::string,std::less<>> files;
            std::string current;
            bj::value read(const std::string& name) {
                require(valid_relative(name)); current = name;
                require(files.size() < max_files && files.insert(name).second);
                // Дерево каталога доверенное и неизменяемое на время load.
                // Это не openat sandbox для конкурентно изменяемого дерева.
                auto path = root;
                for (const auto& component : std::filesystem::path(name)) {
                    path /= component;
                    require(!std::filesystem::is_symlink(std::filesystem::symlink_status(path)));
                }
                require(std::filesystem::is_regular_file(path));
                const auto size = std::filesystem::file_size(path);
                require(size <= max_file && size <= max_catalog-total);
                total += static_cast<std::size_t>(size);
                qxs::JsonLimits limits; limits.max_bytes = static_cast<std::size_t>(size);
                limits.max_depth = 48; limits.max_nodes = 100000;
                auto v = qxs::load_json(path,limits);
                if (!v) throw LoadError{Issue::file_error,current,v.error()};
                return std::move(*v);
            }
        };
        template<class Enum> Enum choice(std::string_view v,
            std::initializer_list<std::pair<std::string_view,Enum>> values) {
            for (const auto& [name,result] : values) if (name == v) return result;
            throw Unsupported{};
        }
        std::vector<RateLimit> rates(const bj::value& value) {
            using F=qxs::FieldType;
            const auto& list = array(value); require(list.size() <= 32);
            std::vector<RateLimit> result;
            // Несколько окон одной группы — самостоятельные ограничения,
            // но одинаковое окно нельзя зарегистрировать дважды.
            std::set<std::tuple<std::string,Scope,std::chrono::milliseconds>> unique;
            for (const auto& item : list) {
                const auto& o=object(item);
                fields(o,{{"group",F::string},{"scope",F::string},{"max",F::integer},
                    {"weight",F::integer},{"window_ms",F::integer},{"when_present",F::object,false},{"by_count",F::object,false}});
                RateLimit r{identifier(o,"group"),choice<Scope>(text(o,"scope"),{
                    {"ip",Scope::ip},{"uid",Scope::uid},{"account",Scope::account},
                    {"api_key",Scope::api_key},{"connection",Scope::connection},{"master_account",Scope::master_account}}),
                    number(at(o,"max"),1,1000000000),number(at(o,"weight"),1,1000000000),
                    duration(at(o,"window_ms"))};
                require(r.weight <= r.maximum && unique.emplace(r.group,r.scope,r.window).second);
                if (const auto* conditional=o.if_contains("when_present")) {
                    const auto& rule=object(*conditional);
                    fields(rule,{{"parameter",F::string},{"weight",F::integer}});
                    r.when_present=PresenceWeight{identifier(rule,"parameter"),number(at(rule,"weight"),1,r.weight)};
                }
                if (const auto* count=o.if_contains("by_count")) {
                    const auto& rule=object(*count);
                    fields(rule,{{"parameter",F::string},{"per_item",F::integer}});
                    r.by_count=CountWeight{identifier(rule,"parameter"),number(at(rule,"per_item"),1,r.weight)};
                    require(!r.when_present || r.when_present->parameter!=r.by_count->parameter);
                }
                result.push_back(std::move(r));
            }
            return result;
        }
        Coverage coverage(std::string_view s) {
            return choice<Coverage>(s,{{"DOCUMENTED",Coverage::documented},{"READY",Coverage::ready},
                {"LIVE_VERIFIED",Coverage::live_verified},{"ACCESS_REQUIRED",Coverage::access_required},
                {"NO_DOCUMENTED_API",Coverage::no_documented_api},{"DEPRECATED",Coverage::deprecated}});
        }
        Status error_status(std::string_view s) {
            return choice<Status>(s,{{"RATE_LIMITED",Status::rate_limited},{"AUTH_FAILED",Status::auth_failed},
                {"ACCESS_DENIED",Status::access_denied},{"INVALID_REQUEST",Status::invalid_request},
                {"UPSTREAM_ERROR",Status::upstream_error},{"EXCHANGE_REJECTED",Status::exchange_rejected},
                {"TIMEOUT",Status::timeout},{"UNAVAILABLE",Status::unavailable},
                {"COMMAND_CONFLICT",Status::command_conflict},{"UNKNOWN_OUTCOME",Status::unknown_outcome}});
        }
        bool permits_retry(Status s) {
            return s == Status::rate_limited || s == Status::timeout || s == Status::unavailable || s == Status::upstream_error;
        }
    }
    std::string_view issue_name(Issue s) noexcept {
        switch(s) {
        case Issue::invalid_document: return "INVALID_DOCUMENT";
        case Issue::file_error: return "FILE_ERROR";
        case Issue::unsupported_contract: return "UNSUPPORTED_CONTRACT";
        case Issue::incompatible_revision: return "INCOMPATIBLE_REVISION";
        case Issue::concurrent_reload: return "CONCURRENT_RELOAD";
        case Issue::memory_limit: return "MEMORY_LIMIT";
        }
        return "INVALID_DOCUMENT";
    }
    Revision::Outcome Revision::load(const std::filesystem::path& directory, const Trust& trust) {
        using F=qxs::FieldType;
        Reader reader{directory,0,{}, {}};
        try {
            require(valid_identifier(trust.exchange) && !trust.rest_profiles.empty() &&
                trust.rest_profiles.size() <= max_profiles && !trust.documentation_prefixes.empty());
            for (const auto& [key,policy] : trust.rest_profiles) {
                require(valid_identifier(key) && valid_origin(policy.origin) &&
                    policy.path_prefix.size() >= 3 && policy.path_prefix.ends_with('/') &&
                    valid_path(std::string_view(policy.path_prefix).substr(0,policy.path_prefix.size()-1)) &&
                    (policy.environment == Environment::live || policy.environment == Environment::demo));
                for (const auto& header : policy.parameter_headers)
                    require(lower_header(header)==header && !forbidden_header(header));
                std::set<std::string,std::less<>> fixed;
                for(const auto& [name,value]:policy.fixed_headers)
                    require(lower_header(name)==name&&!forbidden_header(name)&&!policy.parameter_headers.contains(name)&&fixed.emplace(name).second&&
                        !value.empty()&&value.size()<=128U&&std::ranges::all_of(value,[](char c){return c>='!'&&c<='~';}));
            }
            require(std::filesystem::is_directory(directory) &&
                !std::filesystem::is_symlink(std::filesystem::symlink_status(directory)));
            auto manifest_document=reader.read("manifest.json");
            const auto& manifest=object(manifest_document);
            fields(manifest,{{"schema_version",F::integer},{"revision",F::string},{"exchange",F::string},
                {"profiles",F::string},{"schemas",F::array},{"operations",F::array},
                {"coverage",F::string},{"errors",F::string},{"protocols",F::string,false}});
            if (number(at(manifest,"schema_version"),1,1000) != 1) throw Unsupported{};
            auto id=identifier(manifest,"revision"); auto exchange=identifier(manifest,"exchange");
            require(exchange == trust.exchange);
            Documents documents;
            std::map<std::string,std::string,std::less<>> schema_digests,profile_digests;
            std::set<std::string,std::less<>> reviewed_schemas;
            for(const auto& [review_id,review]:trust.reviewed) {
                (void)review_id;
                for(const auto& [name,hash]:review.schema_sha256) {(void)hash;reviewed_schemas.insert(name);}
            }
            std::map<std::string,Names,std::less<>> required_fields;
            for (const auto& value : array(at(manifest,"schemas"))) {
                auto name=string(value); require(name.find('/') == name.npos && valid_relative(name));
                auto doc=reader.read("schemas/"+name);
                // Обязательность простого path параметра должна быть явной
                // на root, а не зависеть от альтернатив схемы.
                if (doc.is_object()) {
                    const auto* req=doc.as_object().if_contains("required");
                    if (req && req->is_array())
                        for (const auto& entry : req->as_array())
                            if (entry.is_string()) required_fields[name].insert(string(entry));
                }
                if(reviewed_schemas.contains(name))schema_digests.emplace(name,review_digest(doc,true));
                require(documents.emplace(name,std::move(doc)).second);
            }
            reader.current="manifest.json";
            auto schemas=Schemas::compile(std::move(documents));
            if (!schemas) throw LoadError{Issue::unsupported_contract,"schemas",schemas.error()};
            auto revision=std::shared_ptr<Revision>(new Revision(std::move(id),std::move(exchange),std::move(*schemas)));
            revision->request_check_=trust.request_check;
            auto profile_doc=reader.read(text(manifest,"profiles"));
            const auto& profiles=array(profile_doc); require(!profiles.empty() && profiles.size() <= max_profiles);
            for (const auto& item : profiles) {
                const auto& o=object(item);
                fields(o,{{"id",F::string},{"origin",F::string},{"environment",F::string},
                    {"rate_limits",F::array},{"source",F::string},{"verified_at",F::string}});
                Profile profile{identifier(o,"id"),text(o,"origin"),text(o,"source"),text(o,"verified_at"),
                    choice<Environment>(text(o,"environment"),{{"live",Environment::live},{"demo",Environment::demo}}),
                    rates(at(o,"rate_limits"))};
                const auto policy = trust.rest_profiles.find(profile.id);
                require(policy != trust.rest_profiles.end() &&
                    policy->second.origin == profile.origin &&
                    policy->second.environment == profile.environment);
                profile.fixed_headers=policy->second.fixed_headers;
                evidence(profile.source,profile.verified_at,trust);
                require(!profile.rate_limits.empty());
                for (const auto& rate : profile.rate_limits) require(!rate.when_present && !rate.by_count);
                if(!trust.reviewed.empty())profile_digests.emplace(profile.id,review_digest(item));
                auto key=profile.id; require(revision->profiles_.emplace(std::move(key),std::move(profile)).second);
            }
            auto coverage_doc=reader.read(text(manifest,"coverage"));
            auto& covered=revision->coverage_;
            for (const auto& item : array(coverage_doc)) {
                const auto& o=object(item);
                fields(o,{{"id",F::string},{"status",F::string},{"source",F::string},
                    {"verified_at",F::string},{"reason",F::string}});
                auto source=text(o,"source"), date=text(o,"verified_at"), reason=text(o,"reason");
                evidence(source,date,trust);
                require(!reason.empty() && reason.size() <= 2048);
                const auto status=coverage(text(o,"status"));
                const auto reviewed=trust.reviewed.find(identifier(o,"id"));
                if (reviewed!=trust.reviewed.end()) require(status==reviewed->second.status);
                else if (status!=Coverage::documented && status!=Coverage::deprecated &&
                    status!=Coverage::no_documented_api) throw Unsupported{};
                require(covered.size() < max_operations && covered.emplace(identifier(o,"id"),
                    CoverageRecord{status,std::move(source),std::move(date),std::move(reason)}).second);
            }
            // Alias маршрутов с переименованными placeholder не создаёт
            // второй quota budget. Явные варианты одного маршрута пока
            // запрещены: отдельный контракт dispatch должен доказать отличие.
            std::set<std::tuple<std::string,Method,std::string>> endpoints;
            for (const auto& file : array(at(manifest,"operations"))) {
                auto doc=reader.read(string(file));
                for (const auto& item : array(doc)) {
                    require(revision->operations_.size() < max_operations);
                    const auto& o=object(item);
                    fields(o,{{"id",F::string},{"profile",F::string},{"kind",F::string},{"method",F::string},
                        {"path",F::string},{"auth",F::string},{"permissions",F::array},{"effect",F::string},
                        {"parameters",F::array},{"request_schema",F::string},{"response_variants",F::object},
                        {"rate_limits",F::array},{"retry",F::string},{"cache_ttl_ms",F::integer,false},
                        {"timeout_ms",F::integer,false},{"pagination",F::any},{"source",F::string},{"verified_at",F::string},
                        {"body_format",F::string,false}});
                    if (text(o,"kind") != "rest") throw Unsupported{};
                    auto op_id=identifier(o,"id"); require(op_id.starts_with(revision->exchange_+"."));
                    const auto c=covered.find(op_id); require(c != covered.end() && registered_coverage(c->second.status));
                    const auto profile_id=identifier(o,"profile"); const auto* profile=revision->profile(profile_id);
                    require(profile != nullptr);
                    auto auth=identifier(o,"auth"); const bool public_data=auth == "none";
                    require(public_data || trust.signed_auth.contains(auth));
                    auto effect=choice<Effect>(text(o,"effect"),{{"read",Effect::read},{"write",Effect::write},
                        {"transfer",Effect::transfer},{"withdraw",Effect::withdraw},{"credential",Effect::credential},{"admin",Effect::admin}});
                    require(!public_data || effect == Effect::read);
                    const auto method=choice<Method>(text(o,"method"),{{"GET",Method::get},{"POST",Method::post},
                        {"PUT",Method::put},{"PATCH",Method::patch},{"DELETE",Method::delete_},{"HEAD",Method::head},{"OPTIONS",Method::options}});
                    const bool no_body=method==Method::get || method==Method::head || method==Method::options;
                    require(effect == Effect::read || !no_body || (!public_data&&method==Method::get&&(effect==Effect::admin||effect==Effect::credential)&&
                        trust.reviewed.contains(op_id)&&trust.reviewed_get_mutations.contains(op_id)));
                    const auto path=text(o,"path");
                    const auto& policy=trust.rest_profiles.at(profile_id);
                    Names placeholders; std::string shape;
                    require(path.starts_with(policy.path_prefix) && valid_path(path,&placeholders,&shape));
                    // В Bitget corpus известны конфликты method/path; не
                    // делаем обход дублирования под другим placeholder.
                    for (const auto& [known_profile,known_method,known_path]:endpoints)
                        if (known_profile==profile_id && known_method==method)
                            require(!overlapping_routes(known_path,shape));
                    require(endpoints.emplace(profile_id,method,std::move(shape)).second);
                    std::set<std::string,std::less<>> permissions;
                    for (const auto& v : array(at(o,"permissions"))) {
                        auto permission=string(v); require(valid_identifier(permission) && permissions.insert(std::move(permission)).second);
                    }
                    require(public_data ? permissions.empty() : !permissions.empty());
                    BodyFormat body_format=BodyFormat::none;
                    if (const auto* fmt=o.if_contains("body_format"))
                        body_format=choice<BodyFormat>(string(*fmt),{{"none",BodyFormat::none},{"json",BodyFormat::json},{"form",BodyFormat::form},{"json_array",BodyFormat::json_array}});
                    require(!no_body || body_format==BodyFormat::none);
                    Names mapped, mapped_paths, mapped_headers;
                    std::vector<Parameter> parameters;
                    const auto& raw_parameters=array(at(o,"parameters")); require(raw_parameters.size()<=256);
                    bool has_body=false;
                    for (const auto& p : raw_parameters) {
                        const auto& parameter=object(p); fields(parameter,{{"name",F::string},{"in",F::string},{"serialization",F::string,false}});
                        auto name=identifier(parameter,"name");
                        auto location=choice<Location>(text(parameter,"in"),{{"query",Location::query},{"body",Location::body},
                            {"path",Location::path},{"header",Location::header}});
                        require(!no_body || location!=Location::body);
                        if (location==Location::body) has_body=true;
                        // Совместимость с v1: старый JSON body mapping был
                        // неявным. Новый form должен быть указан явно.
                        if (location==Location::body && !o.if_contains("body_format")) body_format=BodyFormat::json;
                        auto serialization=location==Location::body && (body_format==BodyFormat::json || body_format==BodyFormat::json_array)
                            ? Serialization::json_value : Serialization::scalar;
                        if (const auto* v=parameter.if_contains("serialization"))
                            serialization=choice<Serialization>(string(*v),{{"scalar",Serialization::scalar},
                                {"repeated",Serialization::repeated},{"comma_separated",Serialization::comma_separated},
                                {"json_array",Serialization::json_array},{"scalar_or_json_array",Serialization::scalar_or_json_array},{"json_value",Serialization::json_value}});
                        if (location==Location::path) {
                            require(serialization==Serialization::scalar && placeholders.contains(name));
                            mapped_paths.insert(name);
                        } else if (location==Location::header) {
                            const auto header=lower_header(name);
                            require(serialization==Serialization::scalar && !forbidden_header(header) &&
                                policy.parameter_headers.contains(header) && mapped_headers.insert(header).second);
                        } else if (location==Location::body && (body_format==BodyFormat::json || body_format==BodyFormat::json_array)) {
                            require(serialization==Serialization::json_value);
                        } else {
                            require(serialization!=Serialization::json_value);
                        }
                        require(mapped.insert(name).second); parameters.push_back({std::move(name),location,serialization});
                    }
                    require(mapped_paths==placeholders && (has_body ? body_format!=BodyFormat::none : body_format==BodyFormat::none));
                    // JSON array: один обязательный body-параметр IPC, который
                    // становится корневым массивом wire. Никаких query/path/header.
                    if (body_format==BodyFormat::json_array) {
                        require(!public_data && method==Method::post && parameters.size()==1 &&
                            parameters.front().location==Location::body &&
                            parameters.front().serialization==Serialization::json_value);
                    }
                    auto request_schema=text(o,"request_schema");
                    if (body_format==BodyFormat::json_array)
                        require(required_fields.contains(request_schema) && required_fields.at(request_schema).contains(parameters.front().name) &&
                            revision->schemas_.matches_array_body(request_schema,parameters.front().name));
                    require(revision->schemas_.matches_request_fields(request_schema,mapped));
                    // Проверяем отдельно: path параметр обязан присутствовать
                    // в required входной схемы, не только в properties.
                    for (const auto& name : mapped_paths)
                        require(required_fields.contains(request_schema) && required_fields.at(request_schema).contains(name));
                    std::optional<CursorPagination> cursor;
                    PaginationMode pagination_mode=PaginationMode::none;
                    const auto& pagination=at(o,"pagination");
                    if (pagination.is_string()) {
                        const auto mode=string(pagination);
                        if(mode=="page")pagination_mode=PaginationMode::page;
                        else if(mode=="time_range")pagination_mode=PaginationMode::time_range;
                        else if(mode!="none")throw Unsupported{};
                        require(pagination_mode==PaginationMode::none || effect==Effect::read);
                    } else {
                        const auto& pg=object(pagination);
                        fields(pg,{{"kind",F::string},{"request_parameter",F::string},{"response_path",F::array},
                            {"disabled_when",F::object,false},{"has_more_path",F::array,false},{"cursor_value_type",F::string,false},
                            {"null_is_terminal",F::boolean,false}});
                        const auto kind=text(pg,"kind");
                        if(kind!="cursor" && kind!="last_item_cursor" && kind!="min_item_cursor" && kind!="uniform_item_cursor")throw Unsupported{};
                        CursorPagination value{identifier(pg,"request_parameter"),{}};
                        value.last_array_item=kind=="last_item_cursor";
                        value.min_array_item=kind=="min_item_cursor";
                        value.uniform_array_item=kind=="uniform_item_cursor";
                        if(const auto* type=pg.if_contains("cursor_value_type")){
                            require(kind=="cursor");
                            value.value_type=choice<CursorValueType>(string(*type),{{"uint64",CursorValueType::uint64},
                                {"string_or_uint64",CursorValueType::string_or_uint64}});
                        }
                        pagination_mode=value.last_array_item?PaginationMode::last_item_cursor:
                            value.min_array_item?PaginationMode::min_item_cursor:
                            value.uniform_array_item?PaginationMode::uniform_item_cursor:PaginationMode::cursor;
                        const auto found=std::ranges::find_if(parameters,[&](const Parameter& p){
                            return p.name==value.request_parameter && p.location==Location::query && p.serialization==Serialization::scalar;
                        });
                        require(found!=parameters.end());
                        const auto& response=array(at(pg,"response_path"));
                        require(!response.empty() && response.size()<=16 && (!(value.last_array_item||value.min_array_item||value.uniform_array_item) || response.size()>=2));
                        for (const auto& entry:response) {
                            auto segment=string(entry); require(valid_identifier(segment));
                            value.response_path.push_back(std::move(segment));
                        }
                        if (const auto* disabled=pg.if_contains("disabled_when")) {
                            const auto& rule=object(*disabled);
                            fields(rule,{{"parameter",F::string},{"value",F::string}});
                            auto name=identifier(rule,"parameter"), disabled_value=text(rule,"value");
                            require(mapped.contains(name) && name!=value.request_parameter && valid_identifier(disabled_value));
                            value.disabled_when=std::pair{std::move(name),std::move(disabled_value)};
                        }
                        if(const auto* more=pg.if_contains("has_more_path")){
                            const auto& segments=array(*more);
                            require(kind=="cursor"&&!segments.empty()&&segments.size()<=16);
                            for(const auto& entry:segments){auto segment=string(entry);require(valid_identifier(segment));value.has_more_path.push_back(std::move(segment));}
                            require(value.has_more_path!=value.response_path);
                        }
                        if(const auto* null_end=pg.if_contains("null_is_terminal")){
                            require(kind=="cursor"&&value.value_type==CursorValueType::string&&value.has_more_path.empty());
                            value.null_is_terminal=null_end->as_bool();
                        }
                        require(effect==Effect::read);
                        cursor=std::move(value);
                    }
                    std::map<std::string,std::string,std::less<>> variants;
                    for (const auto& v : object(at(o,"response_variants"))) {
                        auto key=std::string(v.key().data(),v.key().size()); auto schema=string(v.value());
                        require(valid_identifier(key) && revision->schemas_.contains(schema));
                        require(variants.emplace(std::move(key),std::move(schema)).second);
                    }
                    require(variants.contains("success") && variants.contains("exchange_error"));
                    const auto retry=text(o,"retry"); require(retry == "none" || retry == "safe_read");
                    require(retry == "none" || (effect == Effect::read && (method == Method::get || method == Method::head)));
                    std::optional<std::chrono::milliseconds> ttl, timeout;
                    if (const auto* v=o.if_contains("cache_ttl_ms")) {
                        require(public_data && effect == Effect::read && method == Method::get); ttl=duration(*v);
                    }
                    if (const auto* v=o.if_contains("timeout_ms")) timeout=duration(*v,600000);
                    auto limits=rates(at(o,"rate_limits")); require(!limits.empty());
                    for (const auto& rate : limits) {
                        if (public_data) require(rate.scope == Scope::ip || rate.scope == Scope::connection);
                        if (rate.when_present) {
                            const auto rule=std::ranges::find_if(parameters,[&](const Parameter& param){
                                return param.name==rate.when_present->parameter;
                            });
                            require(rule!=parameters.end() && rule->location==Location::query && rule->serialization==Serialization::scalar);
                        }
                        if (rate.by_count) {
                            const auto rule=std::ranges::find_if(parameters,[&](const Parameter& param){
                                return param.name==rate.by_count->parameter;
                            });
                            require(rule!=parameters.end() && rule->location==Location::query &&
                                (rule->serialization==Serialization::json_array || rule->serialization==Serialization::repeated ||
                                 rule->serialization==Serialization::comma_separated));
                        }
                        for (const auto& common : profile->rate_limits)
                            require(rate.group != common.group || rate.scope != common.scope || rate.window!=common.window);
                    }
                    auto source=text(o,"source"), date=text(o,"verified_at"); evidence(source,date,trust);
                    require(source == c->second.source && date == c->second.verified_at);
                    // Проверяем все зарегистрированные review-записи, в том
                    // числе DOCUMENTED private. Изменение JSON не может
                    // незаметно изменить permission, amount или rate rule.
                    if (const auto reviewed=trust.reviewed.find(op_id);reviewed!=trust.reviewed.end()) {
                        const auto& approval=reviewed->second;
                        require(c->second.status==approval.status && review_digest(item)==approval.descriptor_sha256);
                        require(profile_digests.at(profile_id)==approval.profile_sha256);
                        Names used{request_schema};
                        for(const auto& [variant,name]:variants){(void)variant;used.insert(name);}
                        require(used.size()==approval.schema_sha256.size());
                        for(const auto& name:used) {
                            const auto expected=approval.schema_sha256.find(name);
                            const auto actual=schema_digests.find(name);
                            require(expected!=approval.schema_sha256.end() && actual!=schema_digests.end() && expected->second==actual->second);
                        }
                    }
                    Operation op{{op_id,revision->exchange_,profile_id,revision->id_,profile->environment,OperationKind::rest,
                        public_data?Access::public_data:Access::private_account,effect,ttl.has_value()},method,path,std::move(auth),
                        std::move(source),std::move(date),std::move(request_schema),
                        {permissions.begin(),permissions.end()},std::move(parameters),std::move(variants),
                        std::move(limits),retry=="safe_read",ttl,timeout,c->second.status,body_format,std::move(cursor),pagination_mode};
                    require(revision->operations_.emplace(op_id,std::move(op)).second);
                }
            }
            require(!revision->operations_.empty());
            for (const auto& [key,record] : covered)
                require(registered_coverage(record.status) == revision->operations_.contains(key));
            for (const auto& [review_id,approval]:trust.reviewed) {
                (void)approval; require(revision->operations_.contains(review_id));
            }
            // Один group/scope/window имеет единый предел. Разные окна той
            // же группы не заменяют друг друга; coordinator обязан взять все.
            QuotaDefinitions groups;
            const auto register_rates=[&](const std::vector<RateLimit>& limits) {
                for (const auto& rate : limits) {
                    const auto registered=groups.add(QuotaCharge{rate.group,rate.scope,rate.maximum,rate.weight,rate.window});
                    if (!registered && registered.error()==QuotaIssue::memory_limit) throw std::bad_alloc{};
                    require(registered.has_value());
                }
            };
            for (const auto& [key,profile] : revision->profiles_) { (void)key; register_rates(profile.rate_limits); }
            for (const auto& [key,operation] : revision->operations_) { (void)key; register_rates(operation.rate_limits); }
            auto error_doc=reader.read(text(manifest,"errors"));
            if(!trust.reviewed_errors_sha256.empty()) require(review_digest(error_doc)==trust.reviewed_errors_sha256);
            for (const auto& item : array(error_doc)) {
                const auto& o=object(item);
                fields(o,{{"profile",F::string},{"code",F::string},{"status",F::string},{"retryable_read",F::boolean},
                    {"source",F::string},{"verified_at",F::string}});
                auto profile=identifier(o,"profile"), code=identifier(o,"code"); require(revision->profile(profile)!=nullptr);
                auto status=error_status(text(o,"status")); bool retry=at(o,"retryable_read").as_bool();
                require(!retry || permits_retry(status));
                auto source=text(o,"source"),date=text(o,"verified_at"); evidence(source,date,trust);
                require(revision->errors_[profile].emplace(std::move(code),ErrorRule{status,retry,std::move(source),std::move(date)}).second);
            }
            // Протокольные контракты входят в тот же immutable snapshot:
            // ошибка любого из них отклоняет весь REST+WS кандидат.
            if (const auto* protocol_file=manifest.if_contains("protocols")) {
                auto protocol_doc=reader.read(string(*protocol_file));
                auto protocols=ProtocolCatalog::compile(revision->exchange_,revision->id_,trust.protocol_trust,protocol_doc);
                if (!protocols) throw LoadError{protocols.error()==ProtocolIssue::resource_limit?Issue::memory_limit:Issue::invalid_document,reader.current};
                for (const auto& [key,rule]:trust.protocol_trust.streams) {
                    (void)rule; require(!revision->operations_.contains(key) && !revision->coverage_.contains(key));
                }
                for (const auto& [key,rule]:trust.protocol_trust.rpcs) {
                    (void)rule; require(!revision->operations_.contains(key) && !revision->coverage_.contains(key));
                }
                for (const auto& [key,profile]:trust.protocol_trust.profiles) {
                    (void)key;
                    const auto registered=groups.add(profile.quotas);
                    if (!registered && registered.error()==QuotaIssue::memory_limit) throw std::bad_alloc{};
                    require(registered.has_value());
                }
                revision->protocols_=std::move(*protocols);
            } else require(trust.protocol_trust.profiles.empty() && trust.protocol_trust.streams.empty() && trust.protocol_trust.rpcs.empty());
            return Ptr(std::move(revision));
        } catch (const LoadError& e) { return std::unexpected(e); }
        catch (const Invalid&) { return std::unexpected(LoadError{Issue::invalid_document,std::move(reader.current)}); }
        catch (const Unsupported&) { return std::unexpected(LoadError{Issue::unsupported_contract,std::move(reader.current)}); }
        catch (const std::filesystem::filesystem_error& e) {
            return std::unexpected(LoadError{Issue::file_error,std::move(reader.current),e.code()});
        } catch (const std::bad_alloc&) {
            return std::unexpected(LoadError{Issue::memory_limit,{},std::make_error_code(std::errc::not_enough_memory)});
        }
    }
    std::size_t Revision::coverage_count(Coverage status) const noexcept {
        return static_cast<std::size_t>(std::ranges::count_if(operations_,[status](const auto& item){return item.second.coverage==status;}));
    }
    const Operation* Revision::find(std::string_view id) const {
        const auto it=operations_.find(id); return it==operations_.end()?nullptr:&it->second;
    }
    const Profile* Revision::profile(std::string_view id) const {
        const auto it=profiles_.find(id); return it==profiles_.end()?nullptr:&it->second;
    }
    const CoverageRecord* Revision::coverage_record(std::string_view id) const {
        const auto it=coverage_.find(id); return it==coverage_.end()?nullptr:&it->second;
    }
    const ErrorRule* Revision::error(std::string_view profile_id,std::string_view code) const {
        const auto p=errors_.find(profile_id); if (p==errors_.end()) return nullptr;
        const auto e=p->second.find(code); return e==p->second.end()?nullptr:&e->second;
    }
    Verdict Revision::validate_request(std::string_view id,const bj::value& value) const {
        const auto* op=find(id); if(!op)return Verdict::indeterminate;
        const auto verdict=schemas_.validate(op->request_schema,value);
        if(verdict!=Verdict::valid || !request_check_)return verdict;
        // Callback статически закреплён в immutable revision, не задаётся клиентом.
        return value.is_object() && request_check_(*op,value.as_object())?Verdict::valid:Verdict::invalid;
    }
    Verdict Revision::validate_response(std::string_view id,std::string_view variant,const bj::value& value) const {
        const auto* op=find(id); if (!op) return Verdict::indeterminate;
        const auto s=op->response_variants.find(variant);
        return s==op->response_variants.end()?Verdict::indeterminate:schemas_.validate(s->second,value);
    }
    bool Revision::compatible_with(const Revision& previous) const {
        if (exchange_ != previous.exchange_ || id_ == previous.id_ || request_check_!=previous.request_check_ || !protocols_.compatible_with(previous.protocols_)) return false;
        for (const auto& [key,old] : previous.operations_) {
            const auto* current=find(key); if (!current) continue;
            const auto& a=old.identity; const auto& b=current->identity;
            if (a.profile!=b.profile || a.environment!=b.environment || a.effect!=b.effect ||
                a.access!=b.access || a.kind!=b.kind || old.auth!=current->auth ||
                old.permissions!=current->permissions || old.method!=current->method ||
                old.body_format!=current->body_format) return false;
        }
        return true;
    }
    Revision::Ptr Store::snapshot() const noexcept { return current_.load(std::memory_order_acquire); }
    Revision::Outcome Store::reload(const std::filesystem::path& path,const Trust& trust) {
        auto previous=snapshot(); auto next=Revision::load(path,trust); if (!next) return next;
        if (previous && !(*next)->compatible_with(*previous))
            return std::unexpected(LoadError{Issue::incompatible_revision,{}});
        if (!current_.compare_exchange_strong(previous,*next,std::memory_order_acq_rel,std::memory_order_acquire))
            return std::unexpected(LoadError{Issue::concurrent_reload,{}});
        return next;
    }
}
