#include "exchanges/bitget/reviewed_rest.hpp"
#include "exchanges/bitget/catalog_policy.hpp"
#include <arpa/inet.h>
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
        // Ограничения отдельных проверенных GET. Ноль для limit/page означает
        // отсутствие этого параметра в правиле; time=true проверяет даты.
        struct ReadRule {
            std::string_view path;
            std::uint64_t limit=0,page_num=0,page_size=0,page_no=0,days=0;
            bool time=false,paired=false,numeric_cursor=false,leverage=false,
                positive_amount=false,uta_transfer=false,reality_symbol=false,cfd_page=false;
        };
        constexpr ReadRule r10_reads[]{
            {"/api/v3/account/pre-set-leverage",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,true,false,false,false,false},
            {"/api/v3/account/sub-transfer-record",100ULL,0ULL,0ULL,0ULL,90ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/account/sub-deposit-records",100ULL,0ULL,0ULL,0ULL,0ULL,true,false,true,false,false,false,false,false},
            {"/api/v3/account/transferable-coins",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,true,false,false},
            {"/api/v3/user/sub-api-list",100ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/account/sub-unified-assets",50ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/convert/small-assets-history",100ULL,0ULL,0ULL,0ULL,30ULL,true,false,true,false,false,false,false,false},
            {"/api/v3/user/rate-limit-quota",100ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/trade/grid/bot-detail",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/trade/grid/list-details",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/trade/grid/neutral-bot-detail",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/trade/grid/neutral-list-details",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/trade/history-strategy-orders",100ULL,0ULL,0ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/trade/strategy-sub-orders",100ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/trade/unfilled-strategy-orders",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/account/move-position-history",100ULL,0ULL,0ULL,0ULL,90ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/loan/borrow-history",0ULL,18446744073709551615ULL,100ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/loan/borrow-ongoing",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/loan/coins",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/loan/debts",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/loan/interest",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,true,false,false,false},
            {"/api/v3/loan/reduces",0ULL,18446744073709551615ULL,100ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/loan/pledge-rate-history",0ULL,18446744073709551615ULL,100ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/loan/repay-history",0ULL,18446744073709551615ULL,100ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/earn/cashplus/history-orders",100ULL,0ULL,0ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/earn/cashplus/positions",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/cashplus/redeem-info",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/cashplus/redeem-result",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/cashplus/subscribe-info",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/cashplus/subscribe-result",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/elite-assets",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/elite-product",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/elite-records",100ULL,0ULL,0ULL,0ULL,90ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/earn/elite-subscribe-info",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/elite-subscribe-result",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/earn/elite-redeem-info",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/ins-loan/loan-order",0ULL,0ULL,0ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/ins-loan/ensure-coins-convert",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/ins-loan/product-infos",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/ins-loan/repaid-history",100ULL,0ULL,0ULL,0ULL,0ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/ins-loan/risk-unit",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/ins-loan/symbols",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/custody/assets",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/custody/binding-info",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/custody/delegated-records",100ULL,0ULL,0ULL,0ULL,90ULL,true,true,false,false,false,false,false,false},
            {"/api/v3/custody/settlement-records",20ULL,0ULL,0ULL,0ULL,90ULL,true,true,false,false,false,false,false,false},
            {"/api/v3/account/reality-fills",100ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,true,false},
            {"/api/v3/account/reality-orderbook",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,true,false},
            {"/api/v3/account/reality-orderbook-segmented",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,true,false},
            {"/api/v3/account/stp-groups",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/cfd/account/instruments",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/cfd/market/history-candlestick",100ULL,0ULL,0ULL,0ULL,90ULL,true,false,false,false,false,false,false,false},
            {"/api/v3/cfd/market/tickers",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/cfd/trade/current-positions",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
            {"/api/v3/cfd/trade/history-order",50ULL,0ULL,0ULL,18446744073709551615ULL,30ULL,true,false,false,false,false,false,false,true},
            {"/api/v3/cfd/trade/unfilled-order",0ULL,0ULL,0ULL,0ULL,0ULL,false,false,false,false,false,false,false,false},
        };
        std::string_view text_field(const bj::object& params,std::string_view key) noexcept {
            const auto* v=params.if_contains(key);
            if(!v||!v->is_string())return {};
            const auto& s=v->as_string();return {s.data(),s.size()};
        }
        bool positive_decimal(std::string_view s) noexcept {
            // Не округляем денежные величины. Только положительная десятичная
            // строка без знака, экспоненты или лишних символов.
            if(s.empty()||s.front()=='.'||s.back()=='.')return false;
            bool point=false,nonzero=false;
            for(char c:s){
                if(c=='.'&&!point){point=true;continue;}
                if(c<'0'||c>'9')return false;
                nonzero=nonzero||c!='0';
            }
            return nonzero;
        }
        bool validate_r10(const ReadRule& r,const bj::object& params) noexcept {
            if((r.limit&&!bounded(params,"limit",r.limit))||
                (r.page_num&&!bounded(params,"pageNum",r.page_num))||
                (r.page_size&&!bounded(params,"pageSize",r.page_size))||
                (r.page_no&&!bounded(params,"pageNo",r.page_no)))return false;
            if(r.time){
                const auto* start=params.if_contains("startTime"),*end=params.if_contains("endTime");
                std::uint64_t a=0,b=0;
                if((start&&!unsigned_decimal(start,a))||(end&&!unsigned_decimal(end,b)))return false;
                if(r.paired&&bool(start)!=bool(end))return false;
                if(start&&end&&(b<a||(r.days&&b-a>r.days*86400000ULL)))return false;
            }
            if(r.numeric_cursor&&params.if_contains("cursor")){
                const auto token=text_field(params,"cursor");
                if(token.empty()||!std::ranges::all_of(token,[](char c){return c>='0'&&c<='9';}))return false;
            }
            if(r.leverage){
                const auto category=text_field(params,"category"),mode=text_field(params,"marginMode");
                if(category=="MARGIN"?text_field(params,"coin").empty():text_field(params,"symbol").empty())return false;
                const bool general=params.if_contains("leverage")!=nullptr;
                const bool long_side=params.if_contains("longLeverage")!=nullptr;
                const bool short_side=params.if_contains("shortLeverage")!=nullptr;
                if(mode=="cross"&&(!general||long_side||short_side))return false;
                if(mode=="isolated"&&!general&&!long_side&&!short_side)return false;
                for(const char* key:{"leverage","longLeverage","shortLeverage"})
                    if(params.if_contains(key)&&!positive_decimal(text_field(params,key)))return false;
            }
            if(r.positive_amount&&!positive_decimal(text_field(params,"pledgeAmount")))return false;
            if(r.uta_transfer&&((text_field(params,"fromType")=="uta")== (text_field(params,"toType")=="uta")))return false;
            if(r.reality_symbol){const auto symbol=text_field(params,"symbol");if(symbol.size()<2||(symbol.front()!='R'&&symbol.front()!='r'))return false;}
            if(r.cfd_page){std::uint64_t page=0;const auto* field=params.if_contains("pageNo");
                if(field&&(!unsigned_decimal(field,page)||(page>1&&text_field(params,"cursor").empty())))return false;}
            return true;
        }
        // Входные правила одиночных торговых команд UTA V3. Проверка
        // инструмента, minQty/priceMultiplier и режима позиции остаётся
        // за биржей: здесь не угадываем их из названия символа.
        bool client_oid(std::string_view id) noexcept {
            return !id.empty()&&id.size()<=32U&&std::ranges::all_of(id,[](char c){
                return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c==':'||c=='/'||c=='_'||c=='-';});
        }
        bool order_id(std::string_view id) noexcept {
            return !id.empty()&&id.size()<=64U&&std::ranges::all_of(id,[](char c){return c>='0'&&c<='9';});
        }
        bool validate_order_write(std::string_view path,const bj::object& params) noexcept {
            const auto present=[&](std::string_view field){return params.if_contains(field)!=nullptr;};
            const auto str=[&](std::string_view field){return text_field(params,field);};
            if(path=="/api/v3/account/transfer"||path=="/api/v3/account/sub-transfer"){
                const auto type=[](std::string_view s){return s=="uta"||s=="spot";};
                const auto uid=[](std::string_view s){return !s.empty()&&s.size()<=20U&&std::ranges::all_of(s,[](char c){return c>='0'&&c<='9';});};
                if(!type(str("fromType"))||!type(str("toType"))||!positive_decimal(str("amount"))||str("amount").size()>64U||!valid_identifier(str("coin"),32U))return false;
                if(present("clientOid")&&(str("clientOid").size()!=32U||!std::ranges::all_of(str("clientOid"),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})))return false;
                if(path=="/api/v3/account/sub-transfer"){
                    if(!uid(str("fromUserId"))||!uid(str("toUserId")))return false;
                    return str("fromUserId")!=str("toUserId")||str("fromType")!=str("toType");
                }
                return str("fromType")!=str("toType");
            }
            if(path=="/api/v3/trade/place-batch"||path=="/api/v3/trade/cancel-batch"){
                const auto* orders=params.if_contains("orders");
                if(!orders||!orders->is_array()||orders->as_array().empty()||orders->as_array().size()>20U)return false;
                const bool place=path=="/api/v3/trade/place-batch";
                const auto& rows=orders->as_array();
                const auto* first=rows.front().if_object();if(!first)return false;
                const auto category=text_field(*first,"category");
                for(std::size_t i=0;i<rows.size();++i){
                    const auto* row=rows[i].if_object();
                    if(!row||text_field(*row,"category")!=category||!valid_identifier(text_field(*row,"symbol"),64U)||
                        !validate_order_write(place?"/api/v3/trade/place-order":"/api/v3/trade/cancel-order",*row))return false;
                    // Каждый элемент отмены выбирает ровно один ID;
                    // смешанные селекторы допустимы по официальному примеру.
                    const auto key=place||!row->if_contains("orderId")?"clientOid":"orderId";
                    const auto value=text_field(*row,key);
                    if(!value.empty())for(std::size_t j=0;j<i;++j)
                        if(text_field(rows[j].as_object(),key)==value)return false;
                }
                return true;
            }
            if(path=="/api/v3/trade/cancel-order"){
                if(present("clientOid")==present("orderId"))return false;
                return present("orderId")?order_id(str("orderId")):client_oid(str("clientOid"));
            }
            if(path!="/api/v3/trade/place-order")return true;
            const bool limit=str("orderType")=="limit",spot=str("category")=="SPOT";
            const bool future=!spot&&str("category")!="MARGIN";
            if(!positive_decimal(str("qty"))||limit!=present("price"))return false;
            for(const auto* field:{"price","takeProfit","stopLoss","tpLimitPrice","slLimitPrice"})
                if(present(field)&&!positive_decimal(str(field)))return false;
            if(present("clientOid")&&!client_oid(str("clientOid")))return false;
            if(!spot&&present("autoBorrow"))return false;
            if(!future&&(present("marginMode")||present("posSide")||present("reduceOnly")||present("tpTriggerBy")||present("slTriggerBy")))return false;
            if(present("posSide")&&present("reduceOnly"))return false;
            if(!limit&&(present("pxAmendType")||present("bboLevel")||(present("timeInForce")&&str("timeInForce")!="ioc")))return false;
            if((present("venue")||present("rTokenTimeInForce"))&&!spot)return false;
            if(present("rTokenTimeInForce")&&!limit)return false;
            if(present("slippageTolerance")){
                // Пересечение двух официальных редакций: 0.01..0.05,
                // до двух знаков после точки. Никакого floating point.
                const auto s=str("slippageTolerance");
                if(limit||s.size()!=4U||!s.starts_with("0.0")||s[3]<'1'||s[3]>'5')return false;
            }
            if(present("requestTime")!=present("receiveWindow"))return false;
            if(present("requestTime")){
                std::uint64_t time=0,window=0;
                if(!unsigned_decimal(params.if_contains("requestTime"),time)||time==0||
                   !unsigned_decimal(params.if_contains("receiveWindow"),window)||window<10U||window>60000U)return false;
            }
            const auto protection=[&](const char* trigger,const char* type,const char* price,const char* by){
                if(!present(trigger))return !present(type)&&!present(price)&&!present(by);
                if(str("category")=="COIN-FUTURES")return false;
                return (str(type)=="limit")==present(price);
            };
            return protection("takeProfit","tpOrderType","tpLimitPrice","tpTriggerBy")&&
                protection("stopLoss","slOrderType","slLimitPrice","slTriggerBy");
        }
        // Только документированные ограничения новых GET. Для CFD
        // financial-records отсутствует правило вычисления next cursor;
        // его не выводим из произвольного id ответа.
        bool validate_r11_read(std::string_view path,const bj::object& params) noexcept {
            if(path.starts_with("/api/v3/earn/savings/")||path.starts_with("/api/v3/earn/sharkfin/"))
                return bounded(params,"limit",100U)&&time_window(params,true);
            if(path.starts_with("/api/v3/copy/futures/"))
                return bounded(params,"limit",100U)&&time_window(params,false);
            if(path.starts_with("/api/v3/cfd/account/")){
                if(!bounded(params,"limit",50U)||!time_window(params,false))return false;
                const auto* start=params.if_contains("startTime"),*end=params.if_contains("endTime");
                std::uint64_t a=0,b=0;
                return !start||!end||(unsigned_decimal(start,a)&&unsigned_decimal(end,b)&&b>=a&&b-a<=30ULL*86400000ULL);
            }
            if(path=="/api/v3/ins-loan/ltv-convert")return !text_field(params,"riskUnitId").empty();
            if(path=="/api/v3/ins-loan/max-transferable")return !text_field(params,"fromUserId").empty();
            return true;
        }
        // r12: специализированное чтение. Все числовые лимиты и timestamps
        // проверяются точно; право доступа не выводится из значения фильтра.
        struct SpecializedReadRule {
            std::string_view path;
            std::uint64_t limit,page_size,days;
            bool paired;
        };
        constexpr SpecializedReadRule r12_reads[]{
            {"/api/v3/affiliate/customer-asset",0ULL,500ULL,0ULL,false},
            {"/api/v3/affiliate/customer-commission",1000ULL,0ULL,30ULL,true},
            {"/api/v3/affiliate/customer-deposit",0ULL,1000ULL,30ULL,true},
            {"/api/v3/affiliate/customer-kyc-result",1000ULL,0ULL,90ULL,true},
            {"/api/v3/affiliate/customer-list",0ULL,1000ULL,30ULL,true},
            {"/api/v3/affiliate/customer-trade-volume",0ULL,1000ULL,30ULL,true},
            {"/api/v3/affiliate/sub-affiliate-commission",100ULL,0ULL,7ULL,true},
            {"/api/v3/affiliate/sub-affiliate-info",100ULL,0ULL,30ULL,false},
            {"/api/v3/affiliate/sub-customer-list",100ULL,0ULL,30ULL,true},
            {"/api/v3/broker/all-sub-deposit-withdrawal",100ULL,0ULL,7ULL,true},
            {"/api/v3/broker/commission",0ULL,1000ULL,30ULL,true},
            {"/api/v3/broker/order-commission",500ULL,0ULL,30ULL,true},
            {"/api/v3/broker/rebate-info",0ULL,0ULL,0ULL,false},
            {"/api/v3/broker/subaccount-email",0ULL,0ULL,0ULL,false},
            {"/api/v3/broker/sub-list",100ULL,0ULL,0ULL,false},
            {"/api/v3/broker/total-commission",0ULL,0ULL,180ULL,true},
            {"/api/v3/broker/trade-volume",0ULL,1000ULL,30ULL,true},
            {"/api/v3/p2p/balance",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/ad-info",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/ad-limit",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/ad-list",10ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/exchange-rate",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/my-ads",10ULL,0ULL,30ULL,false},
            {"/api/v3/p2p/all-orders",10ULL,0ULL,30ULL,false},
            {"/api/v3/p2p/order-info",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/pending-orders",10ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/currencies",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/pay-method",0ULL,0ULL,0ULL,false},
            {"/api/v3/p2p/user-info",0ULL,0ULL,0ULL,false},
        };
        bool validate_specialized_read(const SpecializedReadRule& rule,const bj::object& params) noexcept {
            constexpr auto uint_max=std::uint64_t{18446744073709551615ULL};
            if((rule.limit&&!bounded(params,"limit",rule.limit))||
               (rule.page_size&&!bounded(params,"pageSize",rule.page_size))||
               !bounded(params,"pageNo",uint_max)||!bounded(params,"pageNum",uint_max))return false;
            const auto* start=params.if_contains("startTime"),*end=params.if_contains("endTime");
            if(rule.paired&&bool(start)!=bool(end))return false;
            std::uint64_t a=0,b=0;
            if((start&&!unsigned_decimal(start,a))||(end&&!unsigned_decimal(end,b)))return false;
            if(start&&end&&(b<a||(rule.days&&b-a>rule.days*86400000ULL)))return false;
            if(rule.path=="/api/v3/broker/commission"&&params.if_contains("subBizType")){
                const auto type=text_field(params,"bizType"),sub=text_field(params,"subBizType");
                if(type=="spot")return sub=="spot_trade"||sub=="spot_margin";
                if(type=="futures")return sub=="usdt_futures"||sub=="usdc_futures"||sub=="coin_futures";
                return false;
            }
            if(rule.path=="/api/v3/p2p/ad-list"&&params.if_contains("amount"))
                return positive_decimal(text_field(params,"amount"));
            return true;
        }
        // Сравнение положительных decimal strings без double, преобразования
        // в integer или зависимости от locale. Ведущие/замыкающие нули не
        // меняют числовой порядок. Вызывается после positive_decimal.
        bool decimal_less(std::string_view a,std::string_view b) noexcept {
            const auto split=[](std::string_view v){
                const auto dot=v.find('.');auto integer=v.substr(0,dot);
                auto fraction=dot==v.npos?std::string_view{}:v.substr(dot+1);
                const auto first=integer.find_first_not_of('0');
                integer=first==integer.npos?std::string_view{}:integer.substr(first);
                return std::pair{integer,fraction};
            };
            const auto [ai,af]=split(a);const auto [bi,bf]=split(b);
            if(ai.size()!=bi.size())return ai.size()<bi.size();
            if(ai!=bi)return ai<bi;
            for(std::size_t n=0;n<std::max(af.size(),bf.size());++n){
                const char ac=n<af.size()?af[n]:'0',bc=n<bf.size()?bf[n]:'0';
                if(ac!=bc)return ac<bc;
            }
            return false;
        }
        // Проверка mutation contracts с внешней сверкой: общие числовые
        // ограничения, без торговых стратегий и угадывания provider limits.
        bool distinct_strings(const bj::value* field,std::size_t limit) noexcept {
            if(!field||!field->is_array())return false;
            const auto& a=field->as_array();if(a.empty()||a.size()>limit)return false;
            for(std::size_t i=0;i<a.size();++i){
                if(!a[i].is_string())return false;
                const auto& s=a[i].as_string();if(!valid_identifier({s.data(),s.size()},64U))return false;
                for(std::size_t j=0;j<i;++j)if(a[i]==a[j])return false;
            }return true;
        }
        // r18: UTA CFD, Copy Trading и Crypto Loans. Все денежные
        // параметры проверяются десятичными строками без округления.
        bool validate_product_command(std::string_view path,const bj::object& params) noexcept {
            const auto present=[&](std::string_view k){return params.if_contains(k)!=nullptr;};
            const auto str=[&](std::string_view k){return text_field(params,k);};
            const auto decimal=[&](std::string_view k){return !present(k)||(str(k).size()<=64U&&positive_decimal(str(k)));};
            const auto range=[&](std::string_view k,std::string_view low,std::string_view high){
                return !present(k)||(decimal(k)&&!decimal_less(str(k),low)&&!decimal_less(high,str(k)));};
            for(const auto* k:{"symbol","coin","loanCoin","pledgeCoin","projectId","strategyId","orderId","positionId"})
                if(present(k)&&!valid_identifier(str(k),64U))return false;
            for(const auto* k:{"amount","qty","price","takeProfit","stopLoss","loanAmount","pledgeAmount","marginPerOrder"})
                if(!decimal(k))return false;
            const auto leaf=path.substr(path.rfind('/')+1U);
            if(path=="/api/v3/cfd/account/transfer")return true;
            if(path.starts_with("/api/v3/cfd/trade/")){
                if(leaf=="place-order")return (str("orderType")=="limit")==present("price");
                if(leaf=="modify-order")return present("price")||present("takeProfit")||present("stopLoss");
                return leaf=="cancel-all"||leaf=="cancel-order"||leaf=="close-all-positions"||leaf=="close-positions";
            }
            if(path.starts_with("/api/v3/loan/")){
                if(leaf=="borrow")return present("loanAmount")!=present("pledgeAmount");
                if(leaf=="repay")return str("repayAll")=="yes"||present("amount");
                return leaf=="revise-pledge";
            }
            if(!path.starts_with("/api/v3/copy/futures/"))return false;
            // Списки источников передаются именно одной строкой, не массивом.
            const auto accounts=[](std::string_view s){
                unsigned seen=0;
                for(;;){
                    const auto comma=s.find(',');const auto item=s.substr(0,comma);
                    const unsigned bit=item=="funding"?1U:item=="uta"?2U:item=="otc"?4U:0U;
                    if(bit==0U||(seen&bit)!=0U)return false;
                    seen|=bit;if(comma==s.npos)return true;s.remove_prefix(comma+1U);
                }
            };
            if(leaf=="transfer"||leaf=="copy-transfer")return !present("inAccountType")||(str("type")=="in"&&accounts(str("inAccountType")));
            if(leaf=="follower-settings"||leaf=="modify-follower-settings"){
                if(!range("leverage","1","10")||!range("maxEntrySlippage","0.1","3")||
                   !range("maxMarginRatio","5","95")||!range("maxPostionValue","0","2000000"))return false;
                if(present("accountType")&&!accounts(str("accountType")))return false;
                if(leaf=="follower-settings")return !decimal_less(str("amount"),"50")&&(str("type")!="fixed_margin"||present("marginPerOrder"));
                return params.size()>1U;
            }
            return leaf=="close-all"||leaf=="close-positions"||leaf=="place-tpsl"||leaf=="modify-tpsl"||leaf=="cancel-tpsl"||leaf=="unfollow";
        }
        // r19: общая проверка новых административных, инвестиционных и
        // торговых команд. Никаких преобразований денежных строк в double.
        bool unique_csv(std::string_view s,std::size_t maximum,bool uid) noexcept {
            const auto original=s;std::size_t count=0;
            for(;;){
                const auto comma=s.find(',');const auto item=s.substr(0,comma);
                if(++count>maximum||!valid_identifier(item,uid?20U:64U)||(uid&&!order_id(item)))return false;
                auto previous=original.substr(0,original.size()-s.size());
                while(!previous.empty()){
                    const auto end=previous.find(',');if(previous.substr(0,end)==item)return false;
                    if(end==previous.npos)break;
                    previous.remove_prefix(end+1U);
                }
                if(comma==s.npos)return true;
                s.remove_prefix(comma+1U);
            }
        }
        bool r19_modify(const bj::object& params,bool strategy) noexcept {
            const auto present=[&](std::string_view k){return params.if_contains(k)!=nullptr;};
            const auto str=[&](std::string_view k){return text_field(params,k);};
            // Один точный идентификатор. Не допускаем неоднозначную пару
            // orderId/clientOid, даже если биржа обещает приоритет orderId.
            if(present("orderId")==present("clientOid")||
               (present("orderId")?!order_id(str("orderId")):!client_oid(str("clientOid"))))return false;
            if(!strategy&&(!valid_identifier(str("symbol"),64U)||(!present("qty")&&!present("price"))))return false;
            if(strategy&&params.size()<=1U)return false;
            for(const auto* k:{"price","qty","triggerPrice","triggerOrderPrice"})
                if(present(k)&&!positive_decimal(str(k)))return false;
            for(const auto* k:{"stopLoss","takeProfit","tpLimitPrice","slLimitPrice"})
                if(present(k)&&!str(k).empty()&&!positive_decimal(str(k))&&
                    (strategy||((std::string_view(k)!="stopLoss"&&std::string_view(k)!="takeProfit")||str(k)!="0")))return false;
            const auto spot=str("category")=="SPOT"||str("category")=="MARGIN";
            if(spot&&(str("tpTriggerBy")=="mark"||str("slTriggerBy")=="mark"))return false;
            if(str("tpOrderType")=="market"&&present("tpLimitPrice")&&!str("tpLimitPrice").empty())return false;
            if(str("slOrderType")=="market"&&present("slLimitPrice")&&!str("slLimitPrice").empty())return false;
            if(str("triggerOrderType")=="market"&&present("triggerOrderPrice"))return false;
            return true;
        }
        bool r19_stock(std::string_view path,const bj::object& params) noexcept {
            const auto present=[&](std::string_view k){return params.if_contains(k)!=nullptr;};
            const auto str=[&](std::string_view k){return text_field(params,k);};
            const auto positive=[&](std::string_view k){return !present(k)||positive_decimal(str(k));};
            if(path=="/api/v3/stockplus/asset/transfer")return positive_decimal(str("amount"));
            if(present("symbol")){
                const auto symbol=str("symbol");const auto dot=symbol.rfind('.');
                if(!valid_identifier(symbol,64U)||dot==symbol.npos||dot==0U||dot+1U==symbol.size())return false;
            }
            if(path=="/api/v3/stockplus/trade/cancel-order")return present("orderId")!=present("clientOid")&&
                (present("orderId")?order_id(str("orderId")):client_oid(str("clientOid")));
            for(const auto* k:{"submittedQuantity","quantity","submittedPrice","price","triggerPrice","trailingAmount","trailingPercent","monitorPrice"})
                if(!positive(k))return false;
            if(present("limitOffset")){
                auto s=str("limitOffset");if(s.starts_with('-'))s.remove_prefix(1);
                if(s!="0"&&!positive_decimal(s))return false;
            }
            if(present("trailingAmount")&&present("trailingPercent"))return false;
            if(path=="/api/v3/stockplus/trade/modify-order")return order_id(str("orderId"));
            if(path!="/api/v3/stockplus/trade/place-order")return false;
            const auto type=str("orderType");const bool trailing=type=="TSLPAMT"||type=="TSLPPCT";
            if((type=="LO"||type=="LIT")!=present("submittedPrice")||(type=="LIT"||type=="MIT")!=present("triggerPrice"))return false;
            if((type=="TSLPAMT")!=present("trailingAmount")||(type=="TSLPPCT")!=present("trailingPercent"))return false;
            if(!trailing&&(present("limitDepthLevel")||present("limitOffset")||present("monitorPrice")))return false;
            if(trailing){
                const auto* level=params.if_contains("limitDepthLevel");const bool zero=!level||(level->is_int64()?level->as_int64()==0:level->is_uint64()&&level->as_uint64()==0U);
                if(zero&&!present("limitOffset"))return false;
            }
            if(present("triggerCount")&&!trailing&&type!="LIT"&&type!="MIT")return false;
            if(str("symbol").ends_with(".US")&&!present("outsideRth"))return false;
            if((str("timeInForce")=="GoodTilDate")!=present("expireDate"))return false;
            if(present("expireDate")){
                const auto date=str("expireDate");if(date.size()!=10U||date[4]!='-'||date[7]!='-')return false;
                unsigned year=0,month=0,day=0;
                const auto part=[](std::string_view s,unsigned& value){const auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),value);return error==std::errc{}&&end==s.data()+s.size();};
                if(!part(date.substr(0,4),year)||!part(date.substr(5,2),month)||!part(date.substr(8,2),day)||year==0U||month<1U||month>12U)return false;
                constexpr unsigned days[]{31,28,31,30,31,30,31,31,30,31,30,31};
                const bool leap=year%4U==0U&&(year%100U!=0U||year%400U==0U);
                if(day<1U||day>days[month-1U]+(month==2U&&leap?1U:0U))return false;
            }
            return true;
        }
        std::optional<bool> validate_r19(std::string_view path,const bj::object& params) noexcept {
            const auto present=[&](std::string_view k){return params.if_contains(k)!=nullptr;};
            const auto str=[&](std::string_view k){return text_field(params,k);};
            const auto uid=[&](std::string_view k){return !present(k)||(order_id(str(k))&&str(k).size()<=20U);};
            const auto integer=[&](std::string_view k){std::uint64_t v=0;return present(k)&&unsigned_decimal(params.if_contains(k),v)&&v>0U;};
            if(path=="/api/v3/account/set-leverage"){
                const bool margin=str("category")=="MARGIN",isolated=str("marginMode")=="isolated";
                if(margin?(!present("coin")||present("symbol")||isolated):(!present("symbol")||present("coin")))return false;
                if(!valid_identifier(str(margin?"coin":"symbol"),64U))return false;
                for(const auto* k:{"leverage","longLeverage","shortLeverage"})if(present(k)&&!integer(k))return false;
                const bool pair=present("longLeverage")||present("shortLeverage");
                if(pair)return isolated&&present("longLeverage")&&present("shortLeverage")&&!present("posSide");
                return present("leverage")&&isolated==present("posSide");
            }
            if(path=="/api/v3/account/adjust-account-mode")return uid("targetUid")&&(!present("deltaSwitch")||str("mode")=="advanced");
            if(path=="/api/v3/account/set-collateral-type")return (str("collateralType")=="custom")==present("collateralCoins")&&
                (!present("collateralCoins")||unique_csv(str("collateralCoins"),100U,false));
            if(path=="/api/v3/convert/small-assets-trade")return distinct_strings(params.if_contains("fromCoinList"),100U);
            if(path=="/api/v3/user/create-sub")return true; // r26 retains the schema's length limit.
            if(path=="/api/v3/user/create-custody-sub")return !str("username").empty()&&
                std::ranges::all_of(str("username"),[](char c){return c>='a'&&c<='z';});
            if(path=="/api/v3/account/create-stp-groups")return !str("groupName").empty();
            if(path=="/api/v3/user/delete-sub"||path=="/api/v3/user/freeze-sub")return uid("subUid");
            if(path=="/api/v3/account/add-groups-members"||path=="/api/v3/account/remove-groups-members")return uid("groupId")&&unique_csv(str("uids"),50U,true);
            if(path=="/api/v3/user/set-rate-limit-quota"){
                if(!integer("quota"))return false;
                if(!present("uids"))return true;
                if(!distinct_strings(params.if_contains("uids"),50U))return false;
                for(const auto& v:params.at("uids").as_array()){
                    const auto& s=v.as_string();if(s.size()>20U||!order_id({s.data(),s.size()}))return false;
                }return true;
            }
            if(path.starts_with("/api/v3/earn/")){
                if(!positive_decimal(str("amount")))return false;
                for(const auto* k:{"productId","productSubId","orderId","coin"})if(present(k)&&!valid_identifier(str(k),64U))return false;
                if(path=="/api/v3/earn/elite-subscribe"&&str("paymentAccount")=="unified"&&str("coin")=="USDT")return false;
                return true;
            }
            if(path=="/api/v3/trade/modify-order")return r19_modify(params,false);
            if(path=="/api/v3/trade/modify-strategy-order")return r19_modify(params,true);
            if(path=="/api/v3/trade/cancel-strategy-order")return present("orderId")!=present("clientOid")&&
                (present("orderId")?order_id(str("orderId")):client_oid(str("clientOid")));
            if(path=="/api/v3/trade/batch-modify-order"){
                const auto* value=params.if_contains("orders");if(!value||!value->is_array())return false;
                const auto& orders=value->as_array();if(orders.empty()||orders.size()>20U)return false;
                std::string_view category;
                for(std::size_t i=0;i<orders.size();++i){
                    const auto* row=orders[i].if_object();if(!row||!r19_modify(*row,false))return false;
                    const auto cat=text_field(*row,"category");if(category.empty())category=cat;else if(category!=cat)return false;
                    for(const auto* k:{"orderId","clientOid"}){
                        const auto v=text_field(*row,k);if(v.empty())continue;
                        for(std::size_t j=0;j<i;++j)if(text_field(orders[j].as_object(),k)==v)return false;
                    }
                }return true;
            }
            if(path.starts_with("/api/v3/stockplus/"))return r19_stock(path,params);
            return std::nullopt;
        }
        // Вариант стратегии определяется только documented type. Поля иных
        // вариантов не игнорируются: такой запрос отклоняется до подписи.
        bool validate_strategy(const bj::object& p) noexcept {
            const auto has=[&](std::string_view k){return p.if_contains(k)!=nullptr;};
            const auto str=[&](std::string_view k){return text_field(p,k);};
            const auto type=has("type")?str("type"):std::string_view("tpsl");
            const auto category=str("category");const bool spot=category=="SPOT",cash=spot||category=="MARGIN";
            if(!valid_identifier(str("symbol"),64U)||(has("clientOid")&&!client_oid(str("clientOid")))||
                (cash&&(has("marginMode")||has("posSide")||has("reduceOnly"))))return false;
            if(has("qty")&&!positive_decimal(str("qty")))return false;
            const auto allowed=[&](std::initializer_list<std::string_view> extra){
                for(const auto& item:p){const std::string_view k{item.key().data(),item.key().size()};
                    if(k=="category"||k=="symbol"||k=="type"||k=="side"||k=="qty"||k=="posSide"||k=="marginMode"||k=="clientOid")continue;
                    if(std::ranges::find(extra,k)==extra.end())return false;
                }return true;
            };
            const auto positive=[&](const bj::object& row,std::initializer_list<std::string_view> names){
                for(auto name:names)if(row.if_contains(name)&&!positive_decimal(text_field(row,name)))return false;
                return true;
            };
            if(type=="tpsl"){
                if(!allowed({"reduceOnly","slLimitPrice","slOrderType","slTriggerBy","stopLoss","takeProfit","tpLimitPrice","tpOrderType","tpTriggerBy","tpslMode"})||
                    (!has("takeProfit")&&!has("stopLoss"))||!positive(p,{"stopLoss","takeProfit","slLimitPrice","tpLimitPrice"}))return false;
                if((str("slOrderType")=="limit")!=has("slLimitPrice")||(str("tpOrderType")=="limit")!=has("tpLimitPrice"))return false;
                if(!has("stopLoss")&&(has("slOrderType")||has("slTriggerBy")))return false;
                if(!has("takeProfit")&&(has("tpOrderType")||has("tpTriggerBy")))return false;
                if(str("tpslMode")=="partial"&&!has("qty"))return false;
                if(cash&&(str("slTriggerBy")=="mark"||str("tpTriggerBy")=="mark"))return false;
                return true;
            }
            if(!has("side")||!has("qty"))return false;
            if(type=="trigger")return allowed({"reduceOnly","triggerBy","triggerOrderPrice","triggerOrderType","triggerPrice"})&&
                has("triggerPrice")&&has("triggerOrderType")&&positive(p,{"triggerPrice","triggerOrderPrice"})&&
                (str("triggerOrderType")=="limit")==has("triggerOrderPrice")&&(!cash||str("triggerBy")!="mark");
            if(type=="oco"&&!cash)return false;
            if(type!="oco"&&(category=="MARGIN"||category=="COIN-FUTURES"))return false;
            const auto key=type=="oco"?"ocoParams":type=="trailing_stop"?"trailingStopParams":type=="iceberg"?"icebergParams":type=="twap"?"twapParams":"";
            if(*key=='\0'||!allowed({key}))return false;
            const auto* v=p.if_contains(key);if(!v||!v->is_array()||v->as_array().size()!=1U)return false;
            const auto* o=v->as_array().front().if_object();if(!o)return false;
            const auto nested=[&](std::string_view k){return text_field(*o,k);};
            const auto present=[&](std::string_view k){return o->if_contains(k)!=nullptr;};
            if(type=="oco")return positive(*o,{"ocoLimitPrice","ocoTriggerPrice","ocoOrderPrice"})&&
                (nested("ocoOrderType")=="limit")==present("ocoOrderPrice");
            if(type=="trailing_stop")return positive(*o,{"activationPrice","trailVariance","preOrderPrice"})&&
                (nested("preOrderType")=="limit")==present("preOrderPrice")&&(!spot||nested("activationType")=="market")&&
                (nested("trailType")!="ratio"||(!decimal_less(nested("trailVariance"),"0.1")&&!decimal_less(spot?"20":"10",nested("trailVariance"))));
            if(type=="iceberg"){
                const bool quantity=nested("splitMode")=="quantity";
                if(quantity!=present("qtyPerOrder")||quantity==present("splitOrderNumbers")||
                    !positive(*o,{"qtyPerOrder","distance","fixedPrice","priceLimit"}))return false;
                if(!quantity){std::uint64_t n=0;if(!unsigned_decimal(o->if_contains("splitOrderNumbers"),n)||n<1U||n>100U)return false;}
                const auto preference=nested("orderPreference");
                if(preference=="fixed_price")return present("fixedPrice")&&!present("distance")&&!present("fixedDistanceType")&&!present("executionStrategy")&&!present("priceLimit");
                if(present("fixedPrice"))return false;
                if(preference=="fixed_distance")return present("distance")&&!present("executionStrategy");
                return !present("distance")&&!present("fixedDistanceType");
            }
            std::uint64_t duration=0;if(!unsigned_decimal(o->if_contains("duration"),duration)||duration<1U||duration>1440U)return false;
            for(const auto* k:{"limitOffsetPercentage","limitOffsetSpread","twapTerminationPrice","twapTriggerPrice"}){
                const auto num=nested(k);if(present(k)&&(!positive_decimal(num)||(num.size()>1U&&num.front()=='0'&&num[1]!='.')))return false;
            }
            if(nested("orderType")!="limit")return !present("limitOffsetType")&&!present("limitOffsetPercentage")&&!present("limitOffsetSpread");
            if(nested("limitOffsetType")=="spread")return present("limitOffsetSpread")&&!present("limitOffsetPercentage");
            return present("limitOffsetPercentage")&&!present("limitOffsetSpread")&&
                !decimal_less(nested("limitOffsetPercentage"),"0.001")&&!decimal_less("0.1",nested("limitOffsetPercentage"));
        }
        std::optional<bool> validate_r20(std::string_view path,const bj::object& p) noexcept {
            const auto has=[&](std::string_view k){return p.if_contains(k)!=nullptr;};
            const auto str=[&](std::string_view k){return text_field(p,k);};
            const auto uid=[&](std::string_view k){return order_id(str(k))&&str(k).size()<=20U;};
            if(path=="/api/v3/account/deposit-address"||path=="/api/v3/account/sub-deposit-address"){
                if(!valid_identifier(str("coin"),32U)||(has("chain")&&!valid_identifier(str("chain"),64U))||(has("subUid")&&!uid("subUid")))return false;
                if(has("size"))return (str("coin")=="BTC"||str("coin")=="btc")&&(str("chain")=="LIGHTNING"||str("chain")=="lightning")&&
                    positive_decimal(str("size"))&&!decimal_less(str("size"),"0.000001")&&!decimal_less("0.001",str("size"));
                // Invoice amount is explicitly required locally for Lightning.
                return str("chain")!="LIGHTNING"&&str("chain")!="lightning";
            }
            if(path=="/api/v3/account/cancel-withdrawal")return has("orderId")!=has("clientOid")&&
                (!has("orderId")||order_id(str("orderId")))&&(!has("clientOid")||valid_identifier(str("clientOid"),64U));
            if(path=="/api/v3/account/withdrawal"||path=="/api/v3/broker/sub-withdrawal"){
                const bool broker=path=="/api/v3/broker/sub-withdrawal";const auto method=str(broker?"dest":"transferType");
                const auto address=str("address");const auto amount=str(broker?"amount":"size");
                if(!valid_identifier(str("coin"),32U)||!positive_decimal(amount)||address.empty()||
                    !std::ranges::all_of(address,[](char c){return c>='!'&&c<='~';})||(broker&&!uid("subUid")))return false;
                if(has("clientOid")&&!client_oid(str("clientOid")))return false;
                if(method=="on_chain"){
                    if(!has("chain")||!valid_identifier(str("chain"),64U)||has("innerToType")||has("areaCode"))return false;
                }else{
                    if(has("chain")||has("tag"))return false;
                    const auto inner=str("innerToType");
                    if(inner.empty()||inner=="uid"){if(!order_id(address)||has("areaCode"))return false;}
                    else if(inner=="email"){const auto at=address.find('@');if(has("areaCode")||at==0U||at==address.npos||at+1U==address.size()||address.find('@',at+1U)!=address.npos)return false;}
                    else if(inner=="mobile"){if(!has("areaCode")||!order_id(address)||!order_id(str("areaCode")))return false;}
                }
                if(has("identityType")){
                    if(str("identityType")=="company"){if(!has("companyName")||has("firstName")||has("lastName"))return false;}
                    else if(!has("firstName")||!has("lastName")||has("companyName"))return false;
                }else if(has("companyName")||has("firstName")||has("lastName"))return false;
                if(has("accountType")){auto types=str("accountType");if(!unique_csv(types,3U,false))return false;
                    for(;;){const auto comma=types.find(',');const auto t=types.substr(0,comma);if(t!="funding"&&t!="uta"&&t!="otc")return false;
                        if(comma==types.npos)break;
                        types.remove_prefix(comma+1U);}}
                return true;
            }
            if(path=="/api/v3/account/sub-master-transfer")return valid_identifier(str("coin"),32U)&&positive_decimal(str("amount"))&&(!has("clientOid")||client_oid(str("clientOid")));
            if(path=="/api/v3/account/move-positions"){
                if(!uid("fromUid")||!uid("toUid")||str("fromUid")==str("toUid"))return false;
                const auto* v=p.if_contains("positionList");if(!v||!v->is_array())return false;const auto& a=v->as_array();
                if(a.empty()||a.size()>10U)return false;
                for(std::size_t i=0;i<a.size();++i){const auto* row=a[i].if_object();if(!row)return false;
                    const auto symbol=text_field(*row,"symbol"),side=text_field(*row,"side");
                    if(!valid_identifier(symbol,64U)||!positive_decimal(text_field(*row,"qty")))return false;
                    for(std::size_t j=0;j<i;++j)if(text_field(a[j].as_object(),"symbol")==symbol&&text_field(a[j].as_object(),"side")==side)return false;
                }return true;
            }
            if(path=="/api/v3/earn/cashplus/subscribe"){
                const auto amount=str("amount");if(!positive_decimal(amount)||(amount.size()>1U&&amount.front()=='0'&&amount[1]!='.')||!valid_identifier(str("productSubId"),64U))return false;
                if(has("idempotentNo")&&!client_oid(str("idempotentNo")))return false;
                if(has("accountType")){auto types=str("accountType");if(!unique_csv(types,3U,false))return false;
                    for(;;){const auto comma=types.find(',');const auto t=types.substr(0,comma);if(t!="funding"&&t!="uta"&&t!="otc")return false;
                        if(comma==types.npos)break;
                        types.remove_prefix(comma+1U);}}
                return true;
            }
            if(path=="/api/v3/trade/place-strategy-order")return validate_strategy(p);
            if(path=="/api/v3/trade/place-reality-order"||path=="/api/v3/trade/cancel-reality-order"){
                const auto symbol=str("symbol");if(!valid_identifier(symbol,64U)||symbol.size()<2U||(symbol.front()!='r'&&symbol.front()!='R'))return false;
                if(has("clientOid")&&!client_oid(str("clientOid")))return false;
                if(path.ends_with("cancel-reality-order"))return has("orderId")!=has("clientOid")&&(!has("orderId")||order_id(str("orderId")));
                return positive_decimal(str("qty"))&&(str("orderType")=="limit")==has("price")&&(!has("price")||positive_decimal(str("price")))&&(!has("rTokenTimeInForce")||str("orderType")=="limit");
            }
            if(path=="/api/v3/broker/create-sub")return valid_identifier(str("subaccountName"),64U);
            if(path=="/api/v3/broker/modify-sub")return uid("subUid")&&(has("status")||has("permList"));
            if(path=="/api/v3/broker/modify-subaccount-email"){
                const auto email=str("subaccountEmail");const auto at=email.find('@');return uid("subUid")&&at!=email.npos&&at>0U&&at+1U<email.size()&&
                    email.find('@',at+1U)==email.npos&&std::ranges::all_of(email,[](char c){return c>' '&&c<='~';});
            }
            if(path=="/api/v3/broker/sub-deposit-address")return uid("subUid")&&valid_identifier(str("coin"),32U)&&(!has("chain")||valid_identifier(str("chain"),64U));
            if(path=="/api/v3/ins-loan/bind-uid")return uid("uid")&&(!has("riskUnitId")||(uid("riskUnitId")&&str("uid")!=str("riskUnitId")));
            return std::nullopt;
        }
        bool validate_r23(std::string_view path,const bj::object& p) noexcept {
            const auto str=[&](std::string_view k){return text_field(p,k);};
            const auto has=[&](std::string_view k){return p.if_contains(k)!=nullptr;};
            const auto id=[&](std::string_view k){return valid_identifier(str(k),64U);};
            if(path=="/api/v3/tax/records"){
                std::uint64_t start=0,end=0;
                return unsigned_decimal(p.if_contains("startTime"),start)&&unsigned_decimal(p.if_contains("endTime"),end)&&start>0&&end>=start&&end-start<=7ULL*86400000ULL&&bounded(p,"limit",500U)&&
                    (!has("marginType")||str("bizType")=="MARGIN")&&(!has("coin")||id("coin"))&&(!has("cursor")||id("cursor"));
            }
            if(path.starts_with("/api/v3/p2p/")){
                if(path.ends_with("order-pay")||path.ends_with("order-release"))return id("orderId");
                if(path.ends_with("ad-operate"))return id("advId");
                const bool create=path.ends_with("ad-create");
                if(!create&&!path.ends_with("ad-update"))return false;
                if(create?(!id("token")||!id("fiat")):!id("advId"))return false;
                for(const auto* k:{"price","minAmount","maxAmount","quantity"})if(has(k)&&!positive_decimal(str(k)))return false;
                if(has("premium")){
                    auto premium=str("premium");if(premium.starts_with('-'))premium.remove_prefix(1);
                    if(premium!="0"&&!positive_decimal(premium))return false;
                }
                if(has("minAmount")&&has("maxAmount")&&decimal_less(str("maxAmount"),str("minAmount")))return false;
                if(has("priceType")){if((str("priceType")=="fixed")!=has("price")||(str("priceType")=="floating")!=has("premium"))return false;}
                else if(has("price")&&has("premium"))return false;
                if(const auto* value=p.if_contains("payMethodIds")){
                    const auto* a=value->if_array();if(!a||a->empty())return false;
                    for(std::size_t i=0;i<a->size();++i){const auto& row=(*a)[i].as_object();
                        if(!valid_identifier(text_field(row,"payMethodId"),64U)||
                           (row.if_contains("userPayMethodId")&&!valid_identifier(text_field(row,"userPayMethodId"),64U))||
                           (create&&str("side")=="sell"&&!row.if_contains("userPayMethodId")))return false;
                        for(std::size_t j=0;j<i;++j)if((*a)[i]==(*a)[j])return false;
                    }
                }
                return true;
            }
            // Только уже проверенные schema полей: значения не подставляются
            // автоматически, пустой IP list означает именно удаление whitelist.
            const bool broker=path.starts_with("/api/v3/broker/");
            if(has("subUid")&&!order_id(str("subUid")))return false;
            if(has("apiKey")&&!std::ranges::all_of(str("apiKey"),[](char c){return c>='!'&&c<='~';}))return false;
            if(has("passphrase")){
                const auto pass=str("passphrase");if(!broker&&!std::ranges::all_of(pass,[](char c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9');}))return false;
                if(broker&&!std::ranges::all_of(pass,[](char c){return c>='!'&&c<='~';}))return false;
            }
            if(path=="/api/v3/user/sub-account/agent-create")return std::ranges::all_of(str("username"),[](char c){return c>='a'&&c<='z';});
            if(path=="/api/v3/user/create-sub-api"){
                const auto note=str("note");if(note.empty()||!((note.front()>='A'&&note.front()<='Z')||(note.front()>='a'&&note.front()<='z'))||!valid_identifier(note,50U))return false;
            }
            const auto* permissions=p.if_contains(broker?"permList":"permissions");
            const auto type=str(broker?"permType":path=="/api/v3/user/create-custody-sub-api"?"permissionType":"type");
            if(permissions&&!distinct_strings(permissions,broker?3U:2U))return false;
            if(path.ends_with("update-sub-api")&&(bool(permissions)!=!type.empty()||(!permissions&&!has("ips"))))return false;
            if(path.ends_with("modify-sub-apikey")&&(!permissions&&!has("ipList")&&!has("label")&&type.empty()))return false;
            if(broker&&permissions){for(const auto& permission:permissions->as_array())if(permission=="withdraw"&&type!="read_write")return false;}
            if(const auto* v=p.if_contains(broker?"ipList":"ips")){
                const auto& a=v->as_array();for(std::size_t i=0;i<a.size();++i){
                    const auto& address=a[i].as_string();in_addr ipv4{};in6_addr ipv6{};
                    if(address.find('\0')!=address.npos||(inet_pton(AF_INET,address.c_str(),&ipv4)!=1&&(!broker||inet_pton(AF_INET6,address.c_str(),&ipv6)!=1)))return false;
                    for(std::size_t j=0;j<i;++j)if(a[i]==a[j])return false;
                }
                if(broker&&permissions&&std::ranges::any_of(permissions->as_array(),[](const auto& x){return x=="withdraw";})&&a.empty())return false;
            }
            return true;
        }
        bool validate_external(std::string_view path,const bj::object& params) noexcept {
            if(const auto r=validate_r20(path,params);r.has_value())return *r;
            if(const auto r=validate_r19(path,params);r.has_value())return *r;
            if(path.starts_with("/api/v3/cfd/")||path.starts_with("/api/v3/copy/futures/")||path.starts_with("/api/v3/loan/"))
                return validate_product_command(path,params);
            const auto present=[&](std::string_view key){return params.if_contains(key)!=nullptr;};
            const auto str=[&](std::string_view key){return text_field(params,key);};
            const auto identifier=[&](std::string_view key){return !present(key)||valid_identifier(str(key),64U);};
            if(!identifier("symbol")||!identifier("coin")||!identifier("botId"))return false;
            if(path=="/api/v3/trade/cancel-symbol-order"||path=="/api/v3/trade/close-positions")return true;
            if(path=="/api/v3/trade/countdown-cancel-all"){
                std::uint64_t v=0;return unsigned_decimal(params.if_contains("countdown"),v)&&(v==0||(v>=5&&v<=60));
            }
            if(path.starts_with("/api/v3/account/fixed-loan/")){
                if(!positive_decimal(str("amount")))return false;
                if(path!="/api/v3/account/fixed-loan/borrow")return order_id(str("orderId"));
                std::uint64_t days=0;
                return unsigned_decimal(params.if_contains("term"),days)&&days>0;
            }
            if(path=="/api/v3/account/set-margin"||path=="/api/v3/account/borrow"){
                if(!positive_decimal(str("amount"))||str("amount").size()>64U)return false;
                return !present("clientOid")||str("clientOid").size()==32U;
            }
            if(path=="/api/v3/account/repay")return distinct_strings(params.if_contains("repayableCoinList"),100U)&&distinct_strings(params.if_contains("paymentCoinList"),100U);
            if(path=="/api/v3/account/deposit-account")return true;
            if(!path.starts_with("/api/v3/trade/grid/"))return false;
            const auto leaf=path.substr(path.rfind('/')+1);const auto spot=str("category")=="SPOT";
            if(leaf=="close-bot")return true;
            if(present("fundsSource")&&!distinct_strings(params.if_contains("fundsSource"),3U))return false;
            if(leaf=="add-investment")return positive_decimal(str("size"))&&str("size").size()<=64U&&
                (spot?!present("adjustType"):present("adjustType")&&!present("reinvestProfit"));
            const bool create=leaf=="create-bot"||leaf=="create-neutral-bot";
            const bool neutral=leaf=="create-neutral-bot"||leaf=="modify-neutral-bot"||leaf=="modify-neutral-grid-interval";
            const bool interval=leaf=="modify-grid-interval"||leaf=="modify-neutral-grid-interval";
            if(!create&&!interval&&leaf!="modify-bot"&&leaf!="modify-neutral-bot")return false;
            if(create||interval){
                if(!positive_decimal(str("minPrice"))||!positive_decimal(str("maxPrice"))||
                    str("minPrice").size()>64U||str("maxPrice").size()>64U||!decimal_less(str("minPrice"),str("maxPrice"))||!bounded(params,"gridNum",10000ULL))return false;
            }
            for(const auto* key:{"leverage","reservedMargin","stopLoss","takeProfit","stopUpwardPrice","triggerPrice"})
                if(present(key)&&(!positive_decimal(str(key))||str(key).size()>64U))return false;
            if(present("category")&&!spot&&(present("hodlMode")||present("terminationSell")))return false;
            if(spot&&(present("leverage")||present("reservedMargin")||present("lossReserve")||present("marketOpen")))return false;
            if(create&&!neutral&&!spot&&!present("gridType"))return false;
            const auto trigger=str("triggerCondition"),termination=str("terminationCondition");
            if(trigger=="price"&&!present("triggerPrice"))return false;
            if((trigger=="rsi"||trigger=="boll")&&!present("triggerParams"))return false;
            if(!termination.empty()&&!present("terminationParams"))return false;
            if(const auto* investments=params.if_contains("investmentAmount")){
                const auto* items=investments->if_array();if(!items||items->empty())return false;const auto& a=*items;
                for(std::size_t i=0;i<a.size();++i){
                    const auto* row=a[i].if_object();if(!row)return false;
                    const auto coin=text_field(*row,"coin"),amount=text_field(*row,"amount");
                    if(!valid_identifier(coin,64U)||!positive_decimal(amount)||amount.size()>64U)return false;
                    if(neutral&&coin!=(str("category")=="USDT-FUTURES"?"USDT":"USDC"))return false;
                    for(std::size_t j=0;j<i;++j)if(text_field(a[j].as_object(),"coin")==coin)return false;
                }
            }
            return true;
        }
        bool validate_read_post(std::string_view path,const bj::object& params) noexcept {
            const auto present=[&](std::string_view key){return params.if_contains(key)!=nullptr;};
            const auto str=[&](std::string_view key){return text_field(params,key);};
            if(path=="/api/v3/p2p/fee-simulate")return positive_decimal(str("amount"))&&valid_identifier(str("token"),64U)&&valid_identifier(str("fiat"),64U);
            if(path=="/api/v3/account/max-open-available"){
                const bool limit=str("orderType")=="limit";
                if(limit!=present("price"))return false;
                if(present("price")&&!positive_decimal(str("price")))return false;
                if(present("size")&&!positive_decimal(str("size")))return false;
                if(present("autoBorrow")&&str("category")!="SPOT")return false;
                return true;
            }
            const bool neutral=path=="/api/v3/trade/grid/validate-neutral";
            if(!neutral&&path!="/api/v3/trade/grid/validate")return false;
            if(!positive_decimal(str("minPrice"))||!positive_decimal(str("maxPrice"))||
               str("minPrice").size()>64U||str("maxPrice").size()>64U||!decimal_less(str("minPrice"),str("maxPrice"))||!bounded(params,"gridNum",10000ULL))return false;
            for(const auto* key:{"leverage","reservedMargin","stopLoss","takeProfit","stopUpwardPrice","triggerPrice"})
                if(present(key)&&!positive_decimal(str(key)))return false;
            const bool spot=str("category")=="SPOT";
            if(!neutral){
                if(!spot&&!present("gridType"))return false;
                if(!spot&&present("hodlMode"))return false;
                if(spot&&(present("leverage")||present("reservedMargin")||present("lossReserve")||present("marketOpen")))return false;
                const auto trigger=str("triggerCondition");
                if(trigger=="price"&&!present("triggerPrice"))return false;
                if((trigger=="rsi"||trigger=="boll")&&!present("triggerParams"))return false;
                if(present("terminationCondition")&&!present("terminationParams"))return false;
            }
            if(const auto* investments=params.if_contains("investmentAmount")){
                const auto* items=investments->if_array();if(!items||items->empty())return false;
                // No allocation in noexcept request check; arrays bounded by schema.
                for(std::size_t n=0;n<items->size();++n){
                    const auto* row=(*items)[n].if_object();if(!row)return false;
                    const auto coin=text_field(*row,"coin");
                    if(coin.empty()||!positive_decimal(text_field(*row,"amount")))return false;
                    if(neutral&&coin!=(str("category")=="USDT-FUTURES"?"USDT":"USDC"))return false;
                    for(std::size_t j=0;j<n;++j){const auto* earlier=(*items)[j].if_object();if(!earlier||text_field(*earlier,"coin")==coin)return false;}
                }
            }
            return true;
        }
        // Stock+ timestamps use seconds except transfer records (milliseconds).
        // No decimal is converted to binary floating point in request validation.
        bool validate_stockplus(std::string_view path,const bj::object& params) noexcept {
            const auto leaf=path.substr(path.rfind('/')+1);
            if(const auto* field=params.if_contains("symbol")){
                if(!field->is_string())return false;
                auto symbols=text_field(params,"symbol");
                const bool many=leaf=="quote"||leaf=="static"||leaf=="option-quote"||leaf=="stock-position";
                std::size_t count=0;
                while(!symbols.empty()){
                    const auto comma=symbols.find(',');const auto symbol=symbols.substr(0,comma);const auto dot=symbol.rfind('.');
                    if(++count>(many?500U:1U)||dot==symbol.npos||dot==0||dot+1==symbol.size()||symbol.size()>64U||
                       !std::ranges::all_of(symbol,[](char c){return (c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c=='_';}))return false;
                    if(comma==symbols.npos)break;
                    symbols.remove_prefix(comma+1);if(symbols.empty())return false;
                }
                if(count==0)return false;
            }
            const auto integer=[](const bj::value* field,std::uint64_t& value){
                if(!field)return false;
                if(field->is_uint64()){value=field->as_uint64();return value>0;}
                if(field->is_int64()&&field->as_int64()>0){value=static_cast<std::uint64_t>(field->as_int64());return true;}
                return false;
            };
            for(const auto& [start,end]:{std::pair{"startTime","endTime"},std::pair{"startAt","endAt"}}){
                const auto* a=params.if_contains(start),*b=params.if_contains(end);std::uint64_t x=0,y=0;
                const bool ms=leaf=="transfer-records";
                if((a&&!(ms?unsigned_decimal(a,x):integer(a,x)))||(b&&!(ms?unsigned_decimal(b,y):integer(b,y)))||(a&&b&&x>y))return false;
            }
            if(params.if_contains("limit")&&!bounded(params,"limit",1000U))return false; // conservative local cap; no documented maximum
            if(params.if_contains("time")){std::uint64_t timestamp=0;if(!unsigned_decimal(params.if_contains("time"),timestamp)||timestamp==0)return false;}
            if(params.if_contains("price")&&!positive_decimal(text_field(params,"price")))return false;
            if(params.if_contains("expiryDate")){
                const auto date=text_field(params,"expiryDate");
                if(date.size()!=8U||!std::ranges::all_of(date,[](char c){return c>='0'&&c<='9';}))return false;
                unsigned year=0,month=0,day=0;
                (void)std::from_chars(date.data(),date.data()+4,year);(void)std::from_chars(date.data()+4,date.data()+6,month);(void)std::from_chars(date.data()+6,date.data()+8,day);
                if(year==0||month<1||month>12||day<1)return false;
                constexpr unsigned days[]{31,28,31,30,31,30,31,31,30,31,30,31};
                const bool leap=year%4==0&&(year%100!=0||year%400==0);
                if(day>days[month-1]+(month==2&&leap?1U:0U))return false;
            }
            if(const auto* statuses=params.if_contains("status")){
                if(!statuses->is_array())return false;
                const auto& a=statuses->as_array();
                for(std::size_t i=0;i<a.size();++i)for(std::size_t j=0;j<i;++j)if(a[i]==a[j])return false;
            }
            return true;
        }

    }

    bool validate_market_request(const catalog::Operation& op,const bj::object& params) noexcept {
        // Точка расширения доверенного адаптера, а не hook из JSON. Вызов
        // после проверки схемы. Только рассмотренные GET UTA V3; остальные
        // операции сохраняют действующие правила и не получают разрешения.
        if(op.identity.profile!="uta-v3"&&op.identity.profile!="uta-v3-demo")return true;
        const std::string_view path=op.path;
        if(op.method==catalog::Method::post){
            if(op.identity.effect==Effect::read)return validate_read_post(path,params);
            const auto matches=[&](const reviewed::Reviewed& row){return path==row.path&&op.identity.id==row.id;};
            if(std::ranges::any_of(reviewed::external_credential,matches)||std::ranges::any_of(reviewed::external_query_write,matches)||std::ranges::any_of(reviewed::external_query_withdraw,matches))return validate_r23(path,params);
            if(std::ranges::any_of(reviewed::external_write,matches)||std::ranges::any_of(reviewed::external_admin,matches)||std::ranges::any_of(reviewed::external_transfer,matches)||std::ranges::any_of(reviewed::external_withdraw,matches))
                return validate_external(path,params);
            return validate_order_write(path,params);
        }
        if(op.method!=catalog::Method::get)return true;
        if(op.identity.effect!=Effect::read){
            const auto matches=[&](const reviewed::Reviewed& row){return path==row.path&&op.identity.id==row.id;};
            if(std::ranges::any_of(reviewed::external_get_credential,matches))return validate_r23(path,params);
            return std::ranges::any_of(reviewed::external_get_admin,matches)&&validate_external(path,params);
        }
        if(path=="/api/v3/tax/records")return validate_r23(path,params);
        if(path.starts_with("/api/v3/account/fixed-loan/")){
            const auto* coin=params.if_contains("coin");
            if(coin&&!valid_identifier(text_field(params,"coin"),64U))return false;
            if(params.if_contains("orderId")&&!order_id(text_field(params,"orderId")))return false;
            if(const auto* term=params.if_contains("term")){
                std::uint64_t days=0;
                if(!unsigned_decimal(term,days)||days==0)return false;
            }
            if(path!="/api/v3/account/fixed-loan/history-orders")return true;
            if(params.if_contains("orderId"))return true; // Bitget ignores the other filters for an exact order.
            if(const auto* status=params.if_contains("status")){
                if(*status!="repaid"&&*status!="convertedToFloating"&&
                   *status!="repaid,convertedToFloating"&&*status!="convertedToFloating,repaid")return false;
            }
            return bounded(params,"limit",100U)&&time_window(params,true);
        }
        if(path=="/api/v3/account/withdraw-address")return bounded(params,"limit",10U)&&
            (!params.if_contains("coin")||!params.if_contains("type")||text_field(params,"type")=="regular");
        if(path.starts_with("/api/v3/stockplus/"))return validate_stockplus(path,params);
        for(const auto& rule:r12_reads)if(path==rule.path)return validate_specialized_read(rule,params);
        if(!validate_r11_read(path,params))return false;
        for(const auto& rule:r10_reads)if(path==rule.path)return validate_r10(rule,params);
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
        // для статически зарегистрированных read/write-контрактов.
        catalog::Trust trust{"bitget", {{"uta-v3", {"https://api.bitget.com", "/api/v3/", Environment::live}}, {"uta-v3-demo", {"https://api.bitget.com", "/api/v3/", Environment::demo,{},{{"paptrading","1"}}}}},
            {"bitget-rest-v1"}, {"https://www.bitget.com/docs/uta/", "https://www.bitget.com/docs/catalog/",
                "https://www.bitget.com/legacy-docs/uta/"}, exchanges::bitget_protocols(), &validate_market_request};
        reviewed::apply_trust(trust);
        return trust;
    }
}
