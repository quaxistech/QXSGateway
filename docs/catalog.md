# Этап 4 — API Catalog: реализованный контур и незакрытое покрытие

База Gateway: `e082b33cda47a15341e99a9591d3e7022118e70f` (этап 3, 18/18
тестов на целевой Ubuntu). QXSLib: `v0.1.0`,
`1f0703d459774571bc2e94d3539dd73ed07e4f70`, без изменений. Целевая область SPEC v1.2: современные интерфейсы UTA, актуальный SBE и hosted MCP.
Эта поставка **не завершает этап 4 и не является релизом адаптера Bitget**.

## Что реализовано

- `gateway_catalog`: загрузка declared JSON manifest, профилей, REST
  descriptors, схем, coverage и части таблиц ошибок, fail-closed.
- `Schemas`: ограниченный профиль JSON Schema 2020-12 с проверкой
  всех документов и локальных refs до публикации ревизии.
- `Revision`: неизменяемый snapshot, индекс operation IDs, profiles,
  coverage и error rules; проверка params и response variant.
- `Store`: atomic shared_ptr, загрузка кандидата отдельно от publication,
  CAS и сохранение старой ревизии при ошибке. Проверяет часть стабильных
  свойств operation identity, но не доказывает совместимость бизнес-семантики.
- `gatewayd --check-catalog exchanges/bitget`: offline validation.
  Проверка не открывает сеть, не активирует каталог, не означает готовность API.

## Проверенный инвентарь UTA (2026-12-10)

В 19 группах из Zudoku извлечены 342 записи / 338 уникальных method+path.
Опубликованный счётчик 308 — не denominator для окончательной метрики coverage.
Две пары alias совпадают; две пары Reality Order требуют разрешения конфликтов.
`inventory.json` и `research/contracts/` — неисполняемый источник для review.
Полный структурный аудит: 684 схемы, 386 примеров, 36 несоответствий источника.

