# Multi-Exchange API Catalog: поставка общего реестра

> Исторический отчёт соответствующей поставки этапа 3. Числа тестов и ограничения ниже относятся к её ревизии. Актуальный нормативный документ — [SPEC v1.3](../SPEC.md), текущий кандидат — [stage3-acceptance.md](stage3-acceptance.md).

Дата: 2026-12-10. База: `29370a6bbebe665e175fc8a4592bbc0462543f3a`.
Текущий этап — 3 из 12. Поставка не закрывает этап целиком и не открывает
доступ к сетевым операциям. QXSLib v0.1.0 не меняется.

## Общий снимок и статическая регистрация

`catalog::Registry::create` принимает скомпилированные `AdapterDefinition`.
`src/exchanges/registry.cpp` — единственная production точка регистрации.
Каждая запись задаёт существующий `Trust` с точным HTTPS origin, префиксом
пути и live/demo policy и `EnvelopeRule` для каждого профиля. Код не читает
произвольные C++ hooks, URL или правила подписи из клиентского JSON.
Signed-auth allowlists пусты. Правила DNS/IP/TLS/peer всё ещё обязательны.

`MultiStore::initialize` загружает все зарегистрированные каталоги через
существующий fail-closed `Revision::load`. Ошибка любого каталога оставляет
Store пустым. Внутренние `Revision` неизменяемы, `MultiRevision` хранит
их `shared_ptr<const Revision>`. `MultiStore::reload(root, changed)` требует
явный непустой набор бирж. Для каждой выбранной загружается новая совместимая
ревизия с отличающимся ID; остальные указатели не меняются. Публикация
происходит одним CAS общего снимка. Устаревший конкурентный кандидат
не перезаписывает новый снимок; автоматический retry не выполняется.

`resolve(operation_id)` выделяет exchange prefix до первой точки, ищет
операцию только в соответствующей ревизии и возвращает `ResolvedOperation`
с владеющим указателем и trusted envelope. Старый вызов не использует
схему новой ревизии. Это lifetime, не ACL; при отзыве прав требуется
отдельная проверка перед отправкой и private output.

Предел числа адаптеров — 16, выбран как локальный ресурсный потолок.
У существующего загрузчика предел объявленных файлов 64 MiB на биржу;
суммарный верхний предел исходных данных 1 GiB не является пределом RSS.
До production обязателен единый admission/resource budget для reload и
in-flight снимков. Дерево считается доверенным и неизменяемым во время
загрузки; запрет symlinks не превращает std::filesystem в openat sandbox.

## Фактически описанные REST-контракты

| Биржа | Профиль | HTTPS origin | Операция получения времени | Wire envelope |
|---|---|---|---|---|
| Bitget | uta-v3 | https://api.bitget.com | GET /api/v3/market/time | code — string, success 00000 |
| Binance | spot-v3 | https://api.binance.com | GET /api/v3/time | HTTP status, code — integer в ошибке |
| BingX | swap-v2 | https://open-api.bingx.com | GET /openApi/swap/v2/server/time | code — integer, success 0 |
| Bybit | v5 | https://api.bybit.com | GET /v5/market/time | retCode — integer, success 0 |
| Gate.io | v4 | https://api.gateio.ws | GET /api/v4/spot/time | HTTP status, label — string в ошибке |

Bitget rpi-symbols и tickers сохранены в исходном каталоге. В принятой
предыдущей поставке было 7 операций. Сейчас 18 DOCUMENTED; количество
READY и LIVE_VERIFIED равно нулю. См. [REST contract](rest-contract.md).
Все новые fixtures синтетические значения в документированных структурах,
не ответы фактически выполненных запросов. Для Gate `server_time` объявлен
как необязательный в источнике, но необходим для локального контракта
успешного получения времени. Bybit `timeMicro` отражён как известное
дополнительное поле без утверждения обязательности. Дополнительные поля
response допускаются. Ни `double`, ни преобразование исходного RAW в DOM
для обратной отправки не используются. Схема проверяет типы и минимальную
структуру, но не гарантирует синхронизацию часов.

`classify_response` разделяет success, exchange_error, http_error и malformed.
Для не-2xx статус HTTP имеет приоритет над payload. Числовые коды принимаются
только как JSON int64/uint64; строка "0" и double 0.0 не становятся integer.
Для HTTP-only профиля success означает только успешный HTTP статус с
валидным JSON; отдельно обязательна проверка response schema. Классификация
не задаёт retry, delivery state, авторизацию или разрешение dispatch.

