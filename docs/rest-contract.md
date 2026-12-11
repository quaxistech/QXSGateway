# REST contract — подготовка запросов без сетевого исполнения

> Исторический отчёт соответствующей поставки этапа 3. Числа тестов и ограничения ниже относятся к её ревизии. Актуальный нормативный документ — [SPEC v1.3](../SPEC.md), текущий кандидат — [stage3-acceptance.md](stage3-acceptance.md).

Дата: 2026-12-10. Этап 3, продолжение принятой матрицы 36/36. QXSLib v0.1.0
не меняется; дополнительно включается существующий target `QXS::encoding`.
Этот модуль не включает HTTP engine, credentials, ACL, quota reservation,
автоматический retry, cache или сетевые операции. Все 18 дескрипторов
имеют статус DOCUMENTED, а не READY/LIVE_VERIFIED.

## Вход, выход и безопасность

`prepare_public_http(Revision, operation_id, raw_params, max_bytes)`
принимает исходный JSON параметров и snapshot конкретной биржи.
Сначала проверяются operation identity, публичный read без auth, профиль,
строгий JSON и request schema. Любое неизвестное поле и дубли ключей
отклоняются. Дробные/непредставимые в int64/uint64 JSON числа не превращаются
обратно в wire bytes через `double`: результат indeterminate_precision.
Финансовые decimal strings сохраняются точно; это не реализация подписей.

Выход — `PreparedHttp`: владеющие строки origin, path, query, body,
content type, список заголовков, операция/ревизия, charges и cursor metadata.
Query хранится без начального `?`; `target()` строит origin-form request
target. Порядок параметров задаётся дескриптором, не порядком ключей JSON.
Percent encoding выполняет QXSLib; form отдельно преобразует `%20` в `+`.
Предел входа/итоговых строк — 2 MiB (можно снизить). Это не общий предел RSS;
ресурсный admission и ограничение wire size должны также работать в engine.

`path` принимает только буквальные сегменты или целый `{parameter}`.
Подстановка требует обязательного поля схемы и безопасного segment token;
`/`, `\\`, `?`, `#`, `%`, `.`/`..` как целые сегменты запрещены. Пересекающиеся
шаблоны одного метода/профиля отклоняются. Произвольные URL, перенаправления,
region/demo fallback не предоставляются клиенту. DNS/IP/TLS/peer policy
остаётся обязанностью сетевого транспорта.

`header` разрешается только отдельной статической allowlist профиля. Регистр
проверяется без учёта ASCII case. Auth/transport headers (`Host`, `Key`,
`Authorization`, `Content-Length`, `ACCESS-*`, `X-BAPI-*` и др.) запрещены,
как и CRLF, control bytes и не-ASCII в значениях. Production allowlists
пока пустые; positive case проверяется на временном синтетическом fixture.

## Расширение manifest schema_version=1

Старые JSON descriptors совместимы: query по умолчанию scalar, старый
body mapping — JSON. Новые поля:

| Поле | Допустимые значения/смысл |
|---|---|
| `parameters[].in` | `query`, `path`, `header`, `body` |
| `parameters[].serialization` | `scalar`, `repeated`, `comma_separated`, `json_array`, `scalar_or_json_array`, `json_value` (последний только для JSON body) |
| `body_format` | `none`, `json`, `form` |
| `rate_limits[].when_present` | `{ "parameter": "symbol", "weight": 2 }` |
| `rate_limits[].by_count` | `{ "parameter": "symbols", "per_item": 2 }` |
| `pagination` | `"none"` или объект `kind: cursor`, `request_parameter`, `response_path`, необязательный `disabled_when` |

Обязательность и типы параметров определены request schema. Несовместимые
варианты ограничиваются schema (например, Binance `symbol`/`symbols`).
Квота идентифицируется group/scope/window, максимумы одного ключа должны
совпадать. Все окна действуют одновременно. При отсутствии однозначного
условия используется максимальный weight; при известном количестве —
`min(max_weight, per_item * count)` без переполнения. При совпадении двух
условий — максимальный вес. Локальные потолки `local.*` не выдаются за
реальные quota биржи. В runtime engine обязательна отдельная координация
всех окон, динамические provider limits, response headers, общий IP/account
scope и учёт внешнего потребления. Не расходовать quota автоматически здесь.

