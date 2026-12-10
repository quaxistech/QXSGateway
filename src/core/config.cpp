#include "core/config.hpp"
#include <qxs/config.hpp>
#include <array>
#include <type_traits>

namespace quaxis::gateway
{
    namespace {
        using qxs::FieldRule;
        using qxs::FieldType;
        constexpr qxs::JsonLimits config_limits{65536, 8, 256, 4096, 128};
        // Одна таблица связывает каждое JSON-поле с типизированным членом.
        // pointer-to-member не владеет объектом и не выполняет произвольный код.
        template<class Object, class Member> struct Binding {
            std::string_view name;
            Member Object::*member;
        };
        template<class O, class M, std::size_t N>
        qxs::Result<void> apply(const boost::json::object& input, O& object,
                                const std::array<Binding<O,M>,N>& bindings)
        {
            for (const auto& b : bindings) {
                if (const auto* v = input.if_contains(b.name)) {
                    auto number = qxs::integer_as_uint64(*v, 0, 1024ULL*1024ULL*1024ULL);
                    if (!number) return std::unexpected(number.error());
                    if constexpr (std::is_same_v<M, std::chrono::milliseconds>)
                        object.*(b.member) = M(static_cast<typename M::rep>(*number));
                    else object.*(b.member) = static_cast<M>(*number);
                }
            }
            return {};
        }
        constexpr std::array size_rules{
            Binding{"safe_read_retries", &Limits::safe_read_retries},
            Binding{"http_per_origin", &Limits::http_per_origin},
            Binding{"pending_requests", &Limits::pending_requests},
            Binding{"response_bytes", &Limits::response_bytes},
            Binding{"clients", &Limits::clients},
            Binding{"client_queue_messages", &Limits::client_queue_messages},
            Binding{"client_queue_bytes", &Limits::client_queue_bytes},
            Binding{"buffer_bytes", &Limits::buffer_bytes},
            Binding{"request_bytes", &Limits::request_bytes}};
        constexpr std::array duration_rules{
            Binding{"connect_timeout_ms", &Limits::connect_timeout},
            Binding{"total_timeout_ms", &Limits::total_timeout},
            Binding{"max_timeout_ms", &Limits::max_timeout},
            Binding{"unsubscribe_grace_ms", &Limits::unsubscribe_grace},
            Binding{"idle_timeout_ms", &Limits::idle_timeout},
            Binding{"reconnect_min_ms", &Limits::reconnect_min},
            Binding{"reconnect_max_ms", &Limits::reconnect_max}};
        constexpr std::array runtime_sizes{
            Binding{"worker_threads", &Settings::worker_threads},
            Binding{"worker_queue", &Settings::worker_queue},
            Binding{"io_threads", &Settings::io_threads},
            Binding{"log_queue", &Settings::log_queue}};
        constexpr std::array runtime_durations{
            Binding{"startup_timeout_ms", &Settings::startup_timeout},
            Binding{"shutdown_timeout_ms", &Settings::shutdown_timeout}};
        template<class A, class B, std::size_t N, std::size_t M>
        constexpr auto fields(const std::array<A,N>& a, const std::array<B,M>& b)
        {
            std::array<FieldRule,N+M> result{};
            std::size_t i = 0;
            for (const auto& x : a) result[i++] = {x.name, FieldType::integer, false};
            for (const auto& x : b) result[i++] = {x.name, FieldType::integer, false};
            return result;
        }
        qxs::Result<Settings> decode(const boost::json::object& o)
        {
            constexpr std::array root{
                FieldRule{"schema_version",FieldType::integer},
                FieldRule{"limits",FieldType::object,false},
                FieldRule{"runtime",FieldType::object,false},
                FieldRule{"debug_logging",FieldType::boolean,false}};
            if (auto r = qxs::validate_fields(o, root); !r) return std::unexpected(r.error().code);
            if (auto v = qxs::integer_as_uint64(o.at("schema_version"),1,1); !v)
                return std::unexpected(v.error());
            Settings s;
            if (const auto* l = o.if_contains("limits")) {
                const auto& obj = l->as_object();
                constexpr auto rules = fields(size_rules, duration_rules);
                if (auto v = qxs::validate_fields(obj, rules); !v) return std::unexpected(v.error().code);
                if (auto v = apply(obj,s.limits,size_rules); !v) return std::unexpected(v.error());
                if (auto v = apply(obj,s.limits,duration_rules); !v) return std::unexpected(v.error());
            }
            if (const auto* r = o.if_contains("runtime")) {
                const auto& obj = r->as_object();
                constexpr auto rules = fields(runtime_sizes, runtime_durations);
                if (auto v = qxs::validate_fields(obj, rules); !v) return std::unexpected(v.error().code);
                if (auto v = apply(obj,s,runtime_sizes); !v) return std::unexpected(v.error());
                if (auto v = apply(obj,s,runtime_durations); !v) return std::unexpected(v.error());
            }
            if (const auto* d = o.if_contains("debug_logging")) s.debug_logging = d->as_bool();
            if (auto v = validate(s); !v) return std::unexpected(v.error());
            return s;
        }
    }
    qxs::Result<Settings> load_settings(const std::filesystem::path& path)
    {
        auto o = qxs::load_config(path, config_limits);
        if (!o) return std::unexpected(o.error());
        return decode(*o);
    }
    qxs::Result<Settings> parse_settings(std::string_view text)
    {
        auto o = qxs::parse_config(text, config_limits);
        if (!o) return std::unexpected(o.error());
        return decode(*o);
    }
}
