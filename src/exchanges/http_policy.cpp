#include "exchanges/http_policy.hpp"
#include <algorithm>
#include <charconv>
#include <limits>

namespace quaxis::gateway::exchanges {
    namespace {
        namespace bj=boost::json;
        constexpr std::string_view bitget_demo_clock="bitget.uta.demo.market.instruments";
        const bj::value* field(const bj::value* value,std::string_view key) {
            return value&&value->is_object()?value->as_object().if_contains(key):nullptr;
        }
        std::optional<std::int64_t> integer(const bj::value* value) {
            if(!value)return {};
            if(value->is_int64())return value->as_int64();
            if(value->is_uint64()&&value->as_uint64()<=static_cast<std::uint64_t>(INT64_MAX))
                return static_cast<std::int64_t>(value->as_uint64());
            if(value->is_string()) {
                const auto& s=value->as_string();std::int64_t n=0;
                const auto [p,ec]=std::from_chars(s.data(),s.data()+s.size(),n);
                if(ec==std::errc{}&&p==s.data()+s.size())return n;
            }
            return {};
        }
        bool header_is(std::string_view name,std::string_view expected) noexcept {
            return std::ranges::equal(name,expected,[](char actual,char lower){
                if(actual>='A'&&actual<='Z')actual=static_cast<char>(actual-'A'+'a');
                return actual==lower;
            });
        }
    }
    bool is_server_time(std::string_view id) noexcept {
        return id=="bitget.uta.market.time"||id==bitget_demo_clock||id=="binance.spot.market.time"||id=="bingx.swap.market.time"||id=="bingx.vst.market.time"||
            id=="bybit.v5.market.time"||id=="gate.v4.spot.time";
    }
    std::string_view server_time_parameters(std::string_view id) noexcept {
        // Документированный Demo REST route с paptrading; запрашиваем один инструмент.
        return id==bitget_demo_clock?R"({"category":"SPOT","symbol":"BTCUSDT"})":"{}";
    }
    std::optional<std::int64_t> server_time_ms(const OperationIdentity& id,const bj::value& v,
        std::span<const std::pair<std::string,std::string>> headers) {
        if(id.id==bitget_demo_clock&&id.profile=="uta-v3-demo"&&id.environment==Environment::demo){
            // Quick Start: время приёма запроса и завершения обработки,
            // оба в миллисекундах. Не используем произвольные поля data.
            std::optional<std::int64_t> accepted,completed;
            for(const auto& [name,value]:headers){
                auto* stamp=header_is(name,"x-bg-request-accept-time")?&accepted:
                    header_is(name,"x-bg-response-complete-time")?&completed:nullptr;
                if(!stamp)continue;
                std::int64_t number=0;
                const auto* end=value.data()+value.size();
                const auto [last,error]=std::from_chars(value.data(),end,number);
                if(*stamp||error!=std::errc{}||last!=end||number<=0)return {};
                *stamp=number;
            }
            if(!accepted||!completed||*completed<*accepted||*completed-*accepted>10'000)return {};
            return *accepted+(*completed-*accepted)/2;
        }
        // Подтверждённые server time endpoints (не произвольный timestamp).
        // Bitget UTA/BingX swap: data.serverTime ms, Binance: serverTime ms.
        if(id.id=="bitget.uta.market.time"||id.id=="bingx.swap.market.time"||id.id=="bingx.vst.market.time")
            return integer(field(field(&v,"data"),"serverTime"));
        if(id.id=="binance.spot.market.time")return integer(field(&v,"serverTime"));
        // Bybit V5 /market/time документирует timeNano как строку ns.
        if(id.id=="bybit.v5.market.time"){
            auto nano=integer(field(field(&v,"result"),"timeNano"));
            if(nano&&*nano>0)return *nano/1000000;
        }
        if(id.id=="gate.v4.spot.time")return integer(field(&v,"server_time"));
        return {};
    }
    Throttle throttle(const OperationIdentity& id,unsigned status,std::string_view code) noexcept {
        // Источники: Binance Spot general REST; Bybit V5 rate limits/error;
        // BingX swap reference FREQUENCY_LIMIT. Bybit 403 может означать
        // геоограничение: защитный cooldown без утверждения причины.
        if((id.exchange=="binance"&&status==418)||(id.exchange=="bybit"&&status==403))return Throttle::blocked;
        if((id.exchange=="bybit"&&code=="10006")||(id.exchange=="bingx"&&code=="100410"))return Throttle::limited;
        return Throttle::none;
    }
}
