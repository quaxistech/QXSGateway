# QXSGateway — техническая спецификация

**Версия:** 1.6
**Дата:** 2026-12-19
**Статус:** этапы 1–6 приняты в границах [ROADMAP.md](ROADMAP.md).
Этапы 7–9 открыты. Последняя базовая приёмка Secure Execution + Client Access
описана в [docs/stage6-acceptance.md](docs/stage6-acceptance.md). Фактические
границы текущего Bitget — в [docs/bitget-contracts.md](docs/bitget-contracts.md).
Числа вертикальных проверок в разделах 7–9 и 14 относятся к указанным этапам.

**Биржи текущей production-приёмки:** Bitget (§9.1–9.6), Bybit (§9.9).
**Среда:** Ubuntu 26 (целевая 26.04 LTS), Linux, C++23, VS Code, CMake 3.28+, Ninja.
**Язык:** русский; имена файлов, API, код и машинные сообщения — английский.

## 1. Назначение

QXSGateway — универсальный технический слой взаимодействия приложений с официальными API криптовалютных бирж. Он выполняет HTTP-запросы, поддерживает внешние WebSocket и другие документированные соединения, подписки, авторизацию, соблюдение лимитов, обработку ошибок, восстановление связи и передачу оригинальных данных. Один публичный поток биржи по возможности используется всеми заинтересованными приложениями.

Текущий production-срез содержит два обязательных адаптера: Bitget (современный UTA V3, UTA WS JSON/RPC, SBE, hosted Agent Hub MCP/OAuth и профили §9.1–9.6) и Bybit V5 в объёме §9.9. Действующие контракты BingX, Binance и Gate.io сохраняются и тестируются; их дальнейшее расширение ведётся отдельно. API version определяется документированным статусом семейства. Добавление биржи не требует переписывать ядро или клиентский SDK. Endpoint-level покрытие целевого объёма обязательно до приёмки адаптера.

Проект предназначен для QUAXIS, Radar, QXSList, AltRegistry, InvestBot, торговых ботов и иных приложений владельца. Он не зависит от этих проектов и может использоваться самостоятельно. Общий код организован как C++23-библиотеки; `gatewayd` — самостоятельный потребитель общего слоя, а не место реализации биржевой логики. Клиенты, которым нужны общие внешние соединения и централизованные ключи, используют сервис через SDK. Локальное подключение библиотечного каталога для инспекции/подготовки без сети поддерживается; полноценное встраивание сетевого runtime требует явного отдельного решения по ownership, квотам и безопасности (разделы 2, 3, 11).

### 1.1. Основные правила

- Один демон, одна клиентская библиотека C++23, одна CLI-утилита; общие статические библиотеки реализации не являются отдельными сервисами. Не создавать отдельный микросервис на каждую биржу или протокол, не дублировать движки и не создавать отдельный репозиторий на каждый адаптер.
- Использовать готовые TCP, TLS, HTTP, WebSocket, JSON и криптографические библиотеки и принятую QXSLib v0.2.1; не реализовывать эти протоколы с нуля. Новая зависимость или расширение QXSLib — только при доказанном пробеле. Для ограниченного релиза локальной эксплуатации публичных API (`v0.1.0`) действуют решения владельца из [ROADMAP.md](ROADMAP.md) и [матрицы приёмки](docs/production-acceptance.md); все требования безопасности для будущего торгового production-релиза сохраняются.
- Поддерживать весь доступный официально документированный API целевых CEX-семейств, включая приватные, торговые, институциональные и AI-интерфейсы. Classic V2 и API V1 Bitget, выведенные из эксплуатации API, исторические локальные MCP/CLI/Signal/SDK и устаревшие SBE-схемы исключены. Адрес прежней документации сам по себе не доказывает устаревание действующего интерфейса.
- Не ограничивать каталог только рыночными данными и не объявлять неподдерживаемые возможности реализованными. Наличие продуктовой категории, SDK, AI Skills или UI-функции не является доказательством API.
- Описания API, запросов, ответов, каналов, лимитов, ошибок, версий и адресов по возможности находятся в отдельных файлах. Trusted origin, auth, wire policies и специфические действия проверяются независимо от клиентского ввода. Никаких произвольных URL/headers от клиента, динамической загрузки кода, недокументированных web/app API и обхода ограничений.
- Предпочитать RAW. Gateway унифицирует транспорт, метаданные и ошибки, но не навязывает общую бизнес-модель биржи и не изменяет финансовую точность.
- Не хранить рыночную историю, не анализировать рынок, не выбирать трейдеров, не рассчитывать торговые сигналы, не создавать ордера по собственной инициативе, не вызывать собственную LLM, не управлять пользовательскими депозитами.
- Не делать сайт, админпанель, регистрацию пользователей, брокер сообщений, Redis, Kafka, PostgreSQL, контейнерную оркестрацию, распределённый кластер или систему плагинов с динамической загрузкой. Технический локальный журнал команд — не торговая БД.
- Отдельные Web3 Wallet/DEX, merchant payment, fiat banking и самостоятельные продукты не входят автоматически; требуется подтверждённое назначение, официальный контракт и отдельное решение владельца.

## 2. Архитектура

```text
          Bitget | Binance | BingX | Bybit | Gate.io
                    REST / WS / RPC / FIX / MCP
                        JSON / GZIP / SBE
                               ^  |
                               |  v
             +-----------------------------------------+
             |     Общие библиотеки QXSGateway         |
             |  registry / immutable catalog          |
             |  contract compilers / protocol policies |
             |  execution / limits / session / journal |
             +-----------------------------------------+
                       ^  |                ^  |
                       |  v                |  v
                 gatewayd                 C++ library consumer
                 Unix / TLS               offline catalog / preparation
                       ^  |                (сетевой embed — отдельная политика)
                       |  v
                   SDK / gatewayctl / приложения
```

Ядро не содержит `if exchange == bitget` для конкретных рыночных методов и не знает бизнес-стратегий. Статический реестр `Registry` и `AdapterDefinition` привязывает exchange ID к доверенным REST и protocol profiles, wire-envelope правилам и официальным источникам. Адаптеры реализуют только реальные различия: подписи, auth, способ сопоставления ACK/RPC/event, binary codecs, особенности snapshot/delta, renewal/heartbeat, классификацию ошибок. Простые REST-методы обрабатывает один общий compiler/executor; WS-соединения — общий manager. FIX TCP/TLS session и MCP HTTP имеют отдельную семантику, но используют те же admission/deadlines/quotas/ACL/journal/diagnostics; SBE и gzip — форматы/кодеки, а не основание для отдельного демона.

Один асинхронный сетевой контур с настраиваемым числом потоков. Операции каждого соединения сериализуются strand или эквивалентом; блокирующая файловая работа и тяжёлое декодирование не блокируют I/O. Не выделять отдельный поток на каждую подписку/клиента. Сетевой контур не зависит от серверной БД. QXSLib обеспечивает проверенные transport primitives, runtime, bounded resource management и общие компоненты; Gateway владеет биржевыми контрактами и состоянием, а не переписывает QXSLib.

Границы ownership:

- `MultiStore` владеет immutable `MultiRevision`, содержащим отдельные immutable `Revision` всех зарегистрированных бирж. `ResolvedOperation`, `ResolvedStream`, `ResolvedRpc` удерживают именно использованную ревизию, пока живут borrowed descriptors. Prepared wire objects владеют собственными байтами и идентичностью операции, а не ссылками на временный input.
- Runtime владеет очередями, соединениями, отменой, deadlines, limiter, журналом и ACL; каждый процесс имеет явного владельца жизненного цикла. Не применять глобальные изменяемые singleton-сессии. Публичный библиотечный каталог не принимает секреты и не выполняет запросы.
- `gatewayd` является composition root: читает конфигурацию, управляет lifecycle, передаёт signals, открывает только разрешённые listeners. `gatewayctl` и SDK не содержат биржевых секретов/адаптеров, не создают собственные внешние биржевые соединения. Приложения одного владельца по умолчанию используют один daemon, чтобы не умножать subscriptions и не дробить общий IP/UID budget.
- Возможный встроенный execution runtime может использовать тот же код, но не является автоматически безопасным эквивалентом сервиса: несколько независимых процессов имеют отдельные соединения, расход памяти и лимиты; секреты попадают в адресное пространство владельца runtime. До отдельной приёмки такого режима не заявлять embedded trading API. Никакой второй реализации execution engine для embedded mode.

### 2.1. Идентичность и безопасность

Identity включает exchange/profile/environment/kind/operation ID и канонические параметры; private — account_ref и необходимые границы principal/permissions. Совпадающие имена операций разных бирж не объединяются. Public и private, live и demo, region, account mode, product, JSON/SBE, API keys и private entitlement разделены. Нельзя автоматически заменять профиль, хост, регион, окружение или ключ при отказе. Private session по умолчанию изолирована по аккаунту/credential generation; cross-account multiplex допустим исключительно при подтверждённой поддержке отдельной подписочной identity, авторизации, корреляции и изоляции каждого сообщения. Не смешивать private payloads даже на общей TCP-сессии.

Один общий ресурсный бюджет с bounded queues, fairness, cancellation, backpressure, защищёнными heartbeat/login слотами и атомарной admission для пересекающихся ограничений. Поддержка нового протокола не должна нарушать существующие контракты. При reload публикуется целый проверенный набор или ничего. Права и секреты проверяются отдельно и отзыв доступа сильнее удержания старой ревизии.

## 3. Стек и программные компоненты

| Компонент | Выбор для v1 |
|---|---|
| Язык/компилятор | C++23, GCC/Clang, проверка доступных возможностей на целевой Ubuntu и CI |
| Сборка | CMake 3.28+, Ninja, CMakePresets.json; debug/release/asan/tsan |
| Общая библиотека | QXSLib v0.2.0, commit `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`, проверенный локальный checkout |
| Async I/O, WS, входящий HTTP/WS | QXSLib Net/WebSocket/Server и Boost.Asio/Beast по фактическому принятому API |
| Внешний HTTPS/MCP | QXSLib HTTP/libcurl Multi API с собственным Multi worker и DNS executor; Gateway dispatcher принимает completion асинхронно, не дублирует socket/timer управление libcurl |
| TLS и криптография | OpenSSL и QXSLib Crypto; системное доверенное CA-хранилище, без отключения peer/name verification |
| JSON | Boost.JSON через QXSLib strict parse; неизменённые байты, precision, проверяемый профиль JSON Schema 2020-12 |
| Encoding/decimal | QXSLib Encoding, Decimal при необходимости точной арифметики; не дублировать percent encoding или округлять финансовые лексемы |
| SBE и compression | официальные XML каждого профиля, проверенный совместимый codec/code generator при необходимости; zlib gzip с лимитами; сохранять RAW |
| FIX | проверенный FIX engine/codec при наличии подходящей реализации; TCP/TLS, официальные dictionary, tag-value и SBE/hybrid только там, где документированы |
| MCP | официальный поддерживаемый HTTP transport, JSON-RPC, версия и OAuth profile подтверждаются; не собственный AI agent |
| IPC | Unix Domain Socket (HTTP/1.1, WS upgrade), QXSLib Server/Net по возможности |
| Remote | тот же HTTP/WS поверх TLS/mTLS, по умолчанию off |
| Логи/метрики/здоровье | QXSLib Log, Metrics, Health, stderr → journald, Runtime/Signals |
| Настройки/журнал | JSON, секреты отдельно; QXSLib Journal/SQLite только для разрешённых writes и технической дедупликации |
| Тесты | CTest, небольшой общий тестовый каркас, Python 3 для integration/inventory, sanitizers |

Не использовать gRPC/Protobuf в v1. Не добавлять второй JSON-движок без доказанной необходимости, собственную реализацию TLS/HTTP/WS, отдельный поток на подписку. Точные версии зависимостей, лицензии, совместимость и C++23-возможности проверяются, не предполагаются. При необходимости SBE/FIX codec выбирается после сверки схемы, лицензии и фактического wire protocol; передача RAW не зависит от полного декодера, но необходимая проверка целостности обязательна. QXSLib не расширяется только ради переименования существующего API. Её принятую матрицу не повторять целиком при каждой сборке Gateway.

### 3.1. Выходные компоненты и режимы сборки

- `gatewayd` — основной демон, один сервис для всех бирж.
- `gatewayctl` — CLI: status, capabilities, call, subscribe, config validate, reload, diagnostics; никаких обходов ACL.
- `libquaxis-gateway-client` — тонкий C++23 SDK для обращения к Gateway; без биржевых адаптеров, API-ключей и восстановления внешних соединений. Целевой CMake namespace `QXSGateway::client` после реализации этапа 6.
- Общие build-tree targets `QXSGateway::domain`, `QXSGateway::runtime`, `QXSGateway::config`, `QXSGateway::catalog`, `QXSGateway::rate`, `QXSGateway::http`, `QXSGateway::websocket`; заголовки `<quaxis/gateway/catalog.hpp>`, `<quaxis/gateway/http.hpp>`, `<quaxis/gateway/websocket.hpp>`. Доступны offline catalog/contract preparation и явно разрешённое public execution доверенного embedding; не обещается стабильный ABI или package install до отдельной приёмки.
- `QXSGATEWAY_BUILD_DAEMON` и `QXSGATEWAY_BUILD_TESTS` включены по умолчанию при standalone build, выключены по умолчанию при `add_subdirectory` в приложение. При подкаталоге Gateway владеет выбранным локальным checkout QXSLib; родитель не должен создавать вторую копию QXS targets. Публичные цели предоставляют C++23 compile feature и транзитивные зависимости. Новый TSan scope: domain, ResourceBudget, runtime, shared RateLimiter, native CommandJournal/SQLite, Upgrade grant validation, fair admission/control permit. JSON/Config, catalog, HTTP/WS execution/transport, PolicySlot, daemon/IPC SDK не входят; итоговая запись отражает фактическую матрицу.

