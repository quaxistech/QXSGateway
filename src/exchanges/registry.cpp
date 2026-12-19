#include "exchanges/registry.hpp"
#include "exchanges/bingx/reviewed_rest.hpp"
#include "exchanges/bitget/catalog_policy.hpp"
#include "exchanges/bybit/reviewed_rest.hpp"
#include "exchanges/protocol_policy.hpp"
#include <algorithm>
#include <charconv>
#include <limits>

namespace quaxis::gateway::exchanges
{
    namespace {
        using catalog::AdapterDefinition;
        using catalog::CodeType;
        using catalog::Trust;
        // На этой ревизии разрешены только конкретные публичные live
        // REST-профили. Подписанные auth hooks намеренно не зарегистрированы.
        // Ни региональные адреса, ни demo/live fallback из JSON невозможны.
        AdapterDefinition binance_definition() {
            return {Trust{"binance",{{"spot-v3",{"https://api.binance.com","/api/v3/",Environment::live}}},
                {},{"https://developers.binance.com/"},binance_protocols()},{{"spot-v3",{"code",CodeType::integer,std::nullopt}}}};
        }
        AdapterDefinition bingx_definition() {
            Trust trust{"bingx",{
                    {"swap-v1-market",{"https://open-api.bingx.com","/openApi/swap/v1/",Environment::live}},
                    {"swap-v2",{"https://open-api.bingx.com","/openApi/swap/v2/",Environment::live}},
                    {"swap-v3",{"https://open-api.bingx.com","/openApi/swap/v3/quote/",Environment::live}},
                    {"swap-vst",{"https://open-api-vst.bingx.com","/openApi/swap/",Environment::demo}},
                    {"swap-account",{"https://open-api.bingx.com","/openApi/",Environment::live}},
                    {"swap-account-vst",{"https://open-api-vst.bingx.com","/openApi/",Environment::demo}}},
                {"bingx-rest-v1"},{"https://github.com/BingX-API/api-ai-skills/",
                    "https://bingx.com/en/support/","https://developers.bingx.com/"},bingx_protocols()};
            trust.request_check=[](const catalog::Operation& op,const boost::json::object& params) noexcept {
                const bool account=op.auth=="bingx-rest-v1";
                if(const auto* value=params.if_contains("symbol")){
                    const std::string_view symbol=value->as_string();
                    const auto separator=symbol.find('-');
                    if(separator==symbol.npos||separator==0||separator+1==symbol.size()||
                       !std::ranges::all_of(symbol,[](char c){return (c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-';}))
                        return false;
                    if(account&&!symbol.ends_with("-USDT"))return false;
                }
                const auto* order_id=params.if_contains("orderId");
                const auto* client_id=params.if_contains("clientOrderId");
                if(op.path=="/openApi/swap/v2/trade/order"&&bool(order_id)==bool(client_id))return false;
                if(client_id&&!valid_identifier(std::string_view(client_id->as_string()),40))return false;
                for(const auto* id:{order_id,params.if_contains("positionId")}){
                    if(!id||!id->is_string())continue;
                    const std::string_view digits=id->as_string();
                    std::uint64_t exact=0;
                    const auto end=digits.data()+digits.size();
                    const auto [last,error]=std::from_chars(digits.data(),end,exact);
                    if(error!=std::errc{}||last!=end||exact==0||
                       exact>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))return false;
                }
                if(op.path=="/openApi/swap/v3/quote/klines"||op.path=="/openApi/swap/v1/market/markPriceKlines"){
                    const auto* limit=params.if_contains("limit");
                    const auto* interval=params.if_contains("interval");
                    const auto max=op.identity.environment==Environment::live&&interval&&interval->as_string()=="1m"?1440U:1000U;
                    if(limit&&limit->to_number<std::uint64_t>()>max)return false;
                }
                const auto* start=params.if_contains("startTime");
                const auto* end=params.if_contains("endTime");
                if(!start&&!end){
                    start=params.if_contains("startTs");
                    end=params.if_contains("endTs");
                }
                if(!start||!end)return true;
                const auto first=start->to_number<std::uint64_t>(), last=end->to_number<std::uint64_t>();
                if(last<first)return false;
                constexpr auto day=86400000ULL;
                if(op.path=="/openApi/swap/v2/trade/allOrders"||op.path=="/openApi/swap/v2/trade/fillHistory"||
                   op.path=="/openApi/swap/v2/trade/allFillOrders")return last-first<=7*day;
                if(op.path=="/openApi/swap/v2/trade/positionHistory")return last-first<=90*day;
                return true;
            };
            bingx::apply_rest_review(trust);
            return {std::move(trust),{{"swap-v1-market",{"code",CodeType::integer,"0"}},
                {"swap-v2",{"code",CodeType::integer,"0"}},{"swap-v3",{"code",CodeType::integer,"0"}},
                {"swap-vst",{"code",CodeType::integer,"0"}},{"swap-account",{"code",CodeType::integer,"0"}},
                {"swap-account-vst",{"code",CodeType::integer,"0"}}}};
        }
        AdapterDefinition bybit_definition() {
            Trust trust{"bybit",{{"v5",{"https://api.bybit.com","/v5/",Environment::live}}},
                {"bybit-rest-v5"},{"https://bybit-exchange.github.io/docs/"},bybit_protocols()};
            bybit::apply_rest_review(trust);
            trust.request_check=[](const catalog::Operation& op,const boost::json::object& params) noexcept {
                if (op.identity.id=="bybit.v5.account.wallet-balance") {
                    if (const auto* coin=params.if_contains("coin")) {
                        const std::string_view codes=coin->as_string();
                        const auto valid=[](char c){return (c>='A'&&c<='Z')||(c>='0'&&c<='9')||c==',';};
                        return !codes.starts_with(',')&&!codes.ends_with(',')&&codes.find(",,")==codes.npos&&
                            std::ranges::all_of(codes,valid);
                    }
                    return true;
                }
                if (std::ranges::find(bybit::public_reads,op.identity.id)==std::end(bybit::public_reads)) return true;
                for (const auto* key:{"symbol","baseCoin"}) {
                    if (const auto* value=params.if_contains(key);
                        value&&!std::ranges::all_of(value->as_string(),[](char c) {
                            return (c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.';
                        })) return false;
                }
                const auto* start=params.if_contains("start");
                const auto* end=params.if_contains("end");
                return !start||!end||start->to_number<std::uint64_t>()<=end->to_number<std::uint64_t>();
            };
            return {std::move(trust),{{"v5",{"retCode",CodeType::integer,"0"}}}};
        }
        AdapterDefinition gate_definition() {
            return {Trust{"gate",{{"v4",{"https://api.gateio.ws","/api/v4/",Environment::live}}},
                {},{"https://www.gate.com/docs/developers/apiv4/"},gate_protocols()},{{"v4",{"label",CodeType::string,std::nullopt}}}};
        }
    }

    std::expected<catalog::Registry, catalog::LoadError> builtin_registry() {
        // Чтобы подключить новую биржу, добавляем проверенное определение
        // и её JSON каталог. Ни SDK, ни MultiStore, ни HTTP engine не меняются.
        return catalog::Registry::create({
            {bitget::catalog_trust(),{{"uta-v3",{"code",catalog::CodeType::string,"00000"}},{"uta-v3-demo",{"code",catalog::CodeType::string,"00000"}}}},
            binance_definition(),bingx_definition(),bybit_definition(),gate_definition()
        });
    }
}
