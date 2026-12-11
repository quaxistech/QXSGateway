#include "exchanges/bitget/catalog_policy.hpp"
#include "exchanges/protocol_policy.hpp"

namespace quaxis::gateway::bitget
{
    catalog::Trust catalog_trust()
    {
        // Только действующие UTA интерфейсы; private профили описаны, но
        // механизм подписи ещё не зарегистрирован как исполняемый hook.
        return {"bitget", {{"uta-v3", {"https://api.bitget.com", "/api/v3/", Environment::live}}},
            {}, {"https://www.bitget.com/docs/uta/", "https://www.bitget.com/docs/catalog/",
                "https://www.bitget.com/legacy-docs/uta/"}, exchanges::bitget_protocols()};
    }
}
