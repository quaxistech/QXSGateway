#include "catalog/catalog.hpp"
#include <qxs/config.hpp>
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
        // Только буквальные пути документированных REST endpoints.
        // Никаких URI-escape, dot segments, query или фрагментов в path.
        bool valid_path(std::string_view p) {
            if (p.size() < 2 || p.size() > 512 || p.front() != '/') return false;
            p.remove_prefix(1);
            while (!p.empty()) {
                auto slash = p.find('/'); auto part = p.substr(0,slash);
                if (part.empty() || part == "." || part == ".." || !valid_identifier(part)) return false;
                if (slash == p.npos) return true;
                p.remove_prefix(slash+1);
            }
            return false;
        }
        bool valid_origin(std::string_view s) {
            if (!s.starts_with("https://")) return false;
            s.remove_prefix(8);
            return !s.empty() && s.size() <= 253 && s.front() != '.' && s.back() != '.' &&
                s.find("..") == s.npos && std::ranges::all_of(s,[](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
                });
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
            // Допускаются только явно заданные официальные URL-prefixes.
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
                // symlink отклоняем даже внутри дерева. Это не openat sandbox
                // для конкурентно изменяемого злоумышленником каталога.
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
            std::set<std::pair<std::string,Scope>> unique;
            for (const auto& item : list) {
                const auto& o=object(item);
                fields(o,{{"group",F::string},{"scope",F::string},{"max",F::integer},
                    {"weight",F::integer},{"window_ms",F::integer}});
                RateLimit r{identifier(o,"group"),choice<Scope>(text(o,"scope"),{
                    {"ip",Scope::ip},{"uid",Scope::uid},{"account",Scope::account},
                    {"api_key",Scope::api_key},{"connection",Scope::connection}}),
                    number(at(o,"max"),1,1000000000),number(at(o,"weight"),1,1000000000),
                    duration(at(o,"window_ms"))};
                require(r.weight <= r.maximum && unique.emplace(r.group,r.scope).second);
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
            // Только закрытый перечень допустимых категорий upstream.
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
            // Prefix заканчивается слешем: /api/v3/ не совпадает с /api/v30/.
            for (const auto& [key,policy] : trust.rest_profiles) {
                require(valid_identifier(key) && valid_origin(policy.origin) &&
                    policy.path_prefix.size() >= 3 && policy.path_prefix.ends_with('/') &&
                    valid_path(std::string_view(policy.path_prefix).substr(0,policy.path_prefix.size()-1)) &&
                    (policy.environment == Environment::live || policy.environment == Environment::demo));
            }
            require(std::filesystem::is_directory(directory) &&
                !std::filesystem::is_symlink(std::filesystem::symlink_status(directory)));
            auto manifest_document=reader.read("manifest.json");
            const auto& manifest=object(manifest_document);
            fields(manifest,{{"schema_version",F::integer},{"revision",F::string},{"exchange",F::string},
                {"profiles",F::string},{"schemas",F::array},{"operations",F::array},
                {"coverage",F::string},{"errors",F::string}});
            if (number(at(manifest,"schema_version"),1,1000) != 1) throw Unsupported{};
            auto id=identifier(manifest,"revision"); auto exchange=identifier(manifest,"exchange");
            require(exchange == trust.exchange);
            Documents documents;
            for (const auto& value : array(at(manifest,"schemas"))) {
                auto name=string(value); require(name.find('/') == name.npos && valid_relative(name));
                auto doc=reader.read("schemas/"+name); require(documents.emplace(name,std::move(doc)).second);
            }
            reader.current="manifest.json";
            auto schemas=Schemas::compile(std::move(documents));
            if (!schemas) throw LoadError{Issue::unsupported_contract,"schemas",schemas.error()};
            auto revision=std::shared_ptr<Revision>(new Revision(std::move(id),std::move(exchange),std::move(*schemas)));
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
                evidence(profile.source,profile.verified_at,trust);
                // Локальные profile-level ограничения должны быть явными.
                require(!profile.rate_limits.empty());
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
                // Пока нет механизма подтверждения выполнения, запрещаем
                // каталогу самостоятельно объявлять READY/LIVE_VERIFIED.
                if (status != Coverage::documented && status != Coverage::deprecated &&
                    status != Coverage::no_documented_api) throw Unsupported{};
                require(covered.size() < max_operations && covered.emplace(identifier(o,"id"),
                    CoverageRecord{status,std::move(source),std::move(date),std::move(reason)}).second);
            }
            // Один внешний method/path в рамках профиля регистрируется
            // ровно один раз. Алиасы источника разрешаются на этапе review,
            // иначе два ID могли бы получить разные квоты и политики.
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
                        {"timeout_ms",F::integer,false},{"pagination",F::string},{"source",F::string},{"verified_at",F::string}});
                    if (text(o,"kind") != "rest" || text(o,"pagination") != "none") throw Unsupported{};
                    auto op_id=identifier(o,"id"); require(op_id.starts_with(revision->exchange_+"."));
                    const auto c=covered.find(op_id); require(c != covered.end() && c->second.status == Coverage::documented);
                    const auto profile_id=identifier(o,"profile"); const auto* profile=revision->profile(profile_id);
                    require(profile != nullptr);
                    auto auth=identifier(o,"auth"); const bool public_data=auth == "none";
                    require(public_data || trust.signed_auth.contains(auth));
                    auto effect=choice<Effect>(text(o,"effect"),{{"read",Effect::read},{"write",Effect::write},
                        {"transfer",Effect::transfer},{"withdraw",Effect::withdraw},{"credential",Effect::credential},{"admin",Effect::admin}});
                    require(!public_data || effect == Effect::read);
                    const auto method=choice<Method>(text(o,"method"),{{"GET",Method::get},{"POST",Method::post},
                        {"PUT",Method::put},{"PATCH",Method::patch},{"DELETE",Method::delete_},{"HEAD",Method::head},{"OPTIONS",Method::options}});
                    require(effect == Effect::read || (method != Method::get && method != Method::head && method != Method::options));
                    const auto path=text(o,"path");
                    // Проверяем namespace после общей синтаксической проверки.
                    // Даже валидный v2 path недопустим внутри UTA-профиля.
                    const auto& policy=trust.rest_profiles.at(profile_id);
                    require(valid_path(path) && path.starts_with(policy.path_prefix));
                    require(endpoints.emplace(profile_id,method,path).second);
                    std::set<std::string,std::less<>> permissions;
                    for (const auto& v : array(at(o,"permissions"))) {
                        auto permission=string(v); require(valid_identifier(permission) && permissions.insert(std::move(permission)).second);
                    }
                    require(public_data ? permissions.empty() : !permissions.empty());
                    std::set<std::string,std::less<>> mapped;
                    std::vector<Parameter> parameters;
                    for (const auto& p : array(at(o,"parameters"))) {
                        const auto& parameter=object(p); fields(parameter,{{"name",F::string},{"in",F::string}});
                        auto name=identifier(parameter,"name");
                        auto location=choice<Location>(text(parameter,"in"),{{"query",Location::query},{"body",Location::body}});
                        require((method != Method::get && method != Method::head && method != Method::options) || location == Location::query);
                        require(mapped.insert(name).second); parameters.push_back({std::move(name),location});
                    }
                    auto request_schema=text(o,"request_schema");
                    require(revision->schemas_.matches_request_fields(request_schema,mapped));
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
                        for (const auto& common : profile->rate_limits)
                            require(rate.group != common.group || rate.scope != common.scope);
                    }
                    auto source=text(o,"source"), date=text(o,"verified_at"); evidence(source,date,trust);
                    require(source == c->second.source && date == c->second.verified_at);
                    Operation op{{op_id,revision->exchange_,profile_id,revision->id_,profile->environment,OperationKind::rest,
                        public_data?Access::public_data:Access::private_account,effect,ttl.has_value()},method,path,std::move(auth),
                        std::move(source),std::move(date),std::move(request_schema),
                        {permissions.begin(),permissions.end()},std::move(parameters),std::move(variants),
                        std::move(limits),retry=="safe_read",ttl,timeout,c->second.status};
                    require(revision->operations_.emplace(op_id,std::move(op)).second);
                }
            }
            require(!revision->operations_.empty());
            for (const auto& [key,record] : covered)
                require((record.status == Coverage::documented) == revision->operations_.contains(key));
            // Одна quota group не может означать разные окна/пределы:
            // иначе будущий coordinator мог бы раздвоить общий бюджет.
            std::map<std::pair<std::string,Scope>,std::pair<std::uint64_t,std::chrono::milliseconds>> groups;
            const auto register_rates=[&](const std::vector<RateLimit>& limits) {
                for (const auto& rate : limits) {
                    const auto definition=std::pair{rate.maximum,rate.window};
                    const auto [it,inserted]=groups.emplace(std::pair{rate.group,rate.scope},definition);
                    require(inserted || it->second == definition);
                }
            };
            for (const auto& [key,profile] : revision->profiles_) { (void)key; register_rates(profile.rate_limits); }
            for (const auto& [key,operation] : revision->operations_) { (void)key; register_rates(operation.rate_limits); }
            auto error_doc=reader.read(text(manifest,"errors"));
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
        const auto* op=find(id); return op?schemas_.validate(op->request_schema,value):Verdict::indeterminate;
    }
    Verdict Revision::validate_response(std::string_view id,std::string_view variant,const bj::value& value) const {
        const auto* op=find(id); if (!op) return Verdict::indeterminate;
        const auto s=op->response_variants.find(variant);
        return s==op->response_variants.end()?Verdict::indeterminate:schemas_.validate(s->second,value);
    }
    bool Revision::compatible_with(const Revision& previous) const {
        if (exchange_ != previous.exchange_ || id_ == previous.id_) return false;
        for (const auto& [key,old] : previous.operations_) {
            const auto* current=find(key); if (!current) continue;
            const auto& a=old.identity; const auto& b=current->identity;
            // Один ID не меняет профиль, окружение, эффект, класс доступа
            // или auth. Семантическую совместимость схем проверяют review и tests.
            if (a.profile!=b.profile || a.environment!=b.environment || a.effect!=b.effect ||
                a.access!=b.access || a.kind!=b.kind || old.auth!=current->auth ||
                old.permissions!=current->permissions || old.method!=current->method) return false;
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
