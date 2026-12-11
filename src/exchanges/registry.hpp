#pragma once
#include "catalog/registry.hpp"

namespace quaxis::gateway::exchanges
{
    // Единственная production точка статической регистрации. Тестовые
    // адаптеры создаются непосредственно через catalog::Registry::create.
    [[nodiscard]] std::expected<catalog::Registry, catalog::LoadError> builtin_registry();
}
