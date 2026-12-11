#pragma once

#include "catalog/catalog.hpp"

namespace quaxis::gateway::catalog
{
    // Это только локальная подготовка данных по неизменяемому descriptor.
    // Не является ACL, разрешением dispatch, подписью или резервом квоты.
    // Все строки владеют памятью; PreparedHttp безопасно переносить в очередь.
    enum class PrepareIssue { unknown_operation, unsupported, invalid_parameters,
        indeterminate_precision, resource_limit, memory_limit };
    struct PreparedHttp {
        OperationIdentity identity;
        Method method;
        std::string origin, path, query, body, content_type;
        std::vector<std::pair<std::string,std::string>> headers;
        std::vector<QuotaCharge> charges;
        std::optional<CursorPagination> cursor{};
        // В query отсутствует начальный '?'; HTTP engine добавляет его
        // ровно один раз. Подписывать нужно именно отправляемые байты.
        [[nodiscard]] std::string target() const;
    };
    enum class CursorIssue { disabled, malformed, too_large, memory_limit };
    // Вход — ранее классифицированный и проверенный success response.
    // Возвращает nullopt только для явно пустого токена; отсутствие или
    // неправильный тип поля — ошибка. Функция не делает повторных вызовов.
    [[nodiscard]] std::expected<std::optional<std::string>,CursorIssue> read_next_cursor(
        const PreparedHttp&,const boost::json::value&,std::size_t max_bytes=4096);
    // Принимаем исходный strict JSON, а не произвольное округлённое DOM.
    // Дробные и слишком большие числовые лексемы здесь блокируются:
    // нельзя восстанавливать исходную decimal-строку из double.
    // max_bytes ограничивает вход и итоговые строки wire representation.
    [[nodiscard]] std::expected<PreparedHttp,PrepareIssue> prepare_public_http(
        const Revision&, std::string_view operation_id, std::string_view raw_params,
        std::size_t max_bytes = 2U*1024U*1024U);
    // Только deterministic preparation, не выдаёт права на отправку.
    // Public entrypoint по-прежнему не принимает private descriptors.
    [[nodiscard]] std::expected<PreparedHttp,PrepareIssue> prepare_private_http(
        const Revision&,std::string_view operation_id,std::string_view raw_params,
        std::size_t max_bytes=2U*1024U*1024U);
}
