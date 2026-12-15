#include "exchanges/registry.hpp"
#include "exchanges/bitget/catalog_policy.hpp"
#include "exchanges/protocol_policy.hpp"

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
            return {Trust{"bingx",{{"swap-v2",{"https://open-api.bingx.com","/openApi/swap/v2/",Environment::live}}},
                {},{"https://bingx-api.github.io/docs/","https://github.com/BingX-API/docs/",
                    "https://bingx.com/en/support/"},bingx_protocols()},{{"swap-v2",{"code",CodeType::integer,"0"}}}};
        }
        AdapterDefinition bybit_definition() {
            return {Trust{"bybit",{{"v5",{"https://api.bybit.com","/v5/",Environment::live}}},
                {},{"https://bybit-exchange.github.io/docs/"},bybit_protocols()},{{"v5",{"retCode",CodeType::integer,"0"}}}};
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
