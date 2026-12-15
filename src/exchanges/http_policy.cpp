#include "exchanges/http_policy.hpp"
#include <charconv>
#include <limits>

namespace quaxis::gateway::exchanges {
    namespace {
        namespace bj=boost::json;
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
    }
    bool is_server_time(std::string_view id) noexcept {
        return id=="bitget.uta.market.time"||id=="bitget.uta.demo.market.time"||id=="binance.spot.market.time"||id=="bingx.swap.market.time"||
            id=="bybit.v5.market.time"||id=="gate.v4.spot.time";
    }
    std::optional<std::int64_t> server_time_ms(const OperationIdentity& id,const bj::value& v) {
        // Подтверждённые server time endpoints (не произвольный timestamp).
        // Bitget UTA/BingX swap: data.serverTime ms, Binance: serverTime ms.
        if(id.id=="bitget.uta.market.time"||id.id=="bitget.uta.demo.market.time"||id.id=="bingx.swap.market.time")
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
