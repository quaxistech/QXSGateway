# Bitget UTA V3 — r13: пакетные ордера и устойчивое восстановление

База: `9448e2dc44a71d19132a306f81b292ad8b252957` (r12, 118 офлайн-тестов).
QXSLib: `v0.2.0`, `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3` без изменений.

## Объём

- `POST /api/v3/trade/place-batch`, `POST /api/v3/trade/cancel-batch`: trade ACL, `uta_trade_write`, 5 запросов/с на UID, 1–20 ордеров в одном запросе, единая категория. Не включаем Classic API.
- `POST /api/v3/p2p/fee-simulate`: только расчёт комиссии/налога. 10 запросов/с на UID; `read` ACL и доказанный `permType=read-and-write` (локальный claim `signed-key-write`). Специализированное P2P entitlement проверяет Bitget. Без journal intent и без повторного POST.
- Всего 218 из 338 уникальных REST method/path, 232 REST по пяти биржам. 120 REST ещё не реализовано. Stage 7 остаётся открытым.

## Wire contract

Структурированная документация `https://www.bitget.com/docs/catalog/trading/order-management` описывает отдельный объект, а официальные страницы `https://www.bitget.com/legacy-docs/uta/trade/Place-Batch` и `https://www.bitget.com/legacy-docs/uta/trade/Cancel-Batch` показывают корневой JSON-массив для **того же UTA V3 method/path**. Локальный IPC сохраняет объект `params` с обязательным `orders`, HTTP compiler сериализует только массив. Параметры каждого объекта соответствуют source corpus, неизвестные поля запрещены. Не отправляются параметры одиночного place-order, отсутствующие в batch-контракте. У MARGIN биржа документирует автоматическое заимствование; это свойство операции, не новая политика Gateway. Применяется явно выданный trade ACL.

`fee-simulate`: структурированный источник ошибочно размечает query, официальный пример `https://www.bitget.com/api-doc/uta/p2p/ad-management/Fee-Simulate` показывает JSON body. HMAC/RSA подписывает ровно передаваемые байты.

## Durable batch

Namespace дочернего `clientOid`: строка `QXG-BITGET-BATCH-1` + length-prefixed principal, exchange, profile, account, environment, подтверждённый UID, command_id и десятичный индекс (0-based). Length-prefixed field — ASCII длина UTF-8 bytes, двоеточие, сами bytes. ID — первые 32 lowercase hex SHA-256. Дочерние ID не зависят от ключа или ревизии. Если клиент указывает ID, он должен совпадать с вычисленным. Порядок массива важен; ключи каждого элемента сортируются по ASCII, поэтому повтор с иным порядком ключей не меняет fingerprint. При отмене разрешён один selector на элемент, разные элементы могут использовать разные типы selector.

Перед единственным POST сохраняется durable intent. Ссылка `b.<child>_<child>...` хранит до 20 bounded child references (`p`, `o`, `c`), category, ID (client ID для cancel в hex) и SHA-256 symbol. Лимит reference для batch — 4096 bytes (явный формат QXG2); обычные ссылки остаются до 128 bytes в QXG1. Остальные поля metadata остаются до 128. Схема SQLite не меняется, QXSLib journal metadata limit 8192 соблюдается. Старые QXG1 записи читаются без миграции; расширение разрешено только для доверенного правила разложения пакета. Полный торговый payload, ключи и подписи не записываются.

ACK, таймаут, частичный ответ или ошибка после возможной отправки не доказывают исход. Reconciliation использует только существующий подписанный GET order-info с исходными ACL, проверяет ID, category и symbol. Для placement требуется существование каждого ордера; для cancel — cancelled каждого. `CONFIRMED` возможен только для всех дочерних операций. Неопределённый или неоднородный результат остаётся `UNKNOWN_OUTCOME`, без повторного POST. Частичные результаты пока не сохраняются отдельными durable child rows; admin recovery содержит ссылки, приложение может запрашивать order-info отдельно. Автоматическая сверка ограничена 25 s для batch в рамках 30 s maintenance job; при исчерпании времени результат не объявляется terminal. Это ограничение не гарантирует завершение сверки при медленном upstream.

## Обновление каталога и fingerprint

Старый fingerprint включает номер каталога. Для одиночных place/cancel правила r11 и r12 явно совместимы: при конфликте lookup дополнительно сравнивает точные канонические байты с прежней ревизией. Совпадение возвращает сохранённое состояние; изменённый payload остаётся `COMMAND_CONFLICT`. Никакого повторного POST или переписывания журнала. Не применяем эту совместимость к произвольным операциям или неизвестным ревизиям.

## Приёмка

В поставке не изменяется pin QXSLib, не ослабляются CMake/warning flags и production ACL. Нативные проверки в независимой конфигурации с исходными файлами Gateway/QXSLib используют GCC 14.2, Boost 1.83 (настоящий Boost.JSON из src.hpp), SQLite 3.46.1 и OpenSSL 3.5.7. Полная штатная сборка с GCC 15.2/Boost 1.90, daemon link, ASan/UBSan, TSan и live-матрица выполняются локальным `delivery/run.sh`. Никаких реальных приватных или финансовых вызовов в приёмке.

Ожидается 38 Debug + 38 Release + 38 ASan/UBSan + 7 TSan = 121; 64 HTTP, 5 WS, 1 RPC, 16 RAW success, 3 known rejects. Stock+, batch modify, переводы, вывод, операции credential, расширенные WS/RPC/SBE/MCP и private live остаются открыты. Public collateral conflict остаётся изолированным.