## Квоты: что подтверждено и что является локальной политикой

- Bitget: сохранён принятый `bitget.common-ip` и три исходных ограничения;
  семантика общей REST/WS квоты должна быть сверена перед исполнением.
- Binance: документированный вес time = 1. Текущие окна REQUEST_WEIGHT,
  RAW_REQUESTS и ORDERS получаются из exchangeInfo; пример документации не
  является универсальным лимитом. `local.binance.*` — только выбранные
  локальные потолки (10 requests/s для профиля, 60 time calls/min).
  До исполнения обязательно реализовать настоящий shared weight budget.
- BingX: опубликовано обновление market-data IP quota 500/10s, но не
  доказано, что конкретный time endpoint входит в тот же бюджет. Поэтому
  `local.bingx.*` — локальные потолки 10/s и 60/min. Нельзя считать их
  доказательством реального exchange quota.
- Bybit: официальная общая HTTP IP квота 600/5s; `local.bybit.v5.time`
  дополнительно ограничивает time до 10/s. Указанная общая квота применяется
  ко всему соответствующему IP traffic, а не отдельно к каждой операции.
- Gate.io: публичные REST endpoints 200/10s на IP на endpoint; дополнительный
  `local.gate.v4.requests` = 100/10s — локальный консервативный потолок.

В существующем schema_version=1 `RateLimit` ещё не различает машинно
provider/local и тип окна. Префикс `local.` документирует происхождение,
но не является реализацией coordinator. Нельзя подключать исполнение
без расширения общей quota model и проверки endpoint-level ограничений.
С этой поставки loader принимает безопасные path templates, явно разрешённые
headers, query/form serializers, JSON body, несколько окон одной группы,
presence/count weights и cursor pagination. Подробности и ограничения —
[REST contract](rest-contract.md). Эти структуры ещё не исполняют запросы.

## Официальные источники конкретных seed endpoints

- Bitget: [UTA Market Data](https://www.bitget.com/docs/catalog/market/market-data),
  [Quick Start](https://www.bitget.com/docs/uta/quick-start),
  [REST errors](https://www.bitget.com/docs/uta/error-code/restapi).
- Binance: [Spot General endpoints](https://developers.binance.com/en/docs/catalog/core-trading-spot-trading/api/rest-api/general),
  [REST limits and security](https://developers.binance.com/en/docs/products/spot/rest-api).
- BingX: [официальный опубликованный JS reference](https://github.com/BingX-API/docs/blob/main/static/js/app.e395a71d01c8ea1b13f6.js)
  содержит запись `GET /openApi/swap/v2/server/time` и структуру ответа;
  [API guide](https://bingx.com/en/support/articles/18616918524175),
  [FAQ](https://bingx.com/en/support/articles/18616973128975).
  Вторичный официальный AI Skills reference содержит противоречащий V1
  путь в auth guide; для конкретного endpoint выбран V2 из primary reference.
- Bybit: [Time](https://bybit-exchange.github.io/docs/v5/market/time),
  [Rate limits](https://bybit-exchange.github.io/docs/v5/rate-limit),
  [Integration Guidance](https://bybit-exchange.github.io/docs/v5/guide).
- Gate.io: [Spot REST](https://www.gate.com/docs/developers/apiv4/en/spot/),
  [General](https://www.gate.com/docs/developers/apiv4/en/).
  Используется global documentation, а не региональные EU/US страницы.

## Проверки и незакрытые контракты

Добавлены `gateway.multi_catalog` (общий snapshot, идентичность, schema,
wire envelope, отказ транзакции, concurrent reload, старый snapshot,
синтетический адаптер только в тестах) и `gateway.catalog_cli` (общий и
одиночный режимы, неизвестная биржа, перепутанный каталог, несовместимые
опции). Существующие девять тестов сохраняются. Предыдущая матрица 36
(11+11+11+3) прошла на целевой Ubuntu. Добавлен `gateway.http_contract`;
теперь ожидается 39 (12+12+12+3), новая матрица ещё не запускалась. TSan всё ещё исключает
JSON и catalog.

До закрытия этапа 3 обязательны: дальнейшая проверка общей модели квот
и её ограничений, source maps/контракты WS/RPC/SBE/MCP/FIX;
согласованный полный SPEC v1.3; подтверждённая целевая приёмка. Полный
endpoint-level review всех продуктов выполняется до их исполнения, согласно
ROADMAP. Нельзя переключать статус на этап 4 по одному успешному offline CLI.
