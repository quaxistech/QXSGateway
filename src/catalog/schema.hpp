#pragma once

#include <qxs/json.hpp>
#include <map>
#include <string>
#include <string_view>
#include <set>
#include <utility>

namespace quaxis::gateway::catalog
{
    // Ограниченный, явно документированный профиль JSON Schema 2020-12.
    // Неизвестный keyword никогда не игнорируется. DOM QXSLib не хранит
    // точные дробные лексемы: соответствующая проверка возвращает indeterminate.
    enum class Verdict { valid, invalid, indeterminate, resource_limit };
    using Documents = std::map<std::string, boost::json::value, std::less<>>;

    class Schemas final
    {
    public:
        // Владеет неизменяемыми документами; проверяет все refs и все схемы,
        // включая неиспользуемые. Циклические ссылки пока не поддерживаются.
        [[nodiscard]] static qxs::Result<Schemas> compile(Documents);
        [[nodiscard]] bool contains(std::string_view name) const;
        // Входная схема REST должна явно закрывать неизвестные параметры.
        // Имена сравниваются с descriptor mapping, а не с примером запроса.
        [[nodiscard]] bool matches_request_fields(std::string_view name,
            const std::set<std::string, std::less<>>& fields) const;
        // Корневой wire array разрешён только через явное обязательное
        // поле IPC-объекта с непустым массивом и items schema.
        [[nodiscard]] bool matches_array_body(std::string_view name,std::string_view field) const;
        // instance должен происходить из строгого parse_json. Валидация
        // не изменяет дерево и не является разрешением на сериализацию RAW.
        [[nodiscard]] Verdict validate(std::string_view name,
            const boost::json::value& instance) const;
    private:
        explicit Schemas(Documents documents) : documents_(std::move(documents)) {}
        Documents documents_;
    };
}
