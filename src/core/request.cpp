#include "core/request.hpp"
#include <qxs/config.hpp>
#include <array>
#include <utility>

namespace quaxis::gateway
{
    std::expected<RequestDocument, Failure> parse_call(std::string_view text, const Limits& limits)
    {
        using qxs::FieldRule;
        using qxs::FieldType;
        auto bad = [](std::error_code ec = {}) {
            return std::unexpected(Failure{Status::invalid_request, ec});
        };
        try {
            qxs::JsonLimits json_limits;
            json_limits.max_bytes = limits.request_bytes;
            auto o = qxs::parse_config(text,json_limits);
            if (!o) return bad(o.error());
            constexpr std::array rules{
                FieldRule{"request_id",FieldType::string},
                FieldRule{"operation",FieldType::string},
                FieldRule{"params",FieldType::object},
                FieldRule{"account_ref",FieldType::string,false},
                FieldRule{"command_id",FieldType::string,false},
                FieldRule{"timeout_ms",FieldType::integer,false},
                FieldRule{"max_age_ms",FieldType::integer,false}};
            if (auto r = qxs::validate_fields(*o,rules); !r) return bad(r.error().code);
            auto string = [](const boost::json::value& v) {
                const auto& s = v.as_string(); return std::string(s.data(),s.size());
            };
            CallFields c{};
            c.request_id = string(o->at("request_id"));
            c.operation = string(o->at("operation"));
            if (const auto* v = o->if_contains("account_ref")) c.account_ref = string(*v);
            if (const auto* v = o->if_contains("command_id")) c.command_id = string(*v);
            auto read_ms = [&](const char* key, std::optional<std::chrono::milliseconds>& target) -> qxs::Result<void> {
                if (const auto* v = o->if_contains(key)) {
                    auto n = qxs::integer_as_uint64(*v,0,86400000);
                    if (!n) return std::unexpected(n.error());
                    target = std::chrono::milliseconds(static_cast<std::int64_t>(*n));
                }
                return {};
            };
            if (auto v = read_ms("timeout_ms",c.timeout); !v) return bad(v.error());
            if (auto v = read_ms("max_age_ms",c.max_age); !v) return bad(v.error());
            if (auto v = validate_call_fields(c,limits); !v) return std::unexpected(v.error());
            return RequestDocument{std::move(c),std::move(o->at("params").as_object()),std::string(text)};
        } catch (const std::bad_alloc&) {
            return std::unexpected(Failure{Status::overloaded,std::make_error_code(std::errc::not_enough_memory)});
        }
    }
}