## 4. Структура репозитория

Имя `QXSGateway`. Не создавать дополнительные репозитории и пустые каталоги ради структуры. Нормативный документ `SPEC.md`, последовательность `ROADMAP.md`, реальные команды `README.md`. Схема ниже включает существующие и целевые компоненты; целевые каталоги создаются при реализации, не как пустые заглушки.

```text
QXSGateway/
  CMakeLists.txt
  CMakePresets.json
  README.md
  SPEC.md
  ROADMAP.md
  .gitignore
  .vscode/                 # только переносимые настройки
  cmake/                   # проверка принятой QXSLib, build setup
  config/
    gateway.example.json
    access.example.json    # при реализации ACL
  exchanges/
    bitget/                 # UTA V3, WS, SBE, MCP
    binance/                # действующие продуктовые профили
    bingx/
    bybit/
    gate/
      manifest.json
      profiles.json         # доверенные REST профили/общие лимиты
      errors.json           # коды, классификация и retry rules
      protocols.json        # зарегистрированные WS/RPC/SBE/MCP/FIX profiles
      rest/                 # каталоги по профилям и группам операций
      ws/                   # расширяемые каналы, RPC, session rules
      ai/                   # официальные MCP server/tool contracts
      fix/                  # при реализации FIX: dictionary/session roles
      schemas/              # request/response/event schema и актуальный SBE XML
      examples/             # обезличенные fixtures из официальных docs
      coverage.json
    # Bitget research/contracts — сохранённый Zudoku корпус, не runtime
  include/quaxis/gateway/   # публичные интерфейсы библиотек и SDK
  src/
    core/                   # identity, status, resources, config, lifecycle
    catalog/                # registry, revision, schema, REST/protocol/quota contracts
    transport/              # HTTP, WS, TLS, MCP, FIX исполнители
    exchanges/              # статическая регистрация и специфические hooks
    server/                 # входящий API, ACL
    client/                 # SDK
  apps/
    gatewayd/
    gatewayctl/
  scripts/                  # воспроизводимые проверки и offline research helpers
  tests/
    unit/
    integration/
    contracts/
  deploy/systemd/
  docs/
```

Имена продуктов и профилей в runtime соответствуют реальным интерфейсам. `gate` — стабильный exchange ID для Gate.io, а не дополнительная биржа. `.vscode` содержит только переносимые настройки; секреты и артефакты build не коммитятся. C++-файлы могут группировать небольшие связные функции без избыточной декомпозиции на классы.

## 5. Внешние описания API — главный принцип сопровождения

### 5.1. Организация

Использовать обычный JSON, без своего языка программирования и исполнения скриптов. Каталог — часть версионируемого проекта, разворачивается отдельной read-only директорией. Настройки среды, ACL, секреты и подтверждённые entitlements отдельно. Runtime никогда не загружает документацию, `$ref` или код из сети при запросе клиента.

Стабильный уникальный `operation_id` начинается с exchange ID, например `bitget.uta.market.time`; он не зависит от URL и не переиспользуется для несовместимого смысла. Семейства, аккаунты и окружения — независимые профили, не взаимозаменяемы автоматически. У одного REST method/path внутри профиля не может быть нескольких ID с одинаковой семантикой; конфликты исходных описаний разрешаются до регистрации. Разные документированные варианты с фактическим различием параметров/semantics задаются явно. При несовместимой семантике нужен новый ID/ревизия и явный выбор клиента. Совместимое изменение URL допускается только в доверенном пространстве путей.

| REST поле | Смысл |
|---|---|
| `id`, `profile`, `kind`, `method`, `path` | identity, профиль, тип, HTTP method и путь |
| `auth`, `permissions`, `effect` | none или подтверждённый auth, требуемые права; read/write/transfer/withdraw/credential/admin |
| `parameters` | имена и mapping path/query/header/body, wire encoding, обязательность, типы, enum, диапазоны, defaults, ограничения сочетаний |
| `request_schema`, `response_variants` | ссылки на локальные схемы запроса и документированных ответов |
| `rate_limits` | группа, scope, максимум, weight, окно, условный/вычисляемый вес; также общие бюджеты профиля |
| `pagination` | none либо подтверждённая модель cursor/page/time-range, токены, условия завершения |
| `retry`, `timeout`, `cache` | поведение запроса, правила повторов, timeout, необязательный TTL |
| `source`, `verified_at` | официальный URL, дата сверки |

WS: endpoint profile, subscribe/unsubscribe templates или проверенный wire hook, login/auth, key fields, ACK/NACK, event matching, snapshot/update/error schemas, heartbeats и направления сообщений, reconnect, token renewal, sequence/CRC, text/binary/compression, возможность multiplex. RPC: отдельная request identity/correlation, параметры, success/error variants, quota и delivery rules. SBE: framing, endian, schema ID/version/template ID/block length, группы/var-data, authoritative XML, semantic decoder requirements. FIX: role (order entry/drop copy/market data), адрес/окружение/entitlement, transport/framing/dictionary, BeginString где применимо, logon/signature, heartbeat, sequence/reset/resend/recovery, order execution reports, throttle, disconnect rules. MCP: endpoint, auth, подтверждённая protocol edition, HTTP transport/session или stateless metadata, tools schemas, effect/access, pagination, notifications/errors. Не присваивать profiles статус executable по наличию адреса.

В текущем формате `manifest.json` перечисляет `schema_version`, `revision`, `exchange`, `profiles`, `schemas`, `operations`, `coverage`, `errors`, `protocols`. Текущая версия схемы 1; новые поля расширяются совместимо либо версия повышается. `protocols.json` перечисляет IDs разрешённых профилей и связанные с ними операции/каналы, а не произвольные endpoints, auth или шаблоны от клиента. C++ policy разрешает только проверенные типизированные wire rules и trusted endpoints; REST описания могут изменяться без перекомпиляции в пределах trusted origin/path/auth/effect. Конкретный формат и ограничения текущего подмножества подтверждают схемы и тесты. Не создавать подмену отсутствующей функциональности полем status. Новые JSON descriptors не получают возможность обходить ACL/side-effect protection.

### 5.2. Запросы

Приложение передаёт `operation_id`, параметры, `account_ref` если нужен private scope. Gateway проверяет типы, ограничения, permissions/effect, формирует точный path/query/headers/body, выполняет percent encoding через библиотеку. Схемы задают только документированные ограничения. Не добавлять искусственные обязательные параметры и неподтверждённые defaults. Сложные условия реализуются именованным типизированным C++ hook, а не произвольным скриптом. URI placeholders — только проверенные отдельные сегменты, без traversal, slash, query или host injection. Query может содержать repeated keys, CSV, JSON arrays либо скаляр по конкретному контракту; JSON/form body и media type документируются. Служебные заголовки Host, Authorization, Cookie, signing headers, content length и другие security-sensitive поля контролируются runtime. Не допускать CR/LF. Порядок/encoding/байты подписи совпадают с реально отправленными. Любой raw input проверяется строгим parser; если точную числовую лексему нельзя сохранить, блокировать подготовку вместо округления. `double` не используется для вычисления финансовых значений.

Не передавать полный произвольный URL, пользовательский Authorization, произвольный path template или shell. Хосты и профили выбираются из trusted registry. Изменение URL не может автоматически расширить права операции. Prepared HTTP содержит принадлежащие ему строки origin/path/query/body/headers/content_type, identity и quota costs; не открывает сеть, не резервирует лимит, не является ACL или подписью. Курсорная функция только извлекает проверенный следующий токен из success response, не запускает бесконечные циклы. Page/time-range поддерживаются по официальным контрактам конкретных методов; пустой/отсутствующий токен различать по документации.

Реальный публичный UTA REST descriptor (сокращённый пример на основании [B04]; названия схем соотносятся с manifest):

```json
{
  "id": "bitget.uta.market.time", "profile": "uta-v3", "kind": "rest",
  "method": "GET", "path": "/api/v3/market/time", "auth": "none",
  "permissions": [], "effect": "read", "parameters": [],
  "request_schema": "empty-request.json",
  "response_variants": {"success": "uta-time-success.json", "exchange_error": "rest-error.json"},
  "rate_limits": [{"group":"bitget.uta.market.time","scope":"ip","max":20,"weight":1,"window_ms":1000}],
  "retry": "safe_read", "pagination": "none",
  "source": "https://www.bitget.com/docs/catalog/market/market-data", "verified_at": "2026-12-10"
}
```

Это формат Gateway, а не форма запроса биржи. Один метод не требует отдельного класса. Схемы и типы переиспользуются; динамические данные инструмента и бизнес-валидация не превращаются в обязательную локальную модель биржевого риск-менеджмента.

### 5.3. Ответы: не один шаблон, а схема и варианты

Для каждого метода/канала сохранять JSON Schema поддерживаемого профиля 2020-12 (неподдерживаемый keyword отклоняется), отдельно examples. Schema задаёт структуру, обязательность, типы, null, массивы, альтернативы. Пример не заменяет схему. Для SBE — официальный XML и бинарные fixtures. Не создавать собственную универсальную систему преобразований.

Пример UTA server time response:

```json
{
  "$schema": "https://json-schema.org/draft/2020-12/schema", "type": "object",
  "required": ["code", "msg", "requestTime", "data"],
  "properties": {
    "code": {"const": "00000"}, "msg": {"type": "string"}, "requestTime": {"type": "integer"},
    "data": {"type": "object", "required": ["serverTime", "serverTimeMicros"],
      "properties": {"serverTime": {"type":"string"}, "serverTimeMicros": {"type":"string"}},
      "additionalProperties": true}
  }, "additionalProperties": true
}
```

Синтетический fixture в форме официального примера:

```json
{"code":"00000","msg":"success","requestTime":1780000000000,"data":{"serverTime":"1780000000000","serverTimeMicros":"1780000000000000"}}
```

- Варианты success/error/empty/partial/batch/snapshot/delta/ACK создаются только при документации или контролируемой проверке. Не считать пустой массив ошибкой или все HTTP 200 успехом. Bitget `code`, Binance REST HTTP status/error object, BingX `code`, Bybit `retCode`, Gate HTTP status/error label проверяются по профилю; конкретный method может требовать отдельную классификацию.
- Сохранять дополнительные поля, обязательные и критичные типы проверять. Неизвестный enum не подменять знакомым; передать как есть и отметить mismatch, если влияет на контракт. Не считать ошибку доказательством непередачи запроса.
- RAW сохраняется без пересериализации/преобразования в double, включая точные числовые лексемы. Допускается parse отдельных routing/error fields. Метаданные/схемы не округляют финансовые значения. Gzip: ограничивать и сжатый, и декомпрессированный размер, при необходимости передавать исходный wire payload и декодированное представление с различимым форматом.
- При несовпадении ожидаемого формата возвращать RAW и `SCHEMA_MISMATCH` (если выдача разрешена), не трактовать это как успешное торговое исполнение. Для потоков, требующих целостности, обозначить потерю синхронизации.
- Проверка исходящей схемы обязательна. Входящая проверка ограничена CPU/size, без молчаливого отключения на нагрузке. Для высокочастотных потоков допускается проверенный специализированный декодер критичных полей и контрактные тесты полного формата вместо дорогостоящего DOM на каждом сообщении; статус проверки явный.
- Remote `$ref` запрещены; локальные ссылки не выходят за каталог. Не сохранять private samples с реальными ключами, идентификаторами аккаунтов, адресами и балансами в Git. Limit document bytes, nesting, references, total file count and expansion. Не строить бесконечные циклы schema resolution.

### 5.4. WS и общие протокольные контракты

Реальный документированный UTA ticker [B07]. Текущий `protocols.json` хранит регистрацию, C++ policy формирует wire message (а не исполняемый DSL):

```json
{"id":"bitget.uta.ws.ticker","profile":"uta-ws-public","channel":"ticker"}
```

```json
{"op":"subscribe","args":[{"instType":"spot","topic":"ticker","symbol":"BTCUSDT"}]}
```

Другие документированные `instType` (usdt-futures, coin-futures, usdc-futures) требуют соответствующих profiles/params/response variants до допуска. Кандидат этапа 3 — только spot. Отписка использует тот же verified args с `op=unsubscribe`. Источник `https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel`. Для последующего расширения разрешена простая typed substitution `{"$param":"symbol"}` в JSON-дерево; не текстовая замена/выражения/код. Изменения topic/ACK и schemas обычно требуют обновления описаний и тестов, а изменение auth/handshake/binary format/sequence — небольшого hook. Не утверждать что любой новый канал уже может быть активирован JSON.

