#pragma once
#include "catalog/catalog.hpp"

namespace quaxis::gateway::bitget
{
    // Политика независимо от JSON каталога: его редактирование не даёт
    // разрешения обращаться к произвольному origin или auth hook.
    [[nodiscard]] catalog::Trust catalog_trust();
}
