#include "catalog/registry.hpp"
#include <algorithm>
#include <charconv>
#include <new>

namespace quaxis::gateway::catalog
{
    namespace {
        namespace bj = boost::json;
        // 16 * 64 MiB — верхняя граница исходных файлов, которую отдельно
        // ограничивает Revision. Это не гарантия RSS: DOM и две ревизии
        // при reload требуют дополнительной памяти. Runtime admission ещё нет.
        constexpr std::size_t max_adapters = 16;
        bool exchange_name(std::string_view s) noexcept {
            return !s.empty() && s.size() <= 32 && std::ranges::all_of(s, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
            });
        }
        const bj::value* member(const bj::value* payload, const char* name) noexcept {
            return payload && payload->is_object() ? payload->as_object().if_contains(name) : nullptr;
        }
        // Не принимаем дробное число 0.0, строку "0" вместо integer или
        // произвольное приведение типов. Это проверка wire envelope.
        std::optional<std::string> integer_code(const bj::value* v) {
            if (!v) return std::nullopt;
            if (v->is_int64()) return std::to_string(v->as_int64());
            if (v->is_uint64()) return std::to_string(v->as_uint64());
            return std::nullopt;
        }
        std::optional<std::string> string_code(const bj::value* v) {
            if (!v || !v->is_string()) return std::nullopt;
            const auto& s = v->as_string();
            const std::string_view view(s.data(), s.size());
            // Служебный код — короткий identifier. Произвольный внешний
            // текст остаётся в RAW и не попадает в диагностический код.
            if (!valid_identifier(view)) return std::nullopt;
            return std::string(view);
        }
        bool valid_envelope(const EnvelopeRule& rule) {
            if (!valid_identifier(rule.code_field)) return false;
            if (rule.code_type != CodeType::string && rule.code_type != CodeType::integer) return false;
            if (!rule.success_code) return true;
            if (rule.code_type == CodeType::string) return valid_identifier(*rule.success_code);
            // Целый код должен иметь каноническое десятичное представление.
            // Не допускаются пробелы, +, ведущие нули или округление.
            const auto& text = *rule.success_code;
            std::int64_t signed_value = 0;
            const auto parsed = std::from_chars(text.data(),text.data()+text.size(),signed_value);
            if (parsed.ec == std::errc{} && parsed.ptr == text.data()+text.size())
                return std::to_string(signed_value) == text;
            std::uint64_t unsigned_value = 0;
            const auto parsed_unsigned = std::from_chars(text.data(),text.data()+text.size(),unsigned_value);
            return parsed_unsigned.ec == std::errc{} && parsed_unsigned.ptr == text.data()+text.size() &&
                std::to_string(unsigned_value) == text;
        }
        auto invalid() { return std::unexpected(LoadError{Issue::invalid_document,{}}); }
        auto incompatible() { return std::unexpected(LoadError{Issue::incompatible_revision,{}}); }
        auto no_memory() { return std::unexpected(LoadError{Issue::memory_limit,{},
            std::make_error_code(std::errc::not_enough_memory)}); }
        bool valid_root(const std::filesystem::path& root) {
            return std::filesystem::is_directory(root) &&
                !std::filesystem::is_symlink(std::filesystem::symlink_status(root));
        }
    }

    Classification classify_response(const EnvelopeRule& rule, unsigned http_status,
        const bj::value* payload) {
        if (!valid_envelope(rule) || http_status < 100 || http_status > 599) return {};
        const bool ok_http = http_status >= 200 && http_status < 300;
        std::optional<std::string> code;
        if (!ok_http || rule.success_code) {
            const auto* value = member(payload,rule.code_field.c_str());
            code = rule.code_type == CodeType::integer ? integer_code(value) : string_code(value);
        }
        // HTTP ошибка не становится success даже при code=0/00000.
        if (!ok_http) return {ResponseKind::http_error,std::move(code)};
        if (!payload) return {};
        if (!rule.success_code) return {ResponseKind::success,std::nullopt};
        if (!code) return {};
        const auto result = *code == *rule.success_code ? ResponseKind::success : ResponseKind::exchange_error;
        return {result,std::move(code)};
    }

    std::expected<Registry, LoadError> Registry::create(std::vector<AdapterDefinition> definitions) {
        try {
            if (definitions.empty() || definitions.size() > max_adapters) return invalid();
            Entries entries;
            for (auto& definition : definitions) {
                auto name = definition.trust.exchange;
                if (!exchange_name(name) || definition.trust.rest_profiles.empty() ||
                    definition.envelopes.size() != definition.trust.rest_profiles.size()) return invalid();
                for (const auto& [profile, policy] : definition.trust.rest_profiles) {
                    const auto e = definition.envelopes.find(profile);
                    if (!valid_identifier(profile) || e == definition.envelopes.end() ||
                        !valid_envelope(e->second) || policy.origin.empty()) return invalid();
                }
                if (!entries.emplace(std::move(name),std::move(definition)).second) return invalid();
            }
            return Registry(std::move(entries));
        } catch (const std::bad_alloc&) { return no_memory(); }
    }

    const AdapterDefinition* Registry::find(std::string_view exchange) const noexcept {
        const auto it = entries_.find(exchange);
        return it == entries_.end() ? nullptr : &it->second;
    }

    std::size_t MultiRevision::operation_count() const noexcept {
        std::size_t count = 0;
        for (const auto& [name, revision] : revisions_) { (void)name; count += revision->operation_count(); }
        return count;
    }

    std::size_t MultiRevision::rpc_count() const noexcept {
        std::size_t count=0;
        for (const auto& [name,revision]:revisions_) { (void)name; count+=revision->protocols().rpc_count(); }
        return count;
    }
    std::optional<ResolvedRpc> MultiRevision::resolve_rpc(std::string_view id) const {
        if (!valid_identifier(id)) return std::nullopt;
        const auto split=id.find('.'); if (split==id.npos) return std::nullopt;
        auto revision=exchange(id.substr(0,split)); if (!revision) return std::nullopt;
        const auto* descriptor=revision->protocols().rpc(id); if (!descriptor) return std::nullopt;
        return ResolvedRpc{std::move(revision),descriptor};
    }
    std::size_t MultiRevision::stream_count() const noexcept {
        std::size_t count=0;
        for (const auto& [name,revision]:revisions_) { (void)name; count+=revision->protocols().stream_count(); }
        return count;
    }
    std::size_t MultiRevision::protocol_profile_count() const noexcept {
        std::size_t count=0;
        for (const auto& [name,revision]:revisions_) { (void)name; count+=revision->protocols().profile_count(); }
        return count;
    }
    std::optional<ResolvedStream> MultiRevision::resolve_stream(std::string_view id) const {
        if (!valid_identifier(id)) return std::nullopt;
        const auto split=id.find('.'); if (split==id.npos) return std::nullopt;
        auto revision=exchange(id.substr(0,split)); if (!revision) return std::nullopt;
        const auto* descriptor=revision->protocols().stream(id); if (!descriptor) return std::nullopt;
        return ResolvedStream{std::move(revision),descriptor};
    }
    Revision::Ptr MultiRevision::exchange(std::string_view name) const noexcept {
        const auto it = revisions_.find(name);
        return it == revisions_.end() ? Revision::Ptr{} : it->second;
    }

    std::optional<ResolvedOperation> MultiRevision::resolve(std::string_view id) const {
        if (!valid_identifier(id)) return std::nullopt;
        const auto split = id.find('.');
        if (split == id.npos) return std::nullopt;
        const auto name = id.substr(0,split);
        auto revision = exchange(name);
        if (!revision) return std::nullopt;
        const auto* op = revision->find(id);
        if (!op) return std::nullopt;
        const auto e = envelopes_.find(name);
        if (e == envelopes_.end()) return std::nullopt;
        const auto profile = e->second.find(op->identity.profile);
        if (profile == e->second.end()) return std::nullopt;
        return ResolvedOperation{std::move(revision),op,profile->second};
    }

    MultiRevision::Ptr MultiStore::snapshot() const noexcept {
        return current_.load(std::memory_order_acquire);
    }

    MultiRevision::Outcome MultiStore::publish(MultiRevision::Ptr previous,
        MultiRevision::Revisions revisions, MultiRevision::Envelopes envelopes) {
        auto candidate = MultiRevision::Ptr(new MultiRevision(std::move(revisions),std::move(envelopes)));
        // expected содержит точный снимок, на основе которого выполнена
        // проверка. Нельзя перезаписать результат конкурирующего reload.
        if (!current_.compare_exchange_strong(previous,candidate,
            std::memory_order_acq_rel,std::memory_order_acquire))
            return std::unexpected(LoadError{Issue::concurrent_reload,{}});
        return candidate;
    }

    MultiRevision::Outcome MultiStore::initialize(const std::filesystem::path& root) {
        try {
            if (snapshot()) return incompatible();
            if (!valid_root(root)) return invalid();
            MultiRevision::Revisions revisions;
            MultiRevision::Envelopes envelopes;
            for (const auto& [name, adapter] : registry_.entries()) {
                auto next = Revision::load(root/name,adapter.trust);
                if (!next) return std::unexpected(next.error());
                revisions.emplace(name,std::move(*next));
                envelopes.emplace(name,adapter.envelopes);
            }
            return publish({},std::move(revisions),std::move(envelopes));
        } catch (const std::filesystem::filesystem_error& e) {
            return std::unexpected(LoadError{Issue::file_error,{},e.code()});
        } catch (const std::bad_alloc&) { return no_memory(); }
    }

    MultiRevision::Outcome MultiStore::prepare_replacement(const std::filesystem::path& root,
        MultiRevision::Ptr previous) const {
        try {
            if(!previous||!valid_root(root)||previous->exchange_count()!=registry_.entries().size())return invalid();
            auto revisions=previous->revisions_;bool changed=false;
            for(const auto& [name,adapter]:registry_.entries()){
                auto old=revisions.find(name);if(old==revisions.end())return incompatible();
                auto next=Revision::load(root/name,adapter.trust);if(!next)return std::unexpected(next.error());
                if((*next)->id()==old->second->id())continue;
                if(!(*next)->compatible_with(*old->second))return incompatible();
                old->second=std::move(*next);changed=true;
            }
            if(!changed)return previous;
            return MultiRevision::Ptr(new MultiRevision(std::move(revisions),previous->envelopes_));
        }catch(const std::filesystem::filesystem_error& e){return std::unexpected(LoadError{Issue::file_error,{},e.code()});}
         catch(const std::bad_alloc&){return no_memory();}
    }

    MultiRevision::Outcome MultiStore::reload(const std::filesystem::path& root,
        std::span<const std::string_view> changed) {
        try {
            auto previous = snapshot();
            if (!previous) return incompatible();
            if (changed.empty() || changed.size() > registry_.entries().size() || !valid_root(root)) return invalid();
            std::set<std::string_view,std::less<>> unique;
            for (const auto name : changed)
                if (!registry_.find(name) || !unique.insert(name).second) return invalid();
            // Копируются shared_ptr, не DOM и не схемы неизменившихся бирж.
            auto revisions = previous->revisions_;
            for (const auto name : changed) {
                const auto* adapter = registry_.find(name);
                if (!adapter) return invalid();
                auto next = Revision::load(root/std::string(name),adapter->trust);
                if (!next) return std::unexpected(next.error());
                const auto old = revisions.find(name);
                if (old == revisions.end() || !(*next)->compatible_with(*old->second)) return incompatible();
                old->second = std::move(*next);
            }
            auto envelopes = previous->envelopes_;
            return publish(std::move(previous),std::move(revisions),std::move(envelopes));
        } catch (const std::filesystem::filesystem_error& e) {
            return std::unexpected(LoadError{Issue::file_error,{},e.code()});
        } catch (const std::bad_alloc&) { return no_memory(); }
    }
}
