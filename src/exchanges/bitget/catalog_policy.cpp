#include "exchanges/bitget/catalog_policy.hpp"

namespace quaxis::gateway::bitget
{
    catalog::Trust catalog_trust()
    {
        // Адаптер Bitget поддерживает только современное семейство UTA.
        // Demo, VIP и Lo-La будут отдельными проверенными профилями.
        // Signed auth пуст: механизм подписи ещё не реализован.
        return {"bitget",
            {{"uta-v3", {"https://api.bitget.com", "/api/v3/", Environment::live}}},
            {}, {"https://www.bitget.com/docs/uta/", "https://www.bitget.com/docs/catalog/",
                "https://www.bitget.com/legacy-docs/uta/"}};
    }
}
