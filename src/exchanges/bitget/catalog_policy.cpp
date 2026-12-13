#include "exchanges/bitget/catalog_policy.hpp"
#include "exchanges/protocol_policy.hpp"
#include <charconv>
#include <algorithm>
#include <cstdint>
#include <string_view>

namespace quaxis::gateway::bitget
{
    namespace {
        namespace bj=boost::json;
        // В Bitget limit/cursor/timestamps передаются строками. Не меняем
        // wire representation, не используем double и не подставляем defaults.
        // from_chars проверяет также переполнение, знак и посторонние байты.
        bool unsigned_decimal(const bj::value* v,std::uint64_t& out) noexcept {
            if(!v || !v->is_string())return false;
            const auto& text=v->as_string();
            if(text.empty())return false;
            const auto* end=text.data()+text.size();
            const auto [last,error]=std::from_chars(text.data(),end,out,10);
            return error==std::errc{} && last==end;
        }
        bool bounded(const bj::object& params,std::string_view key,std::uint64_t maximum) noexcept {
            const auto* field=params.if_contains(key);
            if(!field)return true;
            std::uint64_t value=0;
            // Локально исключаем 0: это не документированный способ получить
            // неограниченную выборку. Верхняя граница взята из reference.
            return unsigned_decimal(field,value) && value>=1 && value<=maximum;
        }
        bool time_window(const bj::object& params,bool bounded_history) noexcept {
            const auto* start=params.if_contains("startTime");
            const auto* end=params.if_contains("endTime");
            std::uint64_t a=0,b=0;
            if((start && !unsigned_decimal(start,a)) || (end && !unsigned_decimal(end,b)))return false;
            if(!start || !end)return true;
            if(a>b)return false;
            constexpr std::uint64_t ninety_days_ms=90ULL*24ULL*60ULL*60ULL*1000ULL;
            return !bounded_history || b-a<=ninety_days_ms;
        }
    }

    bool validate_market_request(const catalog::Operation& op,const bj::object& params) noexcept {
        // Точка расширения доверенного адаптера, а не hook из JSON. Вызов
        // после проверки схемы. Только рассмотренные GET UTA V3; остальные
        // операции сохраняют действующие правила и не получают разрешения.
        if(op.identity.profile!="uta-v3" || op.method!=catalog::Method::get)return true;
        const std::string_view path=op.path;
        // Дополнительные reviewed GET. Все даты — unsigned decimal ms;
        // сравнение и ограничения без floating point. Для выписок/истории
        // сохраняем документированные 30/90-дневные пределы окна, не вводим
        // wall-clock cutoff: запрос исторической даты законен на этапе компиляции.
        const bool ledger=path=="/api/v3/account/financial-records"||path=="/api/v3/account/funding-financial-records";
        const bool deposit=path=="/api/v3/account/deposit-records"||path=="/api/v3/account/withdrawal-records";
        const bool position_history=path=="/api/v3/position/history-position";
        const bool copy_history=path=="/api/v3/copy/futures/tpsl-order-history";
        const bool copy_read=path=="/api/v3/copy/futures/copy-profit-details"||path=="/api/v3/copy/futures/copy-transfer-record"||copy_history;
        if(ledger||deposit||position_history||copy_read||path=="/api/v3/trade/unfilled-orders"||path=="/api/v3/user/sub-list"){
            if(!bounded(params,"limit",100U)||!time_window(params,copy_history))return false;
            if(ledger||position_history){
                const auto* start=params.if_contains("startTime"),*end=params.if_contains("endTime");
                std::uint64_t a=0,b=0;
                constexpr std::uint64_t thirty_days_ms=30ULL*24ULL*60ULL*60ULL*1000ULL;
                if(start&&end&&(!unsigned_decimal(start,a)||!unsigned_decimal(end,b)||b<a||b-a>thirty_days_ms))return false;
            }
            // Документированная smallest orderId pagination. Не сужаем
            // произвольную длину идентификатора до машинного числа.
            if(deposit)if(const auto* cursor=params.if_contains("cursor")){
                if(!cursor->is_string()||cursor->as_string().empty()||!std::ranges::all_of(cursor->as_string(),[](char c){return c>='0'&&c<='9';}))return false;
            }
            // Список финансовых типов развивается у провайдера; оставляем
            // строковый фильтр открытым, но запрещаем управляющие символы
            // и whitespace. Не утверждаем выдуманный закрытый enum.
            if(ledger)if(const auto* type=params.if_contains("type")){
                if(!type->is_string()||!std::ranges::all_of(type->as_string(),[](char c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_';}))return false;
            }
            return true;
        }
        // Reality pagination and signed reads: limits are decimal strings.
        if(path.starts_with("/api/v3/reality/market/"))return bounded(params,"limit",100U);
        if(path=="/api/v3/market/interest-rate-history"||path=="/api/v3/account/convert-records"||
            path=="/api/v3/trade/fills"||path=="/api/v3/trade/history-orders"){
            if(!bounded(params,"limit",path=="/api/v3/market/interest-rate-history"?500U:100U)||!time_window(params,false))return false;
            const auto* start=params.if_contains("startTime"),*end=params.if_contains("endTime");
            std::uint64_t a=0,b=0;
            constexpr std::uint64_t thirty_days_ms=30ULL*24ULL*60ULL*60ULL*1000ULL;
            return !start||!end||(unsigned_decimal(start,a)&&unsigned_decimal(end,b)&&b>=a&&b-a<=thirty_days_ms);
        }
        if(path=="/api/v3/market/candles" || path=="/api/v3/market/history-candles"){
            const bool history=path=="/api/v3/market/history-candles";
            return bounded(params,"limit",history?100U:1000U) && time_window(params,history);
        }
        if(path=="/api/v3/market/orderbook" || path=="/api/v3/market/rpi-orderbook")
            return bounded(params,"limit",1000U);
        if(path=="/api/v3/market/fills" || path=="/api/v3/market/liquidations")
            return bounded(params,"limit",100U);
        if(path=="/api/v3/market/history-fund-rate" || path=="/api/v3/market/cash-dividend-records")
            return bounded(params,"limit",100U) && bounded(params,"cursor",100U);
        if(path=="/api/v3/public/annoucements")
            return bounded(params,"limit",10U) && time_window(params,false);
        return true;
    }

    catalog::Trust catalog_trust()
    {
        // Единственный live UTA V3 профиль; private auth разрешён только
        // для статически зарегистрированных read-контрактов.
        return {"bitget", {{"uta-v3", {"https://api.bitget.com", "/api/v3/", Environment::live}}},
            {"bitget-rest-v1"}, {"https://www.bitget.com/docs/uta/", "https://www.bitget.com/docs/catalog/",
                "https://www.bitget.com/legacy-docs/uta/"}, exchanges::bitget_protocols(), &validate_market_request};
    }
}
