#include "catalog/schema.hpp"
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <set>
#include <utility>

namespace quaxis::gateway::catalog
{
    namespace {
        namespace bj = boost::json;
        constexpr std::string_view dialect = "https://json-schema.org/draft/2020-12/schema";
        constexpr std::size_t max_depth = 64;
        constexpr std::size_t max_work = 250000;
        constexpr std::size_t max_documents = 4096;
        constexpr std::uint64_t max_count = 16777216;
        std::string_view view(const bj::string& s) noexcept { return {s.data(), s.size()}; }
        bool schema_name(std::string_view s) noexcept {
            return s.size() > 5 && s.size() <= 128 && s.ends_with(".json") &&
                s.find("..") == s.npos && std::ranges::all_of(s, [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_' || c == '.';
                });
        }
        bool integer(const bj::value& v) noexcept { return v.is_int64() || v.is_uint64(); }
        // Сравниваем целые без перехода к double и без опасного signed cast.
        bool less_integer(const bj::value& a, const bj::value& b) {
            if (a.is_int64()) {
                if (b.is_int64()) return a.as_int64() < b.as_int64();
                return std::cmp_less(a.as_int64(), b.as_uint64());
            }
            if (b.is_int64()) return std::cmp_less(a.as_uint64(), b.as_int64());
            return a.as_uint64() < b.as_uint64();
        }
        bool scalar(const bj::value& v) noexcept {
            return v.is_null() || v.is_bool() || v.is_string() || integer(v);
        }
        bool equal_scalar(const bj::value& a, const bj::value& b) {
            if (integer(a) && integer(b)) return !less_integer(a,b) && !less_integer(b,a);
            if (a.kind() != b.kind()) return false;
            return a == b;
        }
        bool count_value(const bj::value& v) {
            if (const auto* n = v.if_uint64()) return *n <= max_count;
            if (const auto* n = v.if_int64()) return *n >= 0 && std::cmp_less_equal(*n,max_count);
            return false;
        }
        std::uint64_t count(const bj::value& v) {
            return v.is_uint64() ? v.as_uint64() : static_cast<std::uint64_t>(v.as_int64());
        }
        bool type_name(std::string_view s) noexcept {
            return s == "object" || s == "array" || s == "string" || s == "integer" ||
                s == "boolean" || s == "null" || s == "number";
        }
        struct Compiler {
            const Documents& docs;
            std::set<std::string, std::less<>> active;
            std::size_t work = max_work;
            bool document(std::string_view name, std::size_t depth) {
                if (depth > max_depth || !schema_name(name)) return false;
                const auto it = docs.find(name);
                if (it == docs.end() || !active.emplace(name).second) return false;
                const bool valid = node(it->second,depth,true);
                active.erase(it->first);
                return valid;
            }
            bool node(const bj::value& v, std::size_t depth, bool root = false) {
                if (depth > max_depth || work == 0) return false;
                --work;
                if (v.is_bool()) return true;
                const auto* o = v.if_object();
                if (!o) return false;
                for (const auto& entry : *o) {
                    if (work == 0) return false;
                    --work;
                    const std::string_view key{entry.key().data(),entry.key().size()};
                    const auto& x = entry.value();
                    if (key == "$schema") {
                        if (!root || !x.is_string() || view(x.as_string()) != dialect) return false;
                    } else if (key == "$ref") {
                        if (!x.is_string() || !document(view(x.as_string()),depth+1)) return false;
                    } else if (key == "title" || key == "description") {
                        if (!x.is_string()) return false;
                    } else if (key == "type") {
                        if (x.is_string()) { if (!type_name(view(x.as_string()))) return false; }
                        else if (x.is_array()) {
                            std::set<std::string_view> names;
                            if (x.as_array().empty() || x.as_array().size() > 7) return false;
                            for (const auto& t : x.as_array())
                                if (!t.is_string() || !type_name(view(t.as_string())) ||
                                    !names.insert(view(t.as_string())).second) return false;
                        } else return false;
                    } else if (key == "properties") {
                        if (!x.is_object()) return false;
                        for (const auto& p : x.as_object()) if (!node(p.value(),depth+1)) return false;
                    } else if (key == "required") {
                        if (!x.is_array()) return false;
                        std::set<std::string_view> names;
                        for (const auto& n : x.as_array()) {
                            if (work == 0) return false;
                            --work;
                            if (!n.is_string() || !names.insert(view(n.as_string())).second) return false;
                        }
                    } else if (key == "items" || key == "additionalProperties" || key == "not") {
                        if (!node(x,depth+1)) return false;
                    } else if (key == "prefixItems" || key == "allOf" || key == "anyOf" || key == "oneOf") {
                        if (!x.is_array() || x.as_array().empty() || x.as_array().size() > 128) return false;
                        for (const auto& n : x.as_array()) if (!node(n,depth+1)) return false;
                    } else if (key == "const") {
                        if (!scalar(x)) return false;
                    } else if (key == "enum") {
                        if (!x.is_array() || x.as_array().empty() || x.as_array().size() > 256) return false;
                        for (const auto& n : x.as_array()) if (!scalar(n)) return false;
                        for (std::size_t i = 0; i < x.as_array().size(); ++i)
                            for (std::size_t j = 0; j < i; ++j) {
                                if (work == 0) return false;
                                --work;
                                if (equal_scalar(x.as_array()[i],x.as_array()[j])) return false;
                            }
                    } else if (key == "minimum" || key == "maximum" || key == "exclusiveMinimum" || key == "exclusiveMaximum") {
                        if (!integer(x)) return false;
                    } else if (key == "minLength" || key == "maxLength" || key == "minItems" || key == "maxItems" ||
                               key == "minProperties" || key == "maxProperties") {
                        if (!count_value(x)) return false;
                    } else return false;
                }
                return true;
            }
        };
        Verdict match_type(std::string_view t, const bj::value& v) {
            if (t == "integer" && v.is_double()) return Verdict::indeterminate;
            const bool ok = (t == "integer" && integer(v)) || (t == "number" && (integer(v) || (v.is_double() && std::isfinite(v.as_double())))) ||
                (t == "object" && v.is_object()) ||
                (t == "array" && v.is_array()) || (t == "string" && v.is_string()) ||
                (t == "boolean" && v.is_bool()) || (t == "null" && v.is_null());
            return ok ? Verdict::valid : Verdict::invalid;
        }
        // UTF-8 проверен QXSLib; каждый не-continuation байт — один code point.
        std::size_t codepoints(const bj::string& s) noexcept {
            return static_cast<std::size_t>(std::ranges::count_if(s, [](char c) {
                return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
            }));
        }
        struct Validator {
            const Documents& docs;
            std::size_t work = max_work;
            Verdict node(const bj::value& schema, const bj::value& v, std::size_t depth) {
                if (depth > max_depth || work == 0) return Verdict::resource_limit;
                --work;
                if (schema.is_bool()) return schema.as_bool() ? Verdict::valid : Verdict::invalid;
                const auto& o = schema.as_object();
                if (const auto* r = o.if_contains("$ref")) {
                    auto result = node(docs.find(view(r->as_string()))->second,v,depth+1);
                    if (result != Verdict::valid) return result;
                }
                if (const auto* t = o.if_contains("type")) {
                    if (t->is_string()) {
                        auto result = match_type(view(t->as_string()),v);
                        if (result != Verdict::valid) return result;
                    } else {
                        bool matched = false, uncertain = false;
                        for (const auto& item : t->as_array()) {
                            auto result = match_type(view(item.as_string()),v);
                            matched |= result == Verdict::valid;
                            uncertain |= result == Verdict::indeterminate;
                        }
                        if (!matched) return uncertain ? Verdict::indeterminate : Verdict::invalid;
                    }
                }
                if (const auto* c = o.if_contains("const")) {
                    if (v.is_double() && integer(*c)) return Verdict::indeterminate;
                    if (!scalar(v) || !equal_scalar(*c,v)) return Verdict::invalid;
                }
                if (const auto* e = o.if_contains("enum")) {
                    bool matched = false, uncertain = false;
                    for (const auto& item : e->as_array()) {
                        if (work == 0) return Verdict::resource_limit;
                        --work;
                        if (v.is_double() && integer(item)) uncertain = true;
                        else if (scalar(v) && equal_scalar(item,v)) matched = true;
                    }
                    if (!matched) return uncertain ? Verdict::indeterminate : Verdict::invalid;
                }
                for (const char* key : {"minimum","maximum","exclusiveMinimum","exclusiveMaximum"}) {
                    if (const auto* n = o.if_contains(key)) {
                        if (v.is_double()) return Verdict::indeterminate;
                        if (!integer(v)) continue; // Числовые keywords применимы только к числам.
                        const std::string_view k(key);
                        if ((k == "minimum" && less_integer(v,*n)) || (k == "maximum" && less_integer(*n,v)) ||
                            (k == "exclusiveMinimum" && !less_integer(*n,v)) ||
                            (k == "exclusiveMaximum" && !less_integer(v,*n))) return Verdict::invalid;
                    }
                }
                auto size_ok = [&](std::size_t n, const char* min, const char* max) {
                    const auto* lo = o.if_contains(min); const auto* hi = o.if_contains(max);
                    return (!lo || n >= count(*lo)) && (!hi || n <= count(*hi));
                };
                if (v.is_string() && (o.if_contains("minLength") || o.if_contains("maxLength"))) {
                    const auto bytes = v.as_string().size();
                    // Отдельно учитываем стоимость обхода длинной строки.
                    const auto units = bytes / 64 + 1;
                    if (units > work) return Verdict::resource_limit;
                    work -= units;
                    if (!size_ok(codepoints(v.as_string()),"minLength","maxLength")) return Verdict::invalid;
                }
                if (const auto* obj = v.if_object()) {
                    if (!size_ok(obj->size(),"minProperties","maxProperties")) return Verdict::invalid;
                    if (const auto* req = o.if_contains("required"))
                        for (const auto& key : req->as_array()) {
                            if (work == 0) return Verdict::resource_limit;
                            --work;
                            if (!obj->if_contains(key.as_string())) return Verdict::invalid;
                        }
                    const auto* props = o.if_contains("properties");
                    const auto* additional = o.if_contains("additionalProperties");
                    if (props || additional) for (const auto& p : *obj) {
                        if (work == 0) return Verdict::resource_limit;
                        --work;
                        const auto* rule = props ? props->as_object().if_contains(p.key()) : nullptr;
                        if (!rule) rule = additional;
                        if (rule) {
                            auto result = node(*rule,p.value(),depth+1);
                            if (result != Verdict::valid) return result;
                        }
                    }
                }
                if (const auto* arr = v.if_array()) {
                    if (!size_ok(arr->size(),"minItems","maxItems")) return Verdict::invalid;
                    const auto* prefix = o.if_contains("prefixItems");
                    const auto* items = o.if_contains("items");
                    if (prefix || items) for (std::size_t i = 0; i < arr->size(); ++i) {
                        const auto* rule = prefix && i < prefix->as_array().size() ? &prefix->as_array()[i] : items;
                        if (!rule) break;
                        auto result = node(*rule,(*arr)[i],depth+1);
                        if (result != Verdict::valid) return result;
                    }
                }
                if (const auto* n = o.if_contains("not")) {
                    const auto result = node(*n,v,depth+1);
                    if (result == Verdict::valid) return Verdict::invalid;
                    if (result != Verdict::invalid) return result;
                }
                for (const char* keyword : {"allOf","anyOf","oneOf"}) {
                    const auto* branches = o.if_contains(keyword);
                    if (!branches) continue;
                    std::size_t passed = 0; bool uncertain = false;
                    const std::string_view mode(keyword);
                    for (const auto& branch : branches->as_array()) {
                        auto result = node(branch,v,depth+1);
                        if (result == Verdict::resource_limit) return result;
                        if (result == Verdict::indeterminate) uncertain = true;
                        if (result == Verdict::valid) ++passed;
                        if (mode == "allOf" && result == Verdict::invalid) return result;
                        if (mode == "anyOf" && passed != 0) break;
                        if (mode == "oneOf" && passed > 1) return Verdict::invalid;
                    }
                    if (mode == "anyOf" && passed != 0) continue;
                    if (uncertain) return Verdict::indeterminate;
                    if ((mode == "anyOf" && passed == 0) || (mode == "oneOf" && passed != 1)) return Verdict::invalid;
                }
                return Verdict::valid;
            }
        };
    }
    qxs::Result<Schemas> Schemas::compile(Documents documents) {
        if (documents.empty() || documents.size() > max_documents)
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        try {
            Compiler compiler{documents,{},max_work};
            for (const auto& [name, schema] : documents) {
                (void)schema;
                if (!compiler.document(name,0)) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
            }
            return Schemas(std::move(documents));
        } catch (const std::bad_alloc&) {
            return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        }
    }
    bool Schemas::contains(std::string_view name) const { return documents_.contains(name); }
    bool Schemas::matches_request_fields(std::string_view name,
        const std::set<std::string, std::less<>>& fields) const {
        const auto it = documents_.find(name);
        if (it == documents_.end() || !it->second.is_object()) return false;
        const auto& o = it->second.as_object();
        const auto* t = o.if_contains("type");
        const auto* a = o.if_contains("additionalProperties");
        const auto* p = o.if_contains("properties");
        if (!t || !t->is_string() || view(t->as_string()) != "object" ||
            !a || !a->is_bool() || a->as_bool() || !p || !p->is_object() ||
            p->as_object().size() != fields.size()) return false;
        for (const auto& entry : p->as_object())
            if (!fields.contains(std::string_view(entry.key().data(),entry.key().size()))) return false;
        if (const auto* required=o.if_contains("required"))
            for (const auto& key : required->as_array()) if (!fields.contains(view(key.as_string()))) return false;
        return true;
    }
    bool Schemas::matches_array_body(std::string_view name,std::string_view field) const {
        const auto it=documents_.find(name);if(it==documents_.end()||!it->second.is_object())return false;
        const auto& root=it->second.as_object();
        const auto* properties=root.if_contains("properties");if(!properties||!properties->is_object())return false;
        const auto* prop=properties->as_object().if_contains(field);if(!prop||!prop->is_object())return false;
        const auto& schema=prop->as_object();const auto* type=schema.if_contains("type"),*min=schema.if_contains("minItems");
        return type&&type->is_string()&&view(type->as_string())=="array"&&schema.if_contains("items")&&min&&
            ((min->is_int64()&&min->as_int64()>0)||(min->is_uint64()&&min->as_uint64()>0));
    }
    Verdict Schemas::validate(std::string_view name, const boost::json::value& instance) const {
        const auto it = documents_.find(name);
        if (it == documents_.end()) return Verdict::indeterminate;
        return Validator{documents_}.node(it->second,instance,0);
    }
}