`read_next_cursor` только извлекает токен из уже классифицированного и
валидированного success response. Пустая строка — явный конец; отсутствие
поля или неверный тип — malformed. Для Bybit spot pagination отключена.
Токен хранится без изменения, query encoder кодирует значение компонента;
проверка фактического round-trip upstream обязательна до LIVE_VERIFIED.
Автоматического цикла запросов, retries и page accumulation нет.

## Проверенные исходные контракты и новые кандидаты

| Биржа | Новые операции (предыдущий time сохранён) | Основание |
|---|---|---|
| Bitget | instruments; прежние rpi-symbols, tickers | [UTA Market Data](https://www.bitget.com/docs/catalog/market/market-data) |
| Binance | price-ticker, exchange-info, execution-rules | [Market data](https://developers.binance.com/en/docs/catalog/core-trading-spot-trading/api/rest-api/market), [General](https://developers.binance.com/en/docs/catalog/core-trading-spot-trading/api/rest-api/general) |
| BingX | contracts, ticker | [Первичный reference](https://github.com/BingX-API/docs/blob/main/static/js/app.e395a71d01c8ea1b13f6.js), [IP limits](https://bingx.com/en/support/articles/18616973128975) |
| Bybit | tickers, instruments | [Tickers](https://bybit-exchange.github.io/docs/v5/market/tickers), [Instruments](https://bybit-exchange.github.io/docs/v5/market/instrument), [Limits](https://bybit-exchange.github.io/docs/v5/rate-limit) |
| Gate.io | currency-pairs, currency-pair, tickers | [Spot REST](https://www.gate.com/docs/developers/apiv4/en/spot/), [General](https://www.gate.com/docs/developers/apiv4/en/) |

Binance ticker weight 2 для symbol / 4 для symbols или без symbol;
exchangeInfo — 20; executionRules — 2 за symbol, 2 за элемент списка
до 40, без выбора символов — 40. Локальные общие окна weight: 100/1s и
1200/60s; они не заменяют актуальные upstream limits из exchangeInfo.
BingX общий IP budget для указанных market endpoints 500/10s; дополнительно
локальный потолок 1/s на каждый новый endpoint. В primary reference
contracts не принимает параметров, а дополнительный официальный AI Skills
допускает symbol. Не активировать непроверенную ветвь; оставлен запрос без
параметров, конфликт требует endpoint-level проверки.
Bitget instruments — 20/s/IP; общая ранее принятая квота сохранена.
Bybit общий HTTP IP limit 600/5s; локальные 10/s на операцию; spot не
принимает limit/cursor. Gate публичный предел 200/10s на endpoint/IP и
локальный aggregate 100/10s. Все fixture values синтетические; schema
не является полной гарантией всех продуктовых вариантов ответа.

## Проверки

`gateway.http_contract` проверяет сериализацию реальных кандидатов, условия
веса, все новые request/success fixtures, path traversal, запрещённые
заголовки, JSON/form body, malformed cursor и bounds. Синтетический
POST/headers используется только в temp directory, не в runtime catalogs.
Старые тесты сохранены, актуализированы точные счётчики Bitget и общего
набора. Ожидаемая целевая матрица 39: 12 Debug + 12 Release + 12 ASan/UBSan
+ 3 TSan. TSan всё ещё исключает catalog/JSON/launcher. Предыдущая 36/36
подтверждена пользователем; текущая ещё не запущена на целевой Ubuntu.

Остаются: общая модель протокольных профилей WS/RPC/SBE/MCP/FIX с проверкой
конкретных семейств, полный SPEC v1.3, целевая регрессия. Этап 3 не закрыт.
