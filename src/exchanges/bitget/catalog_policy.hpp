#pragma once
#include "catalog/catalog.hpp"

namespace quaxis::gateway::bitget
{
    // Политика независимо от JSON каталога: его редактирование не даёт
    // разрешения обращаться к произвольному origin или auth hook.
    [[nodiscard]] catalog::Trust catalog_trust();
    // Дополнительные семантические ограничения чисел в строковых query
    // параметрах. Не выполняет сеть, не подставляет defaults, не меняет RAW.
    [[nodiscard]] bool validate_market_request(const catalog::Operation&,
        const boost::json::object&) noexcept;
}