Общий `ProtocolProfile` различает transport (`websocket_stream`, `websocket_rpc`, `mcp`, `fix`) и encoding (`json`, `gzip_json`, `json_sbe`, `sbe`, `fix_tag_value`, `fix_tag_value_sbe`). Address, provisioned path (если host зависит от entitlement), access/environment, auth/heartbeat, quota actions и optional verified advanced rules — часть immutable policy. Пустой provisioned host не выдумывается и не используется как fallback. Public stream wire contracts: Bitget args, Binance stream subscription, BingX dataType, Bybit args/req_id, Gate channel/payload/time/numeric id. Классификация ACK/NACK/snapshot/event/unrelated/malformed — не подтверждение состояния LIVE. Epoch и pending request tracking принадлежат исполнителю. Binance public WS RPC `time` — корреляция ID, status, serverTime, вес 1; не смешивается с private RPC session или подпиской.

`QuotaCharge` задаёт расход в окне, `CapacityClaim` — одновременную ёмкость/lease; `QuotaPlan` объединяет все затронутые бюджеты. `QuotaDefinitions` отклоняет несовпадающий maximum одной группы/scope/window, дубли, нулевые или чрезмерные значения, collision rate/capacity. Разные окна не сливаются. Rate limiter в execution engine резервирует все charges и claims атомарно; ресурс освобождается после доказанного disconnect/ACK unsubscribe, не при отправке отписки. Источник и обозначение `local.*` отличают консервативный локальный потолок от документированного значения. Неизученные действия не получают пустой план. Shared budget REST/WS RPC обязан быть одинаковым в общей ревизии; key включает exchange/environment и подтверждённое значение scope, а не произвольную строку клиента.

Общие advanced contracts: Bitget актуальный SBE XML id=1 version=5, u16×4 LE header, templates 1001/1002/1003, fixed blocks/group dimensions/varString8; framing проверяет bounds, не заменяет декодер полей и sequence integrity. Binance FIX SOFH и session roles не смешиваются с Bitget SBE header. Bybit FIX recovery отдельно. MCP edition 2025-03-26/2025-11-25 использует соответствующий initialization lifecycle; редакция 2026-07-28 задаёт stateless request metadata. Выбор производится только после подтверждения server-supported revision. Общая JSON-RPC корреляция и tools/list page inspector — offline contracts, не авторизация tool и не его исполнение. Для SBE/FIX/MCP без проверенных operations, quotas, codec, session/access rules dispatch запрещён. Вся транспортная реализация этих протоколов относится к этапу их первого фактического адаптера, после общих HTTP/WS engines и ACL.

### 5.5. Версионирование и обновление

1. Сверить официальный changelog и изменённые операции; обновить profiles/descriptors/schemas/fixtures/coverage. Зафиксировать источник, дату, scope; при изменении compiled policy повысить и revision ID.
2. Выполнить текущий offline `gatewayd --check-catalog-set exchanges` (отдельная биржа — `--check-catalog PATH --catalog-exchange ID`) и контрактные тесты. После появления SDK/CLI использовать `gatewayctl config validate --catalog PATH`. Проверить uniqueness ID, refs, types, auth/effect, quotas и trusted hosts.
3. Развернуть новый неизменяемый каталог целиком. `gatewayctl reload` через административный API либо restart systemd при изменении бинарника. Не читать наполовину записанные файлы. Catalog path и список обновляемых бирж задаёт доверенный оператор, не клиент.
4. Сначала валидировать все выбранные каталоги, включая protocol/quota rules, затем одним CAS публиковать `MultiRevision`; ошибка оставляет прежнюю ревизию, первоначальная загрузка требует весь зарегистрированный набор. Нельзя публиковать частично валидную ревизию. Неизменившиеся биржи сохраняют прежние shared_ptr.
5. Уже отправленные запросы используют принятую ревизию до окончания; новые — актуальную. При несовместимом изменении канала `RECONFIGURING`, остановка старой подписки, повторная подписка только при совместимости параметров и прав, иначе явная ошибка. При revoke немедленно закрыть доступ, не ждать старой сессии.
6. Откат — предыдущий проверенный каталог и reload. Не откатывать права/секреты автоматически; не менять demo/live. Quota reservations/ledger не сбрасываются только из-за reload; при изменении лимитов безопасное перенесение budget и повторная admission. Каталожная совместимость не равна неизменности raw бизнес-формата.

Полуавтоматическая генерация каталогов из официальных машиночитаемых схем разрешена как offline research, но не автоматическая публикация в production на основе HTML, LLM или неизвестного MCP tool. Для Bitget — структурированные Zudoku OpenAPI `GetNavigationOperations`/`OperationsForTag` с сопоставлением nav/operations и сохранением исходных контрактов/числовых лексем. Датированный changelog, руководства и актуальный SBE XML дополняют источник. Legacy UTA docs допустимы только для действующего V3. Не исполнять JavaScript/команды из документации; не хранить корпусы старых API, устаревшие SBE, дублирующие исследовательские отчёты/SDK. Извлечение не semantic review и не permission. Не требуется универсальный web crawler. Для каждой другой биржи использовать её официальные reference/changelog/структурированные схемы; при конфликте источников сохранять evidence и блокировать неоднозначный контракт. При смене версии редактируются каталог, схемы, fixtures и при необходимости адаптер. Клиенты не меняют код, если их контракт не изменился; Gateway не обещает невозможной полной обратной совместимости RAW.

## 6. Входящий API Gateway v1

Единый небольшой интерфейс HTTP/1.1 + WebSocket, одинаковый для Unix socket и удалённого TLS. Все пути ниже — внутренний API Gateway, не биржевые endpoints; JSON UTF-8. Не требуется отдельный RPC-фреймворк.

| Метод | Путь | Назначение |
|---|---|---|
| GET | `/v1/health` | liveness, версия, readiness (не обещает доступность всех бирж) |
| GET | `/v1/status` | соединения, очереди, активные profiles, лимиты, состояние адаптеров |
| GET | `/v1/status?snapshot=1` | локальный снимок QXSAdmin, `observe` или `admin` |
| GET | `/v1/capabilities` | допустимые клиенту operation IDs, schemas, права, availability |
| POST | `/v1/call` | REST, документированный WS RPC, MCP tool call, поддержанные коррелируемые FIX actions |
| GET (Upgrade) | `/v1/stream` | subscribe, unsubscribe, data, status, error, ping/pong, подтверждённые потоковые операции |
| POST | `/v1/admin/reload` | атомарное обновление каталога и допустимых настроек; только администратор |
| POST | `/v1/admin/recovery` | локальный admin: страница журнала `after`, `limit` (1–100) |
| POST | `/v1/admin/reconcile` | локальный admin: сверка по `id` из recovery без назначения исхода |

QXSAdmin использует тот же SDK по Unix IPC, в том числе через локальный процесс
агента на целевой машине. `SO_PEERCRED` и policy устанавливают principal этого
процесса; сведения о пользователе из JSON не участвуют. Язык интерфейса и ID
подключения принадлежат клиенту. `instance_id` — уникальная метка из policy
или `null`, `boot_id` — случайный идентификатор запуска. Метка не удостоверяет
сервер. Для каждой пары отдельно хранить `config_revision`, `catalog_revisions`,
`api_version`, `service_version` и время снимка. Неизвестные поля игнорируются.
`sampled_at_ms` — Unix UTC; `fresh` относится к моменту сбора. После `valid_for_ms`
от начала запроса по монотонным часам клиента либо при ошибке считать данные
устаревшими. Не заменять отсутствие данных значением ноль.