Источники: [UTA API catalog](https://www.bitget.com/docs/uta/catalog),
[UTA Quick Start](https://www.bitget.com/docs/uta/quick-start),
[Market Data](https://www.bitget.com/docs/catalog/market/market-data),
[REST errors](https://www.bitget.com/docs/uta/error-code/restapi),
[SBE](https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro),
[Agent Hub](https://www.bitget.com/docs/uta/agent-hub).

Для обычного origin документировано 8000 REST requests/IP/min; UTA также
указывает совместный REST/WS quota. `bitget.common-ip` — общий локальный
scope будущего coordinator. Он ещё не реализован; точная семантика квот
сверяется до исполнения. VIP/Lo-La требуют подтверждённого доступа.

Документированные кандидаты (без реального исполнения):

| ID | Method / path | Лимит IP |
|---|---|---|
| bitget.uta.market.time | GET /api/v3/market/time | 20/s |
| bitget.uta.market.rpi-symbols | GET /api/v3/market/rpi-symbols | 10/s |
| bitget.uta.market.tickers | GET /api/v3/market/tickers | 20/s |

UTA time возвращает миллисекундный и микросекундный timestamps строками.
Tickers request требует category, symbol необязателен. Поля ответа ticker зависят от продукта; документ не гарантирует
наличие всех полей, а пример spot содержит `platformTurnover24h`, хотя поле
описано как rToken-only. Не запрещаем наличие этого поля для spot и не
превращаем один пример в требование наличия каждого поля. Дополнительные
варианты ответа и обязательность полей остаются неподтверждёнными.
Общий REST error envelope в данной поставке — предварительный минимум
`code` (не `00000`) + `msg`, не доказательство формата всех ошибок.
Таблица errors частичная и не доказывает факт исполнения. В частности,
дублирование clientOid нельзя считать локальным конфликтом fingerprint.
Все три UTA операции — DOCUMENTED, executable=0, READY=0, LIVE_VERIFIED=0.
Все examples синтетические и не являются live responses.

WS/SBE/MCP: официальные точки входа подтверждены. SBE docs описывают
Depth50, BBO и Trade; Agent Hub документирует hosted `https://agent.bitget.com/mcp`.
В данной ревизии их нет в executable descriptors. Точные схемы,
подписки, ACK, login, heartbeats, reconnect, OAuth, tool permissions и
полный inventory требуют endpoint-level аудита. GetAgent не приравниваем
к Agent Hub, отдельный inference API не утверждаем. Никаких внешних
торговых вызовов и подключений к аккаунтам в этом этапе.

## Формат manifest и проверка безопасности

`manifest.json` перечисляет `schema_version`, `revision`, `exchange`,
`profiles`, `schemas` (имена файлов в schemas/), `operations` (относительные
JSON-файлы массивов), `coverage`, `errors`. Все перечисленные файлы
должны успешно читаться и парситься целиком. Другие файлы, например examples
и inventory, не являются исполняемыми. Относительные пути без traversal,
symlink в declared tree запрещены, общий объём 64 MiB, файл 2 MiB, не более
8192 declared files, 4096 операций и схем, 128 профилей. Это локальные
ресурсные потолки; не лимиты биржи и не гарантия RSS.

Каталог читается из доверенного неизменяемого дерева. Запрещены symlinks
в declared paths, но проверки std::filesystem не создают sandbox для
злоумышленника с правом конкурентно изменять это дерево. В deployment
нужен независимый immutable release directory, защищённый от записи
неавторизованным субъектом. Не редактировать активный каталог in-place.

`Trust` — отдельная политика приложения: exchange, явные REST profiles
(точные HTTPS origin, path-prefix, environment), известные signed-auth
identifiers и официальные URL-prefixes документации. Bitget policy
разрешает только `uta-v3`, `https://api.bitget.com`, `/api/v3/`, live;
Другие профили, включая ещё не реализованный demo, не могут быть активированы изменением JSON.
Signed auth пока запрещён. Legacy-страницы UTA допускаются как evidence,
но не как основание для произвольного расширения сетевой политики. Проверка строки
origin не заменяет DNS/IP/TLS/peer policy. `path` — только буквальные
безопасные сегменты; query, fragment, URI escapes, dot segments и URL
отклоняются. Клиент не может выбрать origin. `source` — evidence URL,
не сетевой endpoint. Никакой загрузки схем по URL.

Текущая версия понимает REST с буквальным path, query/body mappings и
`pagination=none`; другое отклоняется. `parameters` связывает каждое имя
с query или body, входная схема — закрытый object с совпадающими именами
properties. Неизвестные поля отклоняются. GET/HEAD/OPTIONS не принимают
body и побочные эффекты в этом профиле. Права и effect отдельно. Публичный
доступ не допускает writes и приватных permissions. Cache разрешим только
явным public GET read, по умолчанию отсутствует. `safe_read` retry только
GET/HEAD read и не является разрешением на повтор транспорта. Rate limits
проверяются по scope, positive count/window/weight, согласованности группы;
metadata ещё не исполняется. Повторный method/path в одном профиле запрещён, даже под новым ID. `timeout_ms` и `cache_ttl_ms` необязательны;
если отсутствуют, не выводим биржевые defaults из догадок. При будущем
исполнении верхняя граница timeout определяется также Gateway Limits.

Coverage должен соответствовать descriptors. Сейчас допускаются
DOCUMENTED для имеющихся операций и отдельные исключения DEPRECATED /
NO_DOCUMENTED_API без descriptor. READY / LIVE_VERIFIED / ACCESS_REQUIRED
не принимаются в этом незавершённом профиле: для их поддержки требуются
проверенные механизмы выполнения, capabilities и access evidence.
Пока эти состояния не обеспечены, каталог не должен быть dispatchable.

## Выбор JSON Schema

Изучены Valijson (Draft 7), nlohmann-json-schema-validator (Draft 7),
Blaze (в т.ч. 2020-12), jsoncons (в т.ч. 2020-12):
https://github.com/tristanpenman/valijson,
https://github.com/pboettch/json-schema-validator,
https://github.com/sourcemeta/blaze,
https://github.com/danielaparker/jsoncons.
Полноценные валидаторы предпочтительны при необходимости расширения
семантики; ни один не принят в качестве новой зависимости без отдельной
сборки и проверки precision/ресурсных лимитов. В текущем коде реализован
закрытый профиль 2020-12 поверх принятого Boost.JSON/QXSLib, а не новый DSL
и не заявление о полной совместимости с Draft 2020-12. Перед полным
baseline нужно пересмотреть выбор по реально требуемым keywords и
официальным schemas, не раздувая собственный универсальный движок.

Поддерживаются boolean schemas; `$schema` на root, `$ref` к другому
именованному локальному root schema из manifest (без fragments и cycles),
`title`, `description`, `type` (в т.ч. union), `properties`, `required`,
`additionalProperties`, `items`, `prefixItems`, `allOf`, `anyOf`, `oneOf`,
`not`, `enum`, `const`, `minimum`, `maximum`, `exclusiveMinimum`,
`exclusiveMaximum`, `minLength`, `maxLength`, `minItems`, `maxItems`,
`minProperties`, `maxProperties`. Enum/const только null/bool/string/целые.
Числовые bounds только представимые int64/uint64. Строгий QXSLib parser
отклоняет дубли имён и ограничивает JSON. Поддерживаемая глубина schema
traversal 64, работа 250000 условных единиц; max 128 branches и 256 enum
values. String length — Unicode code points для уже проверенного UTF-8.
Неизвестный keyword, `$id`, `$defs`, remote refs, regex/pattern, `format`,
`multipleOf`, `if/then/else`, object/array const и прочая неподдерживаемая
семантика отклоняются при загрузке, а не игнорируются. Это ограничения
профиля, а не ограничения стандартного JSON Schema.

### Числовая точность

`type:number` проверяет только класс JSON value; никаких сравнений через
double. В Boost.JSON дробные лексемы, exponent и слишком большие integers
могут стать double. Если требуется exact integer или numeric comparison,
возвращаем `indeterminate`, а не `valid`. `1.0` математически integer в
стандарте JSON Schema, но в этом профиле мы не доказываем точность без
исходной лексемы. Числовой DOM не используется для подписи и отправки
финансовых параметров. RAW не пересериализуется. Неизвестные дополнительные
поля response сохраняются исходными байтами (будущим исполнителем).
В частности, официальный UTA orderbook example содержит дробные JSON
numbers, а не только strings. Для точных numeric constraints дальнейшая
реализация обязана сохранить и валидировать исходные лексемы либо
использовать проверенный точный JSON/Schema подход. Это незакрытый gap.

Результат `Verdict`: valid / invalid / indeterminate / resource_limit.
Только valid допускает продолжение проверки; сам по себе не даёт ACL
или права dispatch. Schema compiler и validator не проверяют смысл
биржевой операции, права аккаунта или целостность upstream WS.

## Владение, revision и reload

`Revision::Ptr` — shared_ptr<const Revision>. Borrowed pointer из find()
действителен пока живёт соответствующий snapshot. Store имеет
atomic<shared_ptr<const Revision>>; lock-free не обещается. `reload`
сначала загружает и проверяет новый кандидат в отдельной памяти, затем
compare_exchange_strong. Если в это время другой reload уже заменил
snapshot, возвращается concurrent_reload. Никаких частично изменённых
структур у читателя. Одинаковый revision ID не переиспользуется для
непосредственного обновления. Проверяется сохранение exchange, profile,
environment, kind, access, effect, method, auth и permissions для
совпадающих operation IDs. Смысл схемы и совместимость между исторически
удалёнными/повторно добавленными IDs этим не доказываются; до production
нужны review/contract tests и соответствующий baseline. Явный откат к
предыдущей ревизии разрешён при совместимости, но не управляет ACL и secrets.

Store сейчас используется в интеграционных unit tests, а daemon только
проверяет candidate через `--check-catalog`. Административный endpoint и
применение к in-flight/WS/ACL будут связаны с сервером и исполнителем,
не имитируются в текущем launcher. Readiness остаётся false.

## Проверка на целевой Ubuntu

```bash
cd /home/quaxis/Development/repos/quaxistech/QXSGateway
python3 scripts/check_gateway.py --phase all --jobs 1
./build/debug/gatewayd --check-catalog exchanges/bitget
```

Единая проверяемая матрица: 9/9 Debug, Release и ASan+UBSan, 3/3 TSan,
всего 30. Старые 18 относятся к принятому коммиту этапа 3. TSan scope
по-прежнему исключает JSON-dependent модули, включая catalog, не является
доказательством отсутствия races в Store. Concurrency snapshot проверяется
в трёх остальных профилях. Логи `build/gateway-checks/`.

## Незакрытый этап 4

Нужна полная семантическая endpoint-level проверка 338 уникальных UTA путей,
сверка официального changelog и текущего REST/WS/SBE/MCP baseline;
официальные WS/RPC/SBE/MCP descriptors, все response variants, схемы,
проверяемые refs, точные numeric constraints, pagination и hooks,
сопоставление error codes по профилям, coverage audit и дополнительные
тесты. Списка group counters и трёх runtime-кандидатов недостаточно для
закрытия T02/T03/T21 или перехода к полноценному исполнению Bitget.
Не объявляем новый релиз или production readiness.
