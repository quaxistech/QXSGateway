#pragma once
#include "core/contracts.hpp"
#include <boost/json.hpp>

namespace quaxis::gateway
{
    struct RequestDocument {
        CallFields fields;
        // DOM только для структурной инспекции: Boost.JSON хранит некоторые
        // числа как double. Для точных параметров будущий каталог должен
        // использовать исходные лексемы, не serialize(params_preview).
        boost::json::object params_preview;
        std::string original_json;
    };
    [[nodiscard]] std::expected<RequestDocument, Failure> parse_call(std::string_view, const Limits&);
}
