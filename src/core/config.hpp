#pragma once
#include "core/contracts.hpp"
#include <filesystem>

namespace quaxis::gateway
{
    // Файл доверенной конфигурации, не файл секретов. Ошибка не содержит
    // произвольное имя поля/значение из входного документа.
    [[nodiscard]] qxs::Result<Settings> load_settings(const std::filesystem::path&);
    [[nodiscard]] qxs::Result<Settings> parse_settings(std::string_view);
}