Для QXSAdmin `reload` и `reconcile` требуют строку `if_match` из свежего
административного снимка. Действует только последний снимок данного principal
в течение 2 с; во время reload условие не выдаётся. Оно связано с запуском и поколением управления,
расходуется при допуске; конфликт — HTTP 409. Успешная публикация увеличивает
`config_revision`; ошибка оставляет прежнюю конфигурацию. Legacy `{}` и
`{"id":"..."}` сохраняют семантику v1 без проверки поколения. После потери ответа
сначала проверить новый снимок и при необходимости recovery; автоматический
повтор запрещён. Подробности — [SDK и CLI](docs/secure-execution.md#qxsadmin).

```json
{"request_id":"req-123","operation":"bitget.uta.market.time","params":{}}
```

Private call дополнительно содержит `account_ref` — локальный псевдоним, не секрет. Опционально `timeout_ms` в пределах верхней границы, `max_age_ms` (только для явно кешируемых чтений), `command_id` для побочных эффектов. При несовместимых параметрах ошибка до внешнего запроса.

Пример ответа (RAW JSON в строке сохраняет исходный текст):

```json
{
  "request_id":"req-123", "status":"OK", "operation":"bitget.uta.market.time",
  "profile":"uta-v3", "catalog_revision":"r1", "upstream_http_status":200,
  "exchange_code":"00000", "received_at_ms":1780000000020, "cached":false,
  "raw_json":"{\"code\":\"00000\",\"msg\":\"success\",\"requestTime\":1780000000020,\"data\":{\"serverTime\":\"1780000000000\",\"serverTimeMicros\":\"1780000000000000\"}}"
}
```

Для бинарного или не-UTF-8 ответа — `raw_base64` и `content_type`; без нормализации всех чисел. Разрешённые upstream headers только безопасные (например quota metadata, не cookies/Authorization). HTTP status биржи, code, message, состояние доставки, retry-after при известном, request ID, время, ревизия отдельно. HTTP статус Gateway относится к его собственному контракту; успешный технический обмен с биржей (в том числе явный отказ) — HTTP 200 и явный `status`; локальные validation/access/overload ошибки — соответствующие 4xx/5xx. Транспортный обрыв и неопределённые записи не трактуются как отказ биржи.

```json
{"type":"subscribe","request_id":"s1","operation":"bitget.uta.ws.ticker","params":{"symbol":"BTCUSDT"}}
{"type":"subscribed","request_id":"s1","subscription_id":"sub-1","state":"LIVE"}
{"type":"unsubscribe","request_id":"s2","subscription_id":"sub-1"}
```

`subscribed` после соответствующего upstream ACK либо присоединения к уже подтверждённому потоку; LIVE только по правилам готовности, SYNCING допустим сразу после ACK. `data` включает subscription_id, epoch, sequence (локальный счётчик доставки в пределах epoch), received time, catalog_revision, формат, payload. Счётчик Gateway не заменяет exchange sequence и не доказывает отсутствие внешних пропусков. Статусы/ошибки связаны с той же подпиской. Для JSON payload — RAW string; для бинарных высокочастотных потоков — WS binary frame: 4 байта big-endian длины метаданных, JSON UTF-8 metadata, затем неизменённые байты payload. Ограничения metadata и полного кадра проверяются до выделения. SDK скрывает кадрирование, документирует формат/версию и проверяет в тестах.

SDK поддерживает async `call`, `subscribe`, `unsubscribe`, `next`, `capabilities`, `status`; sync wrappers опциональны и не выполняются внутри event loop. После потери Gateway восстанавливать только подписки и явно безопасные чтения по политике; никогда не повторять write автоматически. CLI использует SDK, не подключается напрямую к бирже. Безопасность режима `gatewayd` не ослабляется из-за наличия build-tree библиотек. API пока целевой, на этапе 3 отсутствуют listener и исполняемые operations.

## 7. HTTP-клиент, очереди, лимиты

- Постоянный пул HTTPS соединений по origin и окружению, TLS с проверкой имени и цепочки сертификатов, тайм-ауты DNS/connect/total, лимит параллельных запросов, response bytes и очередь. Redirect по умолчанию запрещён; документированный redirect разрешён только на проверенный origin без передачи секретов на иной хост. TLS verification нельзя отключить в production. Не принимать адреса из upstream payload без доверенного профиля; SSRF protection включает scheme/host/port/path, DNS и redirect policy. Использовать принятую QXSLib HTTP, а не новый конкурирующий HTTP stack; выбрать фактически поддержанный async runtime contract, проверить cancellation и lifecycle до production.
- Лимиты учитываются совместно для приложений: endpoint/group, IP, UID, account/API-key, WS connection, согласно документированному scope. REST/WS RPC делят бюджет когда это требует биржа. Неизвестные пределы — консервативная явно локальная политика до проверки; она не называется официальной квотой. Целое число весов, не предполагать 1 request=1 unit. Несколько окон учитываются одновременно. Upstream headers/reset/Retry-After и discovery текущих limits не позволяют превысить другие известные потолки. Scope key не задаётся недоверенным клиентом. Различать sliding/fixed windows, reset time и capacity leases по официальным правилам. Реальный limiter применяется до send, атомарно по всем группам, включая reconnect, subscribe/unsubscribe, login, ping/pong и RPC. При изменении конфигурации не сбрасывать использованный бюджет.
- Общая очередь ограничена, включая recovery/MCP/FIX. Fairness между клиентами, отдельное место для heartbeat/login и технических запросов, чтобы поток чтений не блокировал контроль соединений. Запрос с истёкшим дедлайном не отправляется. Явная cancellation propagation и lifecycle; освобождение ресурсов RAII даже при исключениях. Время внешней подписи UTC и monotonic deadline раздельны; wall-clock jump не удлиняет тайм-аут.
- При 429/документированном лимите остановить соответствующую группу, учитывать Retry-After и документированные headers. Exponential backoff с jitter и ограниченным числом попыток безопасных чтений. Никаких бесконечных retries, обхода через смену IP и автоматического fallback на другой account/profile. Auth/validation/окончательный отказ не повторять. При rate-ban соблюдать весь документированный интервал. Не повторять writes с возможным побочным эффектом при неопределённом исходе.
- Single-flight объединяет одновременные одинаковые public safe reads при совпадении exchange/profile/environment/operation/канонических параметров, ревизии и совместимых deadlines. Private reads между клиентами в v1 не объединять; write никогда не coalesce по параметрам, только отдельная дедупликация `command_id`. Отмена одного потребителя не отменяет остальных; последнего — прекращает лишнюю работу когда это безопасно.
- Cache default off; только отдельные явно кешируемые public reads с TTL и `max_age_ms`. Ключ содержит exchange/profile/environment/operation/revision/канонические параметры. Не кешировать ошибки, writes, время подписи, private data/торговые результаты; не выдавать stale как fresh. Не создавать БД истории.
- Локальные defaults (не лимиты биржи): connect timeout 5 s; total timeout 15 s; не более 2 retries safe read в общем deadline; 32 concurrent HTTP requests/origin; 1024 pending requests/process; максимальный ответ 16 MiB; 64 клиента; 1024 сообщения или 8 MiB очереди/клиент (срабатывает меньший предел); общий budget буферов 128 MiB. Настраиваются после измерений, не повышают официальный предел без подтверждённого профиля повышенной квоты. Размеры запросов и прочие реальные значения — в конфигурации и принятом ResourceBudget; превышение явная ошибка, не неограниченное выделение памяти.

### 7.1. Общий HTTP dispatcher, connection ownership и квоты

Обязательная реализация — `QXS::http::Client` из принятой QXSLib v0.2.0, libcurl Multi cache, один долговечный клиент на совместимую транспортную/trust policy. У приложения нет доступа к URL или credential headers. Пул HTTP не создаётся на каждый API key, account или operation_id. Для request-scoped authorization допустимо переиспользовать HTTPS connection разных аккаунтов, если origin, окружение, egress, TLS identity и требования профиля совместимы и нет connection-bound authentication/cookies/client certificate. Подписывать каждый запрос отдельно после admission, перед transport, по фактически отправляемым байтам; не хранить секреты в pool key. Если авторизация привязана к connection, создать отдельный trust/auth partition. Ни одного автоматического fallback на более привилегированный ключ. При ротации credentials завершать соответствующие session-bound соединения; не сбрасывать IP/UID/master/account quota history. Владелец демона, а не клиенты, распределяет пулы и budgets.

QuotaContext задаётся доверенным resolver: exchange, quota namespace (текущее live окружение), egress identity, UID, account ID, master account ID, credential ID, connection ID. Различать documented scope `ip`, `uid`, `account`, `master_account`, `api_key`, `connection`. IP bucket общий для всех ключей, UID bucket общий для всех ключей одного UID, master bucket используется только при подтверждённой общей квоте семейства. Не суммировать квоты ключей или субаккаунтов без официального основания. Если provider объединяет quota между region/environment/product origins, разрешённая политика связывает их с одним quota namespace; до подтверждения не создавать параллельные независимые budgets. Credential generation применяется к session/secret lifetime, но не автоматически к quota identity. Использовать rolling window по монотонным часам; атомарно проверять все применимые windows и резервировать весь plan. Для async HTTP charge остаётся активным до завершения попытки, затем удерживается полный window: DNS/TLS задержка не создаёт лишний burst. Отмена или неудачная доставка не возвращает автоматически расход. Совместное использование лимитера в WS и HTTP требует общей wake/capacity semantics; текущий HTTP dispatcher единственный активный владелец. Несовместимое обновление определения лимита не сбрасывает history: fail closed до согласованного обновления/дренирования.

Диспетчер использует bounded pending queue, per-principal admission cap, round-robin между principal IDs, per-origin и global active limits, отдельный network callback mailbox. HTTP deadline абсолютный и не начинается заново при retry. Single-flight только public read GET/HEAD с одинаковыми exact wire bytes/revision, совместимыми deadline. У каждого consumer отдельный stop/deadline; upstream отменяется только после ухода последнего consumer. RAW неизменяемый shared payload; request_id привязывается к каждому клиенту при выдаче. Cache opt-in по descriptor TTL и max_age, bounded bytes/entries, только валидный public response, никогда time/secret/error/write. Retry только явно safe read GET/HEAD, максимум два, jitter, новый quota reservation на каждую попытку. 429 и documented business throttle -> cooldown; Retry-After seconds/HTTP-date учитывается, неизвестный код не retryable автоматически. Защитная блокировка exchange/egress не разрешает обход на другом API key. Наблюдаемые quota headers сохраняются; точная reconciliation upstream usage/reset/VIP limits реализуется по подтверждённому scope конкретного адаптера. Bybit IP-ban требует остановки соответствующих HTTP sessions; selective origin teardown остаётся обязательной проверкой адаптера, нельзя заявлять выполнение лишь по cooldown.

`HttpEngine` принимает immutable MultiRevision и явный allowlist public candidate operations; `DOCUMENTED` не автоматически активен. Текущий диагностический `gatewayd --probe-http` использует 15 GET (time/metadata/ticker каждой биржи) без listener, секретов, private/write или произвольного URL. `--check-catalog-set` остаётся offline, `executable_operations=0` в этом режиме не является метрикой HTTP probe. Public engine build-tree target `QXSGateway::http`, limiter target `QXSGateway::rate`; SDK для центрального демона — этап 6. Приёмка требует 61 offline test (19×3 + 4), фактический loopback TLS reuse и реальные безопасные 15 calls на целевой машине. Probe не активирует полноценный production daemon. При недоступности внешней биржи фиксируется реальная ошибка, не подменять fixture и не обходить географические ограничения.

Для time endpoints каждой биржи извлекать только документированное server time поле и единицу. Оценивать offset по midpoint монотонного RTT и wall clock, публиковать uncertainty; при wall jump, невалидной величине, чрезмерной задержке sample отклоняется. Не менять часы ОС и не выдавать диагностическую оценку за разрешение signed call. До реализации профильно-специфичных signing vectors, доверенной проверки времени, ACL и secrets private вызовы закрыты.

Локальные defaults текущего кандидата: 1024 consumers, 128/principal, 4 одновременно активных upstream attempts (глобально и на origin), 16 TCP/4 на host, 16 cached connections, 32 MiB retained queue, 88 MiB admission QXSLib, 8 MiB cache; это логические бюджеты, не обещание строгого RSS. Сохраняются пределы request 2 MiB, response 16 MiB, 60s max deadline. Будущий владелец Runtime свяжет их с ResourceBudget/settings; передаваемые потребителям shared payloads дополнительно ограничиваются входящими очередями. Не запускать отдельные public engine экземпляры в каждом прикладном приложении.

## 8. WebSocket и другие потоковые протоколы

- Внешнее соединение создаётся по необходимости и переиспользуется; допустимо распределять каналы по нескольким соединениям согласно лимитам/нагрузке. Раздельно public/private, profile, demo/live, account_ref, JSON/SBE, а также RPC и stream когда биржа различает endpoint. Не смешивать private account payloads; shared session только при доказанной per-subscription isolation. Не требовать отдельное соединение на каждый symbol или API key. Для session-bound auth pool key содержит конкретную authentication identity/generation; для multi-account subscriptions выделять проверенное upstream subscription ID и account-specific routing. При сомнении использовать отдельную private session. Не переносить Binance подписочную семантику на Bitget, Bybit, BingX или Gate без документированного подтверждения.
- Реестр подписок: key = exchange + profile + environment + channel/operation + нормализованные params + account_ref для private; совместимость ревизий проверяется. Public identical streams объединяются; private только внутри одного авторизованного account и области доступа. Каждый потребитель имеет отдельную ссылку и bounded queue.
- Поток существует пока есть хотя бы один потребитель. После последнего — отписка с настраиваемым grace period (default 5 s), не тратить квоту при быстрых переподключениях. Закрывать unused connection после idle timeout (default 60 s). ACK/NACK/timeouts subscribe/unsubscribe, гонки разрешаются state machine реестра. Capacity lease не освобождается до подтверждения освобождения либо закрытия соединения.
- Heartbeat по профилю: WS ping/pong control frames, текстовые Bitget `ping`/`pong`, BingX server `Ping` и client `Pong` после bounded gzip decode, Bybit JSON ping, Gate documented control/message heartbeat. Не путать форматы и не переносить значения между профилями. Тихий рынок не означает мёртвое соединение; отслеживать heartbeat/liveness отдельно от торговых событий. Login ACK и token renewal до истечения, expiry/revocation должны блокировать private output. Неподтверждённый heartbeat не исполняется.
- Reconnect после обрыва: потоки пометить stale/unavailable, закрыть старое соединение, backoff с jitter (local default 1–60 s), соблюдать connect quotas, заново авторизоваться и восстановить только активные subscriptions, проверить ACK и начальную синхронизацию. Не делать reconnect storm. LIVE только после проверки readiness.
- RAW snapshot/delta, не строить обязательный общий стакан. Для sequence/CRC применять документированную проверку и resync. При позднем присоединении к delta stream не отправлять произвольный delta как snapshot. Использовать документированный snapshot/bootstrap с буферизацией и сверкой границы либо отдельную внешнюю подписку до snapshot, если допустимо; иначе `RESYNC_REQUIRED`. Не изобретать алгоритм восстановления если непрерывность недоказуема.
- Для snapshot допускается последнее полное актуальное сообщение с меткой времени, если клиент запросил начальное состояние. Trades/orders/fills/deltas пропуски не скрывать. Медленный клиент: отключить/перевести в RESYNC_REQUIRED при overflow; coalesce snapshots только явно lossy с skipped count. Не блокировать внешний WS и других клиентов. Декомпрессия с отдельным budget и лимитом результата, binary framing проверяется до allocation. Сохранять wire encoding и RAW.
- Состояния `CONNECTING`, `SUBSCRIBING`, `SYNCING`, `LIVE`, `RECONNECTING`, `STALE`, `RESYNC_REQUIRED`, `RATE_LIMITED`, `UNAVAILABLE`, `RECONFIGURING`. Epoch меняется при нарушении непрерывности/пересоздании потока. Никаких обещаний replay, exactly-once или всей рыночной истории. После reconnect клиент восстанавливает состояние средствами доступных REST/WS методов.
- WS RPC: отдельная correlation по документированному ID, не путать событие подписки, ответ торговой команды и order update; не повторять команду при потере ACK. FIX sessions: logon и handshake, role-specific dictionaries, heartbeat/TestRequest, sequence numbers, reset/resend/gap rules, execution report и disconnect semantics строго по конкретному профилю; если resume не поддержан, не имитировать replay. События FIX и RPC используют общие admission/delivery/journal/ACL. Market data role не получает trade permission. Никакой production FIX отправки для теста.

### 8.1. Общий WS engine: граница вертикальной приёмки

- Один `WsEngine` на владельца runtime, один долгоживущий QXS::websocket Client, один I/O worker и один scheduler с ограниченным mailbox и уведомлениями. Не выделять поток на подключение, подписку или клиента. Не использовать отдельный WS клиент для каждой биржи. Вызовы снаружи pull-based; пользовательский callback не выполняется на сетевом strand.
- Приёмка этапа 5 охватывала пять проверенных public snapshot contracts и Binance public `time` RPC. Session key содержит exchange/profile/environment/encoding/auth; profile неизменяемый на срок engine. Для private/credential/session-bound профилей обязательны account/UID/key isolation и проверка прав каждой подписки.
- Одинаковая операция + нормализованный symbol используют один channel. Несколько compatible channels используют один сокет в пределах локального и документированного capacity. Session/channel capacity leases хранятся до stopped / matching unsubscribe ACK; один центральный WS manager отвечает за эти leases. Connect quota и каждое application message резервируются в общем RateLimiter; production clock снимается под mutex. При остановке физического socket освобождаются только его connection-scoped buckets, IP/UID/master/account/key сохраняются. REST и WS RPC используют общий RateLimiter при одном runtime.
- `LIVE` только после ACK + первого подходящего snapshot; новый потребитель ожидает следующий snapshot. На disconnect очереди очищаются, epoch меняется при восстановлении, sequence локальный и не доказывает непрерывность upstream. Устаревший snapshot меняет состояние на STALE, но отсутствие торговых обновлений не равно смерти транспорта. Delta/event channels без reviewed continuity/bootstrap hooks не исполняются. Для Binance Spot bookTicker не предполагать непрерывную последовательность update IDs. Не объявлять весь T11 закрытым snapshot-тестом.
- Bitget: text ping 30 s; Bybit: JSON ping 20 s; BingX: server Ping/Pong после bounded gzip; Binance/Gate: RFC6455 control через QXSLib. Локальный application pong deadline 10 s. У Binance плановая смена соединения до 24 h; локальный потолок 2 application messages/s оставляет headroom под автоматические Ping/Pong. QXSLib не предоставляет отдельный admission callback для protocol control frames, поэтому точный runtime учёт всех таких кадров остаётся ограничением и должен быть подтверждён перед полной адаптерной приёмкой. Auto reconnect QXSLib отключён: новые попытки допускает только Gateway. Exponential backoff + jitter, ограниченные retries, стабильный reset, никакого replay RPC.
- Bounded defaults: 16 sessions, 40 channels/session (меньше при ограничении профиля), 512 consumers, 128/principal, 16 queued packets/consumer в standalone engine, 1 MiB на очередь consumer, 16 MiB logical queue bytes, transport mailbox 512 events/8 MiB, 10 s ACK, 30 s freshness, 5 s unsubscribe grace, 60 s idle. В gatewayd число пакетов в очереди consumer ограничено минимумом из 128 и `limits.client_queue_messages`. Этот предел учитывает короткие всплески, когда transport обрабатывает пакет сообщений до следующей отправки клиенту. Лимиты байтов могут быть уменьшены конфигурацией. Overflow consumer — отдельный RESYNC_REQUIRED. Overflow mailbox — fail closed transport drain, без скрытой потери сообщений. Gzip: один member, CRC, bounded output. RAW JSON после декомпрессии сохраняет bytes/lexemes, compressed wire bytes не сохраняются baseline. SBE RAW binary не активирован.
- RPC correlation по unique request ID; public time без replay, deadline абсолютный, ошибки 429/418 дают shared cooldown. Отдельная сессия RPC и stream, если upstream endpoint различен. Private writes до ACL/journal запрещены. Отсутствие результата не является подтверждением исполнения.
- Диагностический `gatewayd --probe-ws exchanges` не включает listener, проверяет 5 public streams, два потребителя одного payload, unsubscribe ACK и 1 public RPC. HTTP probe остаётся отдельной диагностикой. Offline inspection по-прежнему `activated=false`; это не запрет explicit probe. Production runtime wiring, Unix client API и авторизация входят в этап 6; не объявлять всю архитектуру активированной на основании отдельных probes.


## 9. Целевые адаптеры и карта отложенных интеграций

Дата проверки базовых источников: 2026-12-10–11. Реализация только документированных действующих CEX API. До private тестов подтвердить account mode, product, permissions, entitlement, eligibility. Наличие контракта не гарантирует доступ конкретного аккаунта. Не переводить аккаунты на UTA или другой account mode самостоятельно, не изобретать endpoint полного рейтинга произвольных copy traders. Источник старого возраста/URL может описывать действующий интерфейс; сравнивать профильную документацию, changelog, schemas и examples, не угадывать метод/поля/query/body/quota/права/ошибки. Неразрешённая операция блокируется. Подразделы 9.1–9.6 содержат обязательные детали Bitget; 9.7–9.10 — остальные биржи; 9.11 — общий scope и карта текущих contracts.

### 9.1. Bitget — область REST

Bitget исключительно UTA V3 REST, UTA WS JSON/RPC, актуальный SBE, hosted Agent Hub MCP/OAuth и подтверждённые профили доступа. Classic V2/API V1 не поддерживаются и не сохраняются как справочный runtime corpus. `/legacy-docs/uta/` может описывать действующий V3; адрес сам по себе не доказывает устаревание. Другие семейства требуют отдельного решения и подтверждения необходимости.

| Семейство | Обязательная область инвентаризации и реализации |
|---|---|
| UTA market | instruments, tickers, orderbook, fills, candles/history, funding, open interest, public config, trading/risk parameters, available insights |
| UTA trading | обычные и пакетные ордера, изменение/отмена, стратегии/trigger/TP-SL, positions, fills, history |
| UTA account | активы, режимы, настройки, маржа, заём, subaccount, комиссии, депозит/вывод/перевод и иные документированные операции |
| UTA financial | Copy Trading, Earn (все документированные продукты), P2P, Crypto Loans, Tax |
| UTA stock/derivatives | Reality/rToken, Stock+, Options, CFD и другие опубликованные продуктовые разделы |
| UTA institutional | Broker, Affiliate, Institutional Loan, Custody, STP, Institutional Rate Limit, прочие официальные разделы, в том числе whitelist |
| Дополнительные интерфейсы | новые документированные разделы, официальные выгрузки/feeds или API AI, если предоставлены биржей для программного использования и применимы к сервису |

Таблица не заменяет полную инвентаризацию [B02]. Отсутствие Launchpool, trading bots, listings, copy-trading, GetAgent в REST нельзя компенсировать вымышленным endpoint; при официальном другом интерфейсе включить там. Не использовать внутренние web/app endpoints и не выдавать UI-only функциональность за API.

### 9.2. Bitget — профили соединений

| Профиль | Адрес |
|---|---|
| REST | `https://api.bitget.com` |
| UTA v3 public WS | `wss://ws.bitget.com/v3/ws/public` |
| UTA v3 private WS | `wss://ws.bitget.com/v3/ws/private` |
| UTA v3 public SBE | `wss://ws.bitget.com/v3/ws/public/sbe` |
| UTA demo public/private WS | `wss://wspap.bitget.com/v3/ws/public` / `wss://wspap.bitget.com/v3/ws/private` |
| AI Agent Hub MCP | `https://agent.bitget.com/mcp` |

[B05,B08,B11,B12]. REST demo: точный URL/headers/keys/operations по отдельной документации, не production credentials. UTA demo, VIP, Lo-La и иные подтверждённые UTA адреса — отдельные проверенные profiles, VIP только при подтверждённом доступе. Не fallback на произвольный endpoint. WS routes сверять с UTA Quick Start и конкретным channel, не поисковым фрагментом/устаревшим примером. Профили таблицы описывают target scope; не все уже зарегистрированы в runtime.

### 9.3. Bitget — общая авторизация и время

REST auth: ACCESS-KEY, ACCESS-SIGN, ACCESS-TIMESTAMP, ACCESS-PASSPHRASE; HMAC-SHA256/Base64 либо официальная RSA/Base64 по выбранному профилю [B05]. Подписывается timestamp + uppercase method + path + query с `?` при непустом query + body. Точные sorting/encoding и body сверять по профилю; signed bytes совпадают с отправленными. Ключ/passphrase/signature не логируются. Время REST — ms, допустимое окно сверяется (для приведённых Bitget правил 30 s). UTA server time `GET /api/v3/market/time` [B04]; система синхронизирует часы, Gateway оценивает offset, при недостоверном времени блокирует signed requests, сам часы не изменяет. Monotonic clock для deadlines.

WS private login отдельным профилем. [B05] описывает `timestamp + "GET" + "/user/verify"`; единицу timestamp подтверждать по действующему профильному контракту и controlled test из-за противоречий примеров. Проверить login ACK до подписок/trading RPC. HMAC/RSA и demo проверяются официальными/синтетическими vectors. Auth/permission error не исправляется более привилегированным ключом.

### 9.4. Bitget — лимиты UTA

Документированные исходные значения [B05]; хранить profiles/descriptors и verified typed policy, не размножать число по callers:

| Ограничение | Значение |
|---|---|
| REST common-domain quota | 8000 requests/IP/min |
| Endpoint | индивидуальный scope/квота со страницы метода |
| REST/WS RPC | общий бюджет соответствующих операций |
| WS connect attempts | 300/IP/5 min |
| Одновременные WS connections | 100/IP |
| Запросы подписки | 240/hour/connection |
| Каналы | 1000/connection max, рекомендация менее 50 |
| Text heartbeat | 30 s, без ping 120 s сервер отключает |
| `ping` | 10/5 s/connection |
| `login` | 2/5 s/connection |
| `subscribe` и `unsubscribe` | по 50/5 s/connection независимо |

Не переносить на другие profiles/SBE/MCP без документации. Подсчёт args/batches и scope проверять; при неопределённости консервативно и явно. Текущий `QuotaPlan` стандартного public UTA дополнительно учитывает unsubscribe в общей часовой квоте; default 40 каналов — локальный потолок, не биржевой. Heartbeat не превышает квоту. VIP/institutional проверять отдельно. Несколько экземпляров с общим IP/UID должны иметь распределённую вручную квоту или одного активного владельца scope; v1 не обещает распределённый limiter между процессами.

### 9.5. Bitget — WS JSON и SBE

Все официальные public/private channels: prices, trades, orderbooks, candles, derivatives, account/positions/orders/fills, документированные WS trading operations. UTA topic/symbol по странице конкретного канала. Public spot ticker `instType: "spot"`, для ряда private `instType: "UTA"` [B07,B10]. Другие продуктовые варианты отдельно.

SBE [B11] — бинарный public stream, JSON text control, binary market data. Сохранять frame type/payload. Только официальный актуальный XML `schemas/sbe/bitget-v5.xml`, schemaId=1 version=5; старые XML/несовместимые fixtures/декодеры исключены. Несовпадающий опубликованный binary example не эталон, причина фиксируется. При обновлении протокола пересмотреть XML и tests. Все документированные каналы, включая BBO, 50-level orderbook, public trade и новые, включаются в coverage. SDK RAW bytes, проверенный codec для критических полей, типизированный helper допустим. Не переводить весь поток в JSON. Unknown template/schema version не считать декодированным. Длина, endian, root/group bounds, scaling/exponent, sequence, category, symbol, snapshot/update semantics — по XML и документированному каналу. Текущий framing контракт проверяет u16x4 header, templates 1001/1002/1003, root sizes 40/64/16 bytes и repeating groups 16+16/none/40 bytes, varString8. Это не semantic decoder, orderbook resync или live verification.

### 9.6. Bitget — Agent Hub MCP и AI

Hosted MCP `https://agent.bitget.com/mcp` [B12], публичная часть market research и OAuth/Agentic account для требующих входа функций. Agentic account может иметь отдельный баланс, не считать основным. Категории: крипторынок, market/on-chain data, analytical signals, trading/account tools, stock/tokenized research — только по действующему каталогу. Gateway — MCP client, не MCP server/самостоятельный AI agent. Официальный поддерживаемый HTTP transport, OAuth, согласованная/подтверждённая версия стандарта. Для редакций с initialization: `initialize`, session lifecycle, Streamable HTTP/документированные SSE responses, `tools/list` со всеми страницами, `tools/call`, errors и поддерживаемые notifications. Для 2026-07-28 — stateless request metadata и соответствующий transport/capability discovery, без навязывания старой обязательной сессии. Не считать, что Bitget уже поддерживает конкретную редакцию; подтвердить у сервера. Names, input/output schemas, content/isError, auth, pagination, limits — из официального контракта и discovery, не маркетингового количества tools.

При недоступной OAuth вернуть `AUTH_REQUIRED`; пользователь выполняет официальное браузерное подтверждение и может отозвать доступ. Не выдумывать OAuth client ID, redirect URI, scope, grant, endpoint. `ai/mcp.json` содержит endpoint, допустимые версии/transport, auth, timeouts, local limits; `ai/tools.json` хранит review-approved IDs/names, schemas, effect/access/source/revision. Discovery новых/изменённых tools не расширяет разрешения; unknown/modified critical tools блокируются до проверки. `readOnlyHint` не основание для выдачи доступа. Не выполнять команды из tool outputs/descriptions, они недоверенные данные. Side-effect tool call подчиняется journal/ACL/no automatic retry. Не передавать API secrets, чужие данные или не требуемый context.

Исключены исторические локальные Node.js MCP/CLI/Signal/SDK, stdio bridge и команды их установки; не запускать Node.js/npx в демоне. GetAgent [B13] — продуктовый помощник; отдельный public prompt/inference API не подтверждён. Не придумывать `chat/completions`, не приравнивать к MCP; `NO_DOCUMENTED_API` до официального подтверждения. Bitget Wallet отдельный Web3 продукт, не смешивать ключи/модели CEX; независимый API только при согласованном scope.

### 9.7. Binance

Отложенная интеграция; ниже техническая карта для будущего этапа.

Источники [N01–N05]. Целевые CEX-семейства — Spot/Margin, USDⓈ-M/COIN-M Futures, Options, Wallet/Subaccount, Earn, Loans, Copy Trading и другие действующие официальные продуктовые группы, включая institutional/broker и дополнительные программы при наличии документированного API. Не переносить Spot API на derivatives, portfolio margin или regional platform. Разделять demo/testnet и live. Обязательные REST, WS streams, WS RPC, SBE и FIX для подтверждённых продуктовых семейств; MCP только если официально доступен как CEX interface, SDK/skills не доказательство отдельного протокола.

Spot REST `https://api.binance.com`, `/api/v3/`; Spot WS JSON streams `wss://stream.binance.com:9443/stream`, RPC `wss://ws-api.binance.com:443/ws-api/v3`, public RPC отдельно от signed/private. SBE market data profile `wss://stream-sbe.binance.com:9443/ws` с Ed25519 API key, не anonymous. Проверить дополнительные product endpoints, region/alternate origins, REST signing variants (HMAC/RSA/Ed25519 по применимости), timestamp/recvWindow, permission scopes, user data session и обновление ключей. Exact query/body/signature; HTTP status, exchange error codes, WS RPC status/error/result. `exchangeInfo` и `rateLimits` — источники текущих weights/windows. Например Spot public `time` weight 1 (REST/WS RPC), WS API connection weight 2. Общий REQUEST_WEIGHT IP budget; текущие локальные окна 100/s и 1200/min не объявляются официальной квотой. Streams 5 incoming control messages/s и max 1024 streams/connection; connect attempts сверять отдельно. Консервативный local shared connect 300/IP/5 min не означает один биржевой счётчик для разных endpoint families.

FIX: документированные роли Order Entry, Drop Copy, Market Data, отдельные `fix-oe.binance.com`, `fix-dc.binance.com`, `fix-md.binance.com` с TLS. Порт 9000 tag-value FIX4.4, 9001 hybrid, 9002 SBE — только по подтверждённой матрице endpoint/role. Проверить Ed25519 logon, SenderCompID/TargetCompID, ResetSeqNumFlag, HeartBtInt (5–60 s в текущем reviewed профиле), session limits, message handling mode, execution reports, recovery/resend rules. SBE SOFH — little-endian length + encodingType 0xEB50, binary message header 20 bytes в текущем FIX contract. Не использовать Bitget header или универсальный reset/resume для всех бирж. Реализация и тесты каждого FIX operation/role обязательны до приёмки Binance, без live orders.

### 9.8. BingX

Действующие контракты обязательны для регрессии. Ниже — карта дальнейших задач
BingX Bot Copy Service вне текущей production-приёмки.

Исследовать актуальные официальные API и продукты полностью. Реализовать
официально доступные операции, необходимые для BingX Bot Copy Service,
ТЗ v4.0: обнаружение и история ботов/стратегий, входные данные для анализа и
проверки риска, публичные рыночные данные, приватное состояние, управление
копированием и зависимое торговое исполнение с reconciliation. Подтвердить
доступность функций Strategy Plaza, AI Strategy Lab, Grid, DCA, Signal
Trading и классического копитрейдинга отдельно. Трассировка ТЗ связывает
требование, источник данных/действие, официальный контракт, компонент,
проверку и статус; данные трейдера не заменяют данные стратегии.
UI-only функции и отсутствие публичного API фиксируются как ограничения.
Партнёрский доступ подтверждается официальным контрактом. Gateway
использует общее ядро и IPC/SDK; финансовая логика и PostgreSQL-хранилище
будущего сервиса вне его ответственности. Внутренний CommandJournal
Gateway остаётся на SQLite.

Источники [X01–X03]. Современные Spot, perpetual/swap, другие документированные CEX-семейства и wallet/account/trading/history/copy/earn и дополнительные продукты при наличии официального интерфейса. Проверить product-specific versions, domain, account/permission model, demo, HMAC-SHA256 signing, timestamp/recvWindow/API-key headers, точную сортировку параметров и URL encoding. Не переносить swap V2 на Spot или Standard Futures. Текущий REST `https://open-api.bingx.com`, `/openApi/swap/v2/` — один проверенный профиль, `code=0` и `msg` по конкретным response variants. Документированные лимиты per endpoint/shared IP/account проверяются до execution; локальные потолки не называются биржевыми.

Для signed perpetual read-only `swap-account` использует
`GET /openApi/account/v1/uid` с тем же ключом и явным ACL. Профиль
`swap-account-vst` требует тот же proof на отдельном origin
`https://open-api-vst.bingx.com`. `userId` из V3 balance может быть
замаскирован и не подтверждает личность. Подписанный proof VST имеет только
offline evidence; публичные часы VST подтверждены через Unix IPC в Demo.
Scope и список поддерживаемых reads приведены в
[карте BingX](docs/bingx-bot-copy-feasibility.md#signed-rest-собственный-usdt-m-perpetual-account).

Public swap WS `wss://open-api-swap.bingx.com/swap-market`, private profile с официальным listenKey lifecycle. Subscribe/unsubscribe с `id`, `reqType` sub/unsub, `dataType`, hyphenated symbol; ACK по точному string ID и `code`; для текущего public depth5@500ms подтверждённый live subscribe ACK может содержать пустой `dataType` и `data=null`. Отсутствующий/пустой topic в ACK не участвует в маршрутизации, непустой обязан совпадать; data отсутствует или null, код успеха — integer 0. Snapshot требует точного documented topic, положительного ts и проверенных asks/bids; ACK не означает LIVE. GZIP — bounded decompression и строгий JSON parse после декодирования; server `Ping` → client `Pong` с правильным encoding. Не применять unsigned data stream к private account. Противоречия official docs/examples по topic/field variants фиксировать; не утверждать semantic correctness только по docs bundle. SBE/FIX/MCP или другие специализированные интерфейсы включаются только при официальном подтверждении; в текущей карте отдельный такой runtime profile не зарегистрирован. AI Skills/SDK являются дополнительным evidence, не самостоятельным API.

### 9.9. Bybit

Источники [Y01–Y06] и [закреплённый corpus](docs/bybit-api-corpus.md). Обязательный срез: публичные рыночные REST-чтения V5, signed read-only собственного UTA (identity, состояние аккаунта, балансы, позиции, действующие и исторические ордера и исполнения) и публичные рыночные JSON WS для spot/linear/inverse/options. Для каждой операции нужны отдельное решение review, schema/fixture, квоты и доказательство её допуска. Корпус включает и другие продукты; запись в нём не даёт разрешения. Совпадающие method+path требуют явного решения о продукте и схеме. Pre-upgrade spot не активировать без новой официальной сверки после срока окончания поддержки.

REST `https://api.bybit.com`, `/v5/` для стандартного профиля. Testnet, Demo и регионы — отдельные пары origin/credentials/ACL с собственным списком подтверждённых операций, без fallback. Signing V5: HMAC-SHA256 lowercase hex / RSA-SHA256 Base64; `timestamp + apiKey + recvWindow + exact GET query` (без `?`) или те же префиксные поля и точные POST JSON bytes. Заголовки `X-BAPI-*`, часы `/v5/market/time`, окно `server_time - recvWindow <= timestamp < server_time + 1000`. Контракт envelope `retCode`/`retMsg`/`result` и cursor pagination проверяется отдельно от HTTP. UID и IP limits не смешиваются; HTTP 403 IP-ban требует останавливать затронутые сессии (§7).

Public WS: выверенные category-specific origins, `op`, `args`, `req_id`, ACK/NACK, JSON heartbeat, snapshot/delta/sequence/recovery по каждому каналу. Документированные connection attempts 500/5 min/IP и 1000 одновременных market-data соединений/IP на категорию; локальные потолки помечаются отдельно. Private WS и trade RPC могут войти только после подтверждения wire contract, прав/доступа и изоляции account/session, включая корреляцию ACK и recovery. Торговая проверка — fake, либо отдельно разрешённая Demo/Testnet.

Entitlement-only Bybit SBE/MMWS и FIX остаются неактивными. Отдельное решение владельца: оставить их вне обязательной приёмки или включить конкретные профили T14/T23 с предоставленным доступом. Для MMWS нужны выданный адрес, официальный XML/layout и семантика восстановления; путь `/v5/public-sbe/spot` не определяет host. Для FIX [Y06] нужен отдельный reviewed FIX4.4 contract order-entry, включая logon, session roles, sequence/reset/resend и recovery; не применять Binance dictionary или SOFH автоматически.

### 9.10. Gate.io

Отложенная интеграция; ниже техническая карта для будущего этапа.

Источники [G01–G04]. API V4 и действующие дополнительные CEX интерфейсы: Spot, margin, futures/settlement groups, delivery/options, unified account, wallet, subaccounts, transfers/withdrawals, earn/loans, copy trading, institutional/broker и прочие официальные группы. `https://api.gateio.ws`, `/api/v4/` для текущего REST profile; product/region/testnet separately. Подпись SHA512 по официальному canonical string (method, path, query, body hash, timestamp), HMAC и headers по profile; exact bytes, query order и timestamp/expiry semantics. Path parameters и repeated/query/form formats по endpoint. HTTP status/error label/message; отдельные варианты success/empty/partial/batch. Лимиты endpoint/IP/UID/product/connection и response headers по docs.

Spot WS `wss://api.gateio.ws/ws/v4/`, futures/delivery/options и private/RPC endpoints по конкретному семейству. Subscribe/unsubscribe `channel`, `event`, `payload`, timestamp, ID (где поддерживается); ACK и `update` различать, коррелировать pending command/channel/params; не считать `error:null` достаточным без success status. Gate API trading WS auth и ID/delivery semantics строго по docs. SBE и hosted Agent API/MCP, если документированы для CEX scope, обязательны; отдельные profiles, schemas, entitlement/transport/OAuth. Не переносить binary layout от других бирж. Локальные public WS quotas текущего кандидата — не официальные limits. Отдельные Web3/merchant продукты не входят автоматически.

### 9.11. Общая карта контрактов и граница этапа 3

На этапе 3 зарегистрировали 39 protocol profiles: Bitget 4, Binance 13, BingX 2, Bybit 15, Gate 5. Они описывали проверенные различия transport, encoding, auth и endpoint. 18 REST-кандидатов (4/4/3/3/4), пять public WS и один Binance public WS RPC `time` имели offline compiler/tests со статусом `DOCUMENTED`. Исследовательская карта каждой биржи охватывает все официальные CEX-семейства, а runtime-каталог — операции утверждённого этапа. Отсутствие категории на бирже фиксируется как доказанное исключение. Исследовательский Bitget Zudoku snapshot 2026-12-10: 19 групп, 342 записи / 338 unique method+path, 684 schemas, 386 examples (350 match, 36 contradictions).

Этап 3 закрывает общий контракт и архитектуру, source map, проверку каталога, offline wire preparation, protocol/advanced types и общую модель квот. Реальные engines — этапы 4–5; secure access — 6; adapter-specific source contracts, execution, advanced transports и live safe verification выполняются в утверждённом объёме этапов 7–8. Никакая строка в inventory не даёт разрешения на внешнее подключение.

## 10. Полная инвентаризация API и правила доступности

SPEC не перепечатывает тысячи endpoints и fields: машиночитаемые coverage, REST/WS/RPC/FIX/MCP descriptors и schemas — нормативный операционный реестр целевого объёма каждого адаптера, заполненный до его приёмки. До кодирования конкретного интерфейса изучить актуальные официальные структурированные контракты и changelog: URL/version/method/auth/permissions/scope, request/response/error variants, type/constraints/enum, pagination, weights/windows, precision, demo support, side-effect semantics и recovery/reconnect. Запись coverage содержит operation ID, source, profile, access, status, test coverage, verified_at и причину ограничения.

| Status | Значение |
|---|---|
| `DOCUMENTED` | официально обнаружен/описан кандидат, ещё не реализован как исполняемая операция; не поддержка |
| `READY` | descriptor/hook, schemas, execution и контрактные тесты готовы |
| `LIVE_VERIFIED` | выполнен безопасный фактический запрос/подписка с подтверждённым результатом |
| `ACCESS_REQUIRED` | реализация готова и протестирована offline; live ограничен ключом/account type/whitelist/entitlement, явная причина |
| `NO_DOCUMENTED_API` | продукт существует, официальный программный интерфейс не подтверждён |
| `DEPRECATED` | официально устаревший интерфейс, причина/замена и ссылка |

ACCESS_REQUIRED не заменяет отсутствующие descriptor/test и не закрывает блокирующую внешнюю проверку. DEPRECATED требует official source. Устаревшие/исключённые семейства не регистрировать в runtime coverage; исключение из scope не означает официальную отмену поддержки биржей. Capabilities показывает только реально допустимые операции данного principal, без утечки чужих account refs; полная матрица только администратору. Corpus, offline profiles, executable operations и доступ конкретного production principal учитываются раздельно. Критерий полноты: все действующие документированные операции обязательного объёма Bitget (§9.1–9.6) и Bybit (§9.9) сопоставлены с реализацией и контрактными тестами либо доказанным исключением. Для ограниченных документированных операций внутри обязательного объёма descriptor/hook/tests обязательны даже без entitlement. Ни одного DOCUMENTED в принимаемом обязательном scope. Новые операции после baseline — очередное обновление, дата baseline фиксируется при финальной inventory; diff official catalog при изменениях без переписывания всего SPEC. Не принимать каталог по числу файлов/профилей.

## 11. Доступ, секреты и операции с побочными эффектами

### 11.1. Локальный и удалённый доступ

- По умолчанию только Unix Domain Socket `$XDG_RUNTIME_DIR/quaxis-gateway/gateway.sock`, directory 0700, socket 0600. Для нескольких OS users явно настроенная группа/0660, directory не world-writable. Проверять Linux `SO_PEERCRED`. Удалять stale socket после доказанного отсутствия живого владельца, без symlink.
- Один Unix UID — один OS principal по умолчанию. Для отдельных приложений одного UID с разными правами нужны отдельные credentials; `client_id` не аутентифицирует, не обещать сильную изоляцию процессов с одинаковыми системными правами.
- Remote default off; явный IP/port, TLS 1.2+ (предпочтительно TLS1.3), mTLS с отдельными client certificates; сервер проверяет сертификат и principal mapping, SDK проверяет имя и CA. Никакого открытого HTTP на внешнем интерфейсе. Допустимо VPN/WireGuard, Gateway им не управляет. Публичный сервис только отдельным решением владельца.
- `access.json`: principal → разрешённые operation IDs/groups, account_ref, exchange/profile/environment и effect: read/trade/transfer/withdraw/credential/admin отдельно. По умолчанию только локальные публичные reads/subscriptions владельца по безопасной явно заданной политике, private и writes включаются явно. Deny by default unknown operations даже после reload, admin default local. Никакой автоматической выдачи доступа по wildcard на чтение для новой write operation. ACL до queue, повторно непосредственно до send и перед private output. Revoke закрывает доступ/очереди/subscriptions немедленно; уже отправленная операция может исполниться, отражать журналом.
- Embedded execution не обходит эту модель: вызывающий код не является автоматически авторизованным principal. Без отдельной приёмки embedded mode разрешено использовать только offline catalog/preparation; credentials, limiter, durable journal и ACL остаются ответственностью единого execution owner. При одновременной работе нескольких приложений предпочтителен daemon.

### 11.2. Секреты

`account_ref` отображается на exchange/profile/environment/credential set/известный scope UID/API key. Секреты не в catalog/config examples, Git, CLI args, SDK responses, logs. Отдельный file 0600 или systemd credentials с проверкой владельца и прав; OAuth tokens аналогично. Не использовать env как обязательное долгосрочное хранилище. Rotation управляемая, без изменения прав; после замены private WS reconnect. Для нескольких пользователей отдельные service accounts/instances если необходимо; не делать vault в v1. Не хранить секреты, возвращаемые официальными операциями создания keys, в обычной диагностике/журнале; только выдача авторизованному principal по защищённому соединению. Withdraw/transfer/credential management, если официально есть, поддерживаются как операции, но не права по умолчанию. Gateway не хранит средства и не выполняет финансовые операции по своей инициативе.

### 11.2.1. Иерархия аккаунтов, субаккаунтов и credentials

AccountRegistry отделён от CredentialStore и ACL. Один стабильный внутренний `account_id` на биржевой аккаунт/subaccount, `master_account_id` указывает на parent, `exchange_uid` хранится как подтверждённая внешняя identity, `exchange_id`, environment, account mode и profile/entitlement ограничивают доступ. Один account может иметь много credential sets (read/trade/transfer/admin и OAuth в соответствующих профилях), один principal может иметь доступ к нескольким account IDs. `credential_id` — стабильный локальный псевдоним, `credential_generation` — версия секрета при ротации. Secret values никогда не являются ID, метрикой, pool/cache key или аргументом входящего запроса. `account_ref` отображается на account_id через trusted registry; permission resolver выбирает только явно разрешённый credential set по effect/profile/principal, без повышения прав при отказе. При нескольких кандидатах выбор детерминирован конфигурацией владельца; не подменять ключ на лету при неизвестном результате записи.

Реестры динамические, ограничены настраиваемыми ресурсными пределами, без одного socket на регистрацию ключа. Credential provider загружает/обновляет secrets из защищённой конфигурации, не из catalog. Сессии создаются лениво по фактическому потребителю. Ротация атомарная с запретом новых отправок старой generation, отзыв ACL проверяется перед send и delivery; уже отправленная команда получает journal outcome. Stable deduplication scope не меняется от смены credential generation. Изолировать private requests/responses/queues/order updates/balances, в том числе двух principals на разных субаккаунтах одного master. Main-account admin key не является fallback. Документировать, когда upstream поддерживает отдельный subscription ID нескольких аккаунтов на одной session и каким образом доказана маршрутизация; иначе session-per-auth-context. Отдельная учётная запись ОС/daemon instance нужна только при доказанной необходимости isolation, а не на каждый субаккаунт.

### 11.3. Неоднозначные результаты записей

Read подчиняется обычным retry rules. Для любого side-effect (не только HTTP method) обязательны:

1. `command_id`, уникальный в области principal + exchange + profile + account + environment. То же значение с иным содержимым → COMMAND_CONFLICT. Fingerprint канонического контракта и фактического запроса, без секретов; при official client order ID/idempotency mechanism передавать по документированным правилам.
2. До возможного внешнего dispatch durable intent и атомарное разрешение отправки. Использовать принятую QXSLib Journal/SQLite, transactional durable settings; отдельная серверная БД не нужна, для read-only не требуется. Хранить минимум для дедупликации, статуса, сверки, не полный private payload/секреты. Ошибка журнала блокирует новые writes, но не public reads. При доказанном пробеле Journal (например безопасной очистки terminal records) отдельное совместимое расширение, не второй журнал.
3. Дубликат команды возвращает существующий статус, не новый внешний вызов. Состояния `PENDING`, `CONFIRMED`, `REJECTED`, `UNKNOWN_OUTCOME`, `NOT_SENT` (только доказанное отсутствие передачи). Обрыв после возможной отправки, повреждённый ответ, потеря ACK, crash между send и durable result → UNKNOWN_OUTCOME.
4. Не повторять неоднозначную запись. Если official query/reconcile по client ID доступен, безопасное чтение с лимитами и доказанный статус; иначе UNKNOWN_OUTCOME для внешней сверки. Пустой ответ reconcile не доказательство отказа без документированной семантики.
5. При старте незавершённые intents переходят в безопасное неопределённое состояние, не replay. Повтор локального ID после restart не создаёт вторую команду. Default dedup retention 31 день, не удалять неразрешённые intents; после срока SDK/клиент не вправе автоматически повторять прежнюю команду. Не обещать exactly-once на стороне биржи.

Техническая защита от дублей, не торговый риск-менеджмент. Gateway не определяет прибыльность сделки, размер позиции и когда переводить деньги. Те же правила применяются к REST, WS RPC, FIX, MCP side-effect tools.

## 12. Ошибки, диагностика и эксплуатация

### 12.1. Единые категории ошибок

| Категория | Смысл |
|---|---|
| `INVALID_REQUEST`, `UNSUPPORTED_OPERATION` | ошибочные параметры, неизвестный ID/профиль |
| `ACCESS_DENIED`, `AUTH_REQUIRED`, `AUTH_FAILED` | отказ локальной политики, отсутствующая/просроченная auth, отказ биржи |
| `RATE_LIMITED`, `OVERLOADED` | upstream quota или локальные пределы |
| `DNS_ERROR`, `TLS_ERROR`, `NETWORK_ERROR`, `TIMEOUT` | техническая причина |
| `UPSTREAM_ERROR`, `EXCHANGE_REJECTED` | ошибка upstream/явный отказ |
| `SCHEMA_MISMATCH`, `PROTOCOL_ERROR` | несовместимый формат/нарушение протокола |
| `RESYNC_REQUIRED`, `UNAVAILABLE` | потеря непрерывности/недоступность |
| `UNKNOWN_OUTCOME`, `COMMAND_CONFLICT` | неопределённая запись/конфликт ID |
| `CONFIG_ERROR`, `INTERNAL_ERROR` | локальная неисправность |

Оригинальные HTTP statuses, exchange codes/messages, FIX/MCP errors сохраняются в допустимом объёме. Классификация по официальным таблицам конкретной биржи/метода/profile [B14,B15 и остальные источники]. Unknown code не безопасно retryable, сохранять raw code. Не возвращать stack/keys/signature/данные другого principal. `retryable` отдельно от `delivery_state`; technical error не доказывает безопасность повторной записи. Resource/error metadata безопасны, без неограниченного echo upstream.

### 12.2. Минимальная диагностика

В status/CLI: uptime, версия, catalog revision каждого exchange и общий snapshot, clients, active connections/subscriptions, reconnect/heartbeat, очередь/overflow, age last message, requests/s, error/429 counts, quotas/remaining/capacity leases, latency, auth state без секретов, pending/unknown writes без private payload. Health демона отдельно от upstream/channel; один недоступный поток не глобальный process unhealthy. Offline inspection counts не являются executable capability/readiness. На этапе 3 `ready=false`, `listener_active=false`, `catalog_revision=null` у демона.

Journald: UTC timestamp/severity/exchange/profile/operation_id/request_id/safe connection ID/event/duration/error category/code. Не писать каждый tick или полный response. Повторы агрегировать/ограничивать; debug default off и всё равно редактирует чувствительные данные. QXSLib Metrics/Health при необходимости; не обязательные Prometheus/Grafana/отдельная БД logs, внешний мониторинг опрашивает status.

### 12.3. Запуск и конфигурация

Один systemd unit `quaxis-gateway.service`, первоначально `systemd --user`, без root. При необходимости linger включает администратор. Restart=on-failure, ограниченные restart cycles. SIGTERM: закрыть admission, прекратить расписания, quiesce, закрыть сессии, в пределах shutdown deadline drain/cancel безопасных операций, сохранить неопределённые записи, reverse cleanup транспорта. Не удалять intents и не восстанавливать чужие клиентские подписки без повторного подключения. Не обещать жёсткий join deadline для callback, не соблюдающего cancellation.

Install paths `~/.local/bin/gatewayd`, `~/.local/bin/gatewayctl`, `~/.config/quaxis-gateway/`, `~/.local/share/quaxis-gateway/`, socket через XDG_RUNTIME_DIR; переопределяемые. Config: catalog, allowed exchange/profile list, auth/account aliases, ACL, timeouts, buffer limits, I/O workers, remote listener, logging. Секреты отдельно; sudo не нужен. Системный unit позднее без изменения app API.

README содержит фактически проверяемые команды build/test/install/run/client/reload, не выдуманные targets. Текущая проверка `cmake --preset debug`, `cmake --build --preset debug`, `ctest --preset debug`, полная `python3 scripts/check_gateway.py --phase all --jobs 1`, offline `./build/debug/gatewayd --check-catalog-set exchanges`. Production installation и SDK commands только после реализации; не устанавливать offline foundation как работающий торговый сервис.

## 13. План реализации — без искусственного дробления

Одна production-приёмка Bitget и Bybit. Каждый этап имеет самостоятельный результат и тесты. ROADMAP хранит порядок этапов, [матрица production-приёмки](docs/production-acceptance.md) — фактические доказательства.

| № | Этап | Результат и условие перехода |
|---:|---|---|
| 1 | QXSLib | Принята v0.2.1 (`d25e677`); не переписывать без доказанного пробела |
| 2 | Foundation | Domain/resources/config/lifecycle/runtime; принята базовая регрессия |
| 3 | Multi-Exchange API Catalog | SPEC пяти бирж; trusted registry, immutable atomic catalog, JSON schemas, REST/WS/RPC compiler, общие quota/advanced contracts, official source map, build-tree library boundary; offline conformance и target regression. Принят: 51/51 на целевой Ubuntu |
| 4 | HTTP Execution Engine | Общий dispatcher/auth/time hooks/rate limiter/queues/retries/cancel/RAW; fake upstream и real public safe reads пяти бирж (time/metadata/tickers); не объявлять полное adapter coverage. Принято: 61/61 offline и 15/15 live HTTP |
| 5 | WebSocket Execution Engine | Общий manager, heartbeat, reconnect, fan-out, integrity/gzip, public streams пяти, two-client shared subscription и recovery/backpressure tests. Принято: 73/73 offline, 5/5 live streams + 1 RPC, все subscribe/unsubscribe ACK, shared payload, 6 connections, 0 reconnects, 0 overflow, natural drain |
| 6 | Secure Execution + Client Access | Unix HTTP/WS, remote TLS/mTLS, ACL/secrets, QXSLib Journal/SQLite, reconcile/crash/restart, SDK/CLI; до этого private writes запрещены |
| 7 | Bitget | Полный UTA REST/WS/RPC/SBE/Agent Hub MCP/OAuth, reviewed profiles, all contracts, live safe reads, demo/fake writes, coverage |
| 8 | Bybit | §9.9: review и воспроизводимый REST, безопасные public и signed reads, public JSON WS, доказательства по профилям |
| 9 | Production Acceptance | Bitget и Bybit одновременно, SDK/CLI, systemd, эксплуатация, аварийное восстановление, аудит и реальные измерения; применимые T01–T25 |
| 10 | Дальнейшее расширение | BingX Bot Copy Service, Binance, Gate.io и дополнительные продукты Bybit по отдельным требованиям |

Этапы 4–5 — вертикальная проверка общей архитектуры на пяти реальных интерфейсах, не полные адаптеры. SBE/MCP/FIX engines вводятся при реализации первого документированного потребителя, затем переиспользуются; отдельный движок только при реальном отличии wire protocol. Обзор интерфейсов всех пяти необходим до фиксации общего контракта; endpoint-level review до реализации соответствующего семейства. Не ждать ручного разбора всех endpoint пяти бирж перед первым рабочим public engine. Новый exchange использует статическую регистрацию/каталог/минимальный адаптер; новая простая REST operation не требует изменения ядра/SDK или нового класса.

## 14. Тестирование и критерии приёмки

| ID | Проверка | Критерий |
|---|---|---|
| T01 | Сборка | Чистая C++23 сборка на целевой Ubuntu; Debug, Release, ASan/UBSan, TSan в явно определённом scope; тесты проходят |
| T02 | Каталог | Дубли ID, неверные refs/types, неизвестные auth/hooks, некорректные лимиты и хосты отклоняются |
| T03 | Обновление | Путь/параметры/схема совместимой операции меняются без перекомпиляции в пределах trust; ошибочный reload не ломает старую ревизию |
| T04 | REST public | На Bitget и Bybit проверены реальные server time, market metadata, ticker/candles и другие безопасные чтения целевого объёма; RAW и статусы совпадают с upstream |
| T05 | REST private | Для Bitget и Bybit: независимые test vectors, exact GET/query и POST/body, ошибки времени/прав, same-key account proof; реальные read-only запросы в целевых профилях при наличии отдельных ключей. Отсутствие ключа фиксируется как блокер live |
| T06 | HTTP failure | DNS/TLS/timeout/429/5xx/invalid JSON/HTTP 200 с exchange error корректно классифицированы; нет busy loop |
| T07 | REST reuse | Параллельные идентичные public reads дают один внешний вызов в контролируемом тесте; write requests никогда не coalesce |
| T08 | Quotas | Тестируемые часы и fake exchange подтверждают общие/индивидуальные лимиты, weights, окна, capacity leases, reconnect и WS RPC |
| T09 | WS multiplex | Два независимых клиента на одном ticker получают один внешний subscribe; отписка одного не влияет на второго |
| T10 | WS recovery | Принудительный disconnect, отсутствие pong, failed login/ACK, reconnect и resubscribe; состояние не остаётся LIVE после обрыва |
| T11 | WS integrity | Gap/CRC/ошибки последовательности и поздний subscriber; корректный snapshot/bootstrap или явный RESYNC_REQUIRED |
| T12 | Backpressure | Медленный клиент не блокирует других; queues ограничены, потери обозначены, RSS не растёт без предела |
| T13 | Precision | Decimal strings, большие числа, неизвестные поля, пустые/ошибочные/частичные ответы не повреждаются при RAW-доставке |
| T14 | SBE | Bitget: официальные schemas/binary fixtures, bounds, versions, payload, frame type, unknown templates и реальные public channels. Bybit SBE/MMWS — только после решения по §9.9 |
| T15 | MCP | Bitget: discovery, schema variants, tool errors, public calls, transport/session или stateless lifecycle, OAuth failure/revoke, same-account proof и безопасные private reads при доступе |
| T16 | ACL | Изоляция principal/account/profile, запрет unknown operations, SSRF, отсутствие утечки secrets, ACL reload/revoke |
| T17 | Writes | Дедупликация command ID, disconnect после send, crash/restart, недоступный журнал, explicit reconcile; нет повторной отправки |
| T18 | Demo | Bitget Demo и утверждённые Bybit non-live profiles проверены раздельно; торговые сценарии только fake или явно разрешённые Demo/Testnet |
| T19 | Local/remote | Unix socket ACL, TLS/mTLS, неверный сертификат, закрытый remote default, SDK одинаково выполняет операции через оба транспорта |
| T20 | Service | SIGTERM, restart, отсутствие биржи, повреждённый каталог, restart клиента; восстановление без зависших подписок |
| T21 | Coverage | Все официальные операции обязательного baseline Bitget (§9.1–9.6) и Bybit (§9.9) имеют descriptors/hooks и контрактные тесты; исключения доказаны; нет незакрытых DOCUMENTED |
| T22 | Нагрузка | В одном daemon активны Bitget и Bybit; fake upstream и минимум 10 одновременных локальных клиентов на общей подписке, доказаны fan-out, задержки, CPU/RSS и buffer limits |
| T23 | FIX | Bybit — только если владелец включает конкретный профиль (§9.9): role/profile, auth/logon, framing, heartbeat, sequence/reset/resend/recovery, order report correlation, loss of ACK, fake/demo writes, no unsafe replay. FIX Binance вне текущего среза |
| T24 | Multi-exchange/library | Bitget и Bybit в одном daemon, immutable multi-revision CAS, cross-exchange ID/profile/quotas isolation, отказ частичной загрузки, расширение реестра без изменений generic core. Действующие контракты BingX, Binance и Gate.io проходят регрессию. C++ build-tree consumer и daemon используют один каталог/engine, SDK не содержит secrets |
| T25 | Accounts / connections | Несколько master/subaccounts, разные UID/keys/generations, общие применимые IP/UID/parent budgets, отсутствие privilege fallback, атомарная ротация/revoke и изоляция. Public/compatible private request-scoped pools переиспользуют TCP/TLS; private session reuse только по доказанной identity. |

Для всех зарегистрированных methods/channels проверять success и доступные documented error variants. Реальные examples обезличены, недокументированные поля только явно synthetic failure scenarios. Ключи/whitelist/VIP/Agentic account не предполагаются. Не делать реальный order/transfer/withdraw только ради теста. Production writes отдельно при явном разрешении владельца; отсутствие разрешения граница live verification, не причина имитировать успех. Не ждать недель/месяцев для acceptance. Нагрузочный тест публикует реальные измерения на целевом железе, без вымышленных микросекундных гарантий.

Единая conformance suite для всех adapters с profile-specific fixtures. Сборка с `-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror`, ASan/UBSan и TSan где покрыто принятой QXSLib. Не отключать tests/sanitizers для зелёного отчёта. Этап 3 принят 51/51. Этап 4 принят 61/61 offline, 15/15 реальных HTTP reads. Принятый этап 5: 23 теста в каждом Debug/Release/ASan, 4 TSan, итого 73; real WSS loopback с отказом upgrade, fake transport recovery/fan-out, отдельная BingX regression, gzip limits и separate live probe. На commit 2fc0d38f4d5060ead6c5a8c2e101ea9664e5edcf подтверждены 73/73 offline, 15/15 live HTTP, 5/5 live streams и RPC OK; diagnostic capture на e01f8e0 показал фактический ACK mismatch; r6 исправлен и принят в реальной проверке (6 WS connections, 0 reconnects, 0 overflow, все ACK, natural_drain=true, acceptance_passed=true). Обычная диагностика хранит bounded историю session/profile/generation, стадий, числовых ошибок, ACK/NACK, heartbeat и quota без секретов или raw payload; повторное CONNECTING не стирает предыдущий отказ. Исключительно явный локальный `--probe-ws-bingx exchanges --capture-public-frames` допускает bounded захват до 12 TX/RX записей по 16 KiB только для trusted public/live/no-auth профиля BingX; не активируется в общем probe или daemon, не меняет валидацию и не обрабатывает private data. TSan не покрывает JSON/Config, catalog, HTTP/WS transport и launcher. Полная production приёмка T01–T25 обязательна.

## 15. Официальные источники

Основные источники проверены 2026-12-10–11; точные URL каждого method фиксируются в descriptors/coverage. При противоречии профильная актуальная документация, dated announcements, schemas/examples; отдельно фиксировать неразрешённые расхождения. Ссылки — source map, не утверждение полного endpoint-level review. Документацию проверять перед реализацией каждой операции и обновлением baseline.

**Bitget**

- **[B01]** [Bitget API — Introduction](https://www.bitget.com/docs/): UTA, versions.
- **[B02]** [UTA API catalog](https://www.bitget.com/docs/uta/catalog): REST groups, published operations.
- **[B04]** [Market Data — UTA](https://www.bitget.com/docs/catalog/market/market-data): market endpoints, params, responses, server time.
- **[B05]** [UTA Quick Start](https://www.bitget.com/docs/uta/quick-start): addresses, auth, signing, quotas, WS login/heartbeat.
- **[B07]** [UTA WS Tickers Channel](https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel): requests, ACK/push variants.
- **[B08]** [UTA Demo Trading — WebSocket](https://www.bitget.com/docs/uta/demo-trading/websocket).
- **[B10]** [UTA Best Practices Guide](https://www.bitget.com/docs/uta/best-practices-guide): private channels, snapshot, pagination, trading flow.
- **[B11]** [SBE Introduction](https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro), [April 2026 changelog](https://www.bitget.com/docs/uta/changelog/2026-04), сохранённый официальный XML.
- **[B12]** [Bitget Agent Hub](https://www.bitget.com/docs/uta/agent-hub), [Connect your AI agent](https://www.bitget.com/support/articles/12560603894122): hosted MCP/OAuth/Agentic account/tools.
- **[B13]** [What is GetAgent](https://www.bitget.com/support/articles/12560603830597): продукт, не доказательство inference API.
- **[B14]** [UTA REST error codes](https://www.bitget.com/docs/uta/error-code/restapi).
- **[B15]** [UTA WS error codes](https://www.bitget.com/docs/uta/error-code/websocket).
- **[B16]** [API announcements](https://www.bitget.com/support/sections/360011097932), [UTA changelog](https://www.bitget.com/legacy-docs/uta/changelog).

**Binance**

- **[N01]** [Official catalog](https://developers.binance.com/en/docs/catalog), [Introduction](https://developers.binance.com/en/docs/introduction).
- **[N02]** [Spot REST](https://developers.binance.com/en/docs/products/spot/rest-api), [official Spot API docs repository](https://github.com/binance/binance-spot-api-docs): endpoints/signing/errors/changelog/limits.
- **[N03]** [WebSocket Streams](https://developers.binance.com/en/docs/products/spot/web-socket-streams), [WebSocket API](https://developers.binance.com/en/docs/products/spot/web-socket-api), [WS RPC rate limits and time](https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-api.md).
- **[N04]** [SBE Market Data Streams](https://developers.binance.com/en/docs/products/spot/sbe-market-data-streams).
- **[N05]** [FIX API](https://developers.binance.com/en/docs/products/spot/fix-api): roles, session/logon, transport/framing.

**BingX**

- **[X01]** [Official API Portal](https://developers.bingx.com/api-docs/?view=docs), [OpenAPI](https://developers.bingx.com/openapi.json), [published docs repository](https://github.com/BingX-API/docs), [swap WS](https://bingx-api.github.io/docs/#/swapV2/socket), [listen key](https://bingx-api.github.io/docs/#/swapV2/listen-key.html).
- **[X02]** [Official support article](https://bingx.com/en/support/articles/18616918524175).
- **[X03]** [API AI Skills](https://bingx-api.github.io/api-ai-skills/): supplementary evidence, not replacement for primary reference.

**Bybit**

- **[Y01]** [V5 Intro](https://bybit-exchange.github.io/docs/v5/intro), [Integration Guide](https://bybit-exchange.github.io/docs/v5/guide).
- **[Y02]** [WS connect](https://bybit-exchange.github.io/docs/v5/ws/connect).
- **[Y03]** [Rate Limit](https://bybit-exchange.github.io/docs/v5/rate-limit).
- **[Y04]** [SBE basic info](https://bybit-exchange.github.io/docs/v5/sbe/sbe-basic-info).
- **[Y05]** [V5 changelog](https://bybit-exchange.github.io/docs/changelog/v5).
- **[Y06]** [FIX API guide](https://bybit-exchange.github.io/docs/fix-api/guide).

**Gate.io**

- **[G01]** [API V4](https://www.gate.com/docs/developers/apiv4/en/).
- **[G02]** [Spot WS](https://www.gate.com/docs/developers/apiv4/ws/en/).
- **[G03]** [Futures WS](https://www.gate.com/docs/developers/futures/ws/en/).
- **[G04]** [Agent API](https://www.gate.com/docs/developers/agent/en/).

**Общие спецификации**: [Model Context Protocol](https://modelcontextprotocol.io/) — отдельно подтвердить редакцию и OAuth procedure сервера; 2025-03-26/2025-11-25 и 2026-07-28 имеют различную lifecycle semantics. Общий стандарт не подтверждает поддержку extension конкретным сервером. [FIX Trading Community](https://www.fixtrading.org/) — стандарт и SBE; биржевой dialect/official XML важнее предположений о generic layout.

## 16. Решения, принятые при подготовке ТЗ

- Текущий production-срез: Bitget UTA и Bybit V5 в объёме §9.1–9.6 и §9.9; BingX, Binance и Gate.io сохраняют действующие контракты. RAW вместо обязательной нормализации, HTTP/WS вместо gRPC, JSON descriptors/schemas вместо отдельного C++ клиента на endpoint, один daemon вместо микросервисов.
- Имя QXSGateway, отдельный repo, local defaults, directories, mTLS remote; библиотечно-ориентированная структура с публичными CMake targets сохраняет daemon и будущий SDK. Подключение offline catalog не означает разрешение на embedded network execution. Возможное дальнейшее выделение embedded mode — решение владельца, не повод переписывать принятое ядро или создавать QXSProviders сейчас.
- QXSLib v0.2.0 сохранена без изменений. SQLite только technical journal для разрешённых writes; публичные/readonly не требуют БД. Не создавать второй journal и универсальный DSL.
- Zudoku snapshot 2026-12-10: 19 groups, 342 records/338 unique method+path, 684 structural schemas, 386 examples (350 matching, 36 conflicting). Это evidence, не semantic review или исполнение. Full endpoint review, SBE/MCP/FIX execution, authorized tests и сравнительные измерения зависимостей остаются обязательными на этапах engines/adapters/acceptance.
- Историческая приёмка: этап 3 — 51/51, этап 4 — 61/61 и 15/15 live HTTP. Этап 5 — WS snapshot manager, bounded gzip, shared quota, recovery/fan-out и public RPC; 73/73 offline, 15/15 HTTP, 5/5 streams и RPC OK. У BingX depth5@500ms на e01f8e0 воспроизводился `SCHEMA_MISMATCH` из-за пустого `dataType` в успешном subscribe ACK. После исправления на 2fc0d38 подтверждены live snapshot и unsubscribe ACK; пять потоков прошли без reconnect. Причина первоначального CONNECTING timeout до появления capture ретроспективно не доказана. Текущий состав каталога и наблюдения перечислены в [README.md](README.md) и отчётах адаптеров. `executable_operations=0`, `activated=false` в offline inspection; explicit probes разрешены отдельно. Production scope остаётся T01–T25.
- Компактная реализация: новые dependency/abstraction/service только при конкретной подтверждённой необходимости. Технические решения проверяются на реальных контрактах и тестах, а не на предположениях. При изменении требований обновлять SPEC/ROADMAP/README/code/tests согласованно, не оставлять противоречивые версии нормативного документа.
