# Bitget UTA — источники, контракты и границы

Дата сверки: 2026-12-16. Нормативный scope — [SPEC.md](../SPEC.md).
Реализация этапа 7 продолжается. Ниже собраны проверенные сведения о
REST, WebSocket, SBE, Demo и hosted Agent Hub. Исторические пошаговые
отчёты удалены; их данные подтверждаются исходным корпусом, review-файлами
и тестами.

## Исходный корпус

`exchanges/bitget/research/contracts/` содержит неизменённые
структурированные записи 19 групп Zudoku, manifest, результат независимой
структурной проверки, информацию о четырёх alias-парах, отдельные
подтверждённые правила и дополнительные UTA evidence. Исходная числовая
лексема в JSON сохранена. Старый интерфейс сайта `/legacy-docs/uta/`
используется только для V3 evidence; несовпадающий POST sub-deposit-records
требует отдельной проверки. Пустой кандидат `GET /api/v3/market/instruments.`
не является endpoint.

- 342 записи / 338 уникальных method+path; 684 структурные схемы.
- 350 положительных и 36 отрицательных структурных примеров. Отрицательные
  примеры — известные противоречия схем и примеров документации, а не дефекты
  валидатора. Не ослаблять проверку, чтобы они стали valid.
- В OpenAPI всех записей security не задана; HTTP variants ограничены 200.
  Это не доказывает публичность, отсутствие ошибок или разрешение исполнения.
- 35 UTA/Agent Hub документов; 87 сохранённых JSON-примеров WS в аудите.
  Извлечение не является полной проверкой перечня каналов или MCP tools.
- Актуальный XML: `exchanges/bitget/schemas/sbe/bitget-v5.xml` (schemaId 1,
  version 5, little endian; templates 1001/1002/1003, root 40/64/16 bytes).
  Сохранён текущий бинарный пример Depth50. Старые BBO и Trade samples не
  используются: опубликованные версии 2/4 и значения противоречат текущему XML.
  В protocol-audit записаны только причины исключения, без старых frame bytes.
- Hosted MCP: `https://agent.bitget.com/mcp`. Реальный `tools/list` подтвердил
  MCP `2025-11-25` и инструменты `search`, `read`, `write`.

Единственное изменение REST-источника относительно принятого r24: новый
список типов и подтипов объявлений `GET /api/v3/public/annoucements`.
Типы `trading_competitions_promotions`, `institutional_services` и `fiat`
проверены через `gatewayctl call` по Unix socket. Подтип описывает ответ
и не является параметром запроса. XML, опубликованный в
[SBE Introduction](https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro),
совпал с локальным после XML-каноникализации: schema ID 1, version 5,
templates 1001, 1002, 1003.

## REST: каталог и runtime

`python3 scripts/compile_bitget_rest.py` проверяет 351 REST-дескриптор
(337 live UTA V3 и 14 Demo). `/api/v3/account/switch` исключён как переход
на Classic. У 350 есть runtime-привязка; публичное чтение
`custom-collateral-coins` остаётся заблокированным: фактический запрос без
ключа вернул HTTP 400 / `40006 Invalid ACCESS_KEY`, поэтому операция
исключена из service allowlist и success probes. `coverage.json` фиксирует
52 `LIVE_VERIFIED`, 3 `ACCESS_REQUIRED` и 296 `DOCUMENTED`. Для `account.info`,
`account.assets` и `account.funding-assets` проверены подписанные запросы и
привязка ключа к UID на тестовом upstream. Для live-проверки нужен UTA-ключ.
Review-файлы содержат source_url, hashes, параметры, квоты, схемы и примеры.
Revision каталога — `bitget-2026-12-15-r24`.

### Публичные чтения и wire-правила

Общий HTTP engine, QXSLib Multi pool, per-operation + aggregate quota, ACL,
resource admission, RAW и lifecycle не дублируются. Локальная allowlist
явно расширена только на проверяемые public GET. Отсутствие `security` в
OpenAPI само по себе не является доказательством публичности; UID permission
исключены. Параметры передаются в исходном порядке descriptor, типы строк
и регистр значений сохранены. Default не подставляется локально. Unknown
fields входа отклоняются, неизвестные дополнительные поля ответа и исходные
RAW остаются. Для `current-fund-rate` требуется хотя бы category или symbol.
`COIN-FUTURES` в risk reserve требует marginCoin. `GROUP_C` не поддерживается
для SPOT fee-group. `annoucements` сохраняет написание официального REST path;
language не сужается до двух значений, потому что reference явно описывает
fallback на английский. Числовые строки проверяются точным uint64 parsing
(`from_chars`), включая overflow.

Локально блокируется limit=0/cursor=0; максимумы 10/100/1000 по
соответствующему reference, numbered cursor <=100. Если одновременно переданы
startTime/endTime, их порядок проверяется; history candles не более 90 суток.
Для `futures-account-long-short` и `futures-position-long-short` значение
`period=1d` запрещено локально, поскольку upstream возвращает
`40034 Parameter 1d does not exist`; `5m` сохранён, fallback не выполняется.
`futures-long-short` использует `1Dutc` вместо `1d`. Динамические правила RWA
инструментов не угадываются по суффиксу symbol; документированные fallback
и интервал для Reality сохранены как evidence, upstream остаётся авторитетом.
В исходной current funding rate schema два dividend поля объявлены string,
но официальный пример содержит null. Runtime принимает string/null только для
этих двух полей; исходное противоречие сохранено, audit не ослаблен.
Candles: семь string lexemes. Orderbook: две numeric positions; RPI: три.
Валидация проверяет тип/ширину, никакой финансовой арифметики по double DOM;
потребитель получает точный RAW. Объектные поля, обязательность которых не
подтверждена, не становятся required по одному example. Для стакана `a`, `b`,
`ts` требуются для корректного depth envelope; пустые массивы допустимы.
`AAPLXRPUSDT` сохраняется в исходном success fixture cash-dividend-records;
request/probe использует `AAPLUSDT` из официального dividend notice.

`Trust::request_check` — неизменяемый статический veto-hook после JSON Schema
validation, не callback из JSON/клиента. `Revision` удерживает его в snapshot;
смена callback при reload несовместима. Bitget hook проверяет только известные
UTA V3 GET paths. Никакого изменения credentials, side effects или HTTP
transport. `PaginationMode` сохраняется в Operation/PreparedHttp; page и
time_range — классификация документированной ручной модели (SDK/клиент
определяет цикл). `cursor` извлекается из `data.cursor`; отсутствие/неверный
тип — malformed, пустая строка — терминальный cursor. `last_item_cursor`
извлекает `annId` последнего элемента `data`; пустой массив — терминальный,
непустой массив без корректного ID — malformed. `min_item_cursor` выбирает
минимальный десятичный orderId всех записей без uint64/double overflow.
`has_more_path` учитывает явный boolean: false — конец даже с непустым cursor,
true с пустым/отсутствующим cursor — malformed. Токен не изменяется и ограничен
существующим размером. Скрытая автоматическая пагинация, дедупликация или
обход ограничения истории не выполняются. Для numbered pages API не
документирует next token; клиент явно задаёт номер в пределах 100.

`python3 -B scripts/bitget_public_diagnostics.py --output <новый каталог>`
собирает фиксированные публичные GET без credentials, cookies, redirect,
proxy из окружения и без записи в exchange. TLS проверяется. Максимум 2 MiB
на ответ. В report.json — UTC, HTTP/code, SHA-256 исходных bytes и JSON Pointer
нарушений схемы. Сбор evidence не считается acceptance и не присылает ключи,
access.json или приватные ответы.

### Приватные чтения, подпись и identity

Формат защищённого credential file, LF, размер <= 16384, права 0600:

```text
QXG-BITGET-REST-1
HMAC-SHA256
<API key>
<API passphrase>
<API secret>
```

Для RSA вторая строка RSA-SHA256, после четвёртой — unencrypted RSA PEM
PKCS#8 или traditional. Это отдельный формат secret store, не параметры SDK.
Не записывать ключи в репозиторий или команды shell history. Тестовые ключи
в `tests/unit/fixtures/bitget` синтетические и непригодны для биржи.
Поддержка demo/новых алгоритмов не подразумевается.

Используются QXSLib HMAC-SHA256 и RSA PKCS#1 v1.5 SHA-256; Base64 standard
padded. Preimage: timestamp (ms) + method + path + при непустом query `?` +
exact encoded query. Ключи query сортируются по ASCII, значения не
перекодируются. Именно эти байты отправляются через существующий Transport.
Заголовки ACCESS-KEY, ACCESS-PASSPHRASE, ACCESS-TIMESTAMP, ACCESS-SIGN.
Для GET без body не добавляется выдуманный JSON body. Проверяется live origin
и private read identity. Временная неопределённость не больше 2s, sample age
не больше 30s — локальная политика, не утверждение о биржевых лимитах.
ClockRefresh использует текущий public time.

Local policy объявляет реальный `uid`, master account и subaccount. Для
каждого разрешённого GET требуется ACL `effect: read`, конкретный account_ref,
credential. Для того же account_ref и того же credential нужен отдельный
read-grant `bitget.uta.account.info` (без делегирования более сильному ключу).
Перед первым вызовом выполняется signed GET `/api/v3/account/info` через тот
же transport, limiter и clock. Сверяем `data.userId`, `parentId`, `permType`
и `permissions`. Для master parentId пуст, для sub — реальный UID master.
`uta_mgt` / `uta_trade` требуются согласно endpoint. `signed-key` — локальное
имя требования самого account.info, не биржевая permission. Unknown shape,
неверный UID/master или отсутствие разрешения блокируют downstream request.
Ошибка самого proof не возвращает клиенту его RAW. Явный info проверяется
каждый раз. Успешные claims кешируются на 30s по (account, credential,
generation), без содержимого ответа/секретов. Кеш ограничен 8192 entries,
очищается при policy publication. ACL и binding проверяются под shared lock
до сетевого admission и при завершении. Нет объединения concurrent proof
requests: они расходуют реальную общую/UID квоту; локальный лимитер защищает.
Remote permission change может не отразиться в локальном кеше до TTL; биржа
продолжает проверять права каждого запроса. Для live используй read-only key.

Для приватных history применяются документированные string limit, ordering
start/end, ограничение 30d для рассмотренных запросов, cursor там, где он
описан. Дробные финансовые значения не вычисляются в double; RAW остаётся
первичным. Варианты/условия без достаточного доказательства не считаются
полным endpoint review. Динамические retention и доступ к историческим
данным зависят от API. Квота UID не разделяется между несколькими ключами.

Для Bitget базовое доказательство private identity — подписанное
`account.info` тем же ключом. Credential mutations требуют local admin и
отдельного `credential` grant. Межаккаунтные операции дополнительно проверяют
master/subaccount и область цели (`target_uids`, `target_key_hashes`,
адрес назначения вывода по применимости). Tax использует отдельный
`tax_only` credential; возможность `account.info` с реальным tax-only ключом
ещё не подтверждена. Точный специализированный entitlement проверяет биржа.

### Торговые команды

Торговый WS RPC: `place-order`, `cancel-order`, `modify-order`, `batch-place`,
`batch-cancel`, `batch-modify`, ID `bitget.uta.ws.trade.<topic>`.
Доверенные контракты используют общий приватный WS scheduler, UID proof,
REST validators и rate limiter. Общая область durable `command_id` для
REST/WS предотвращает повторный dispatch при смене транспорта; конфликт
идентификатора возвращает `COMMAND_CONFLICT`. Коррелированный ACK не считается
доказательством выполнения сделки. Для четырёх операций place/cancel (включая
batch) используется независимое чтение состояния; modify/batch-modify требуют
внешней сверки. Повторная отправка неизвестного исхода запрещена. Тесты —
реальный SQLite journal и общий WS engine, синтетическая сеть. Live-проверки
не выполняют финансовые операции.

### Demo

Отдельные ID `bitget.uta.demo.*`, REST `uta-v3-demo`, WS
`uta-ws-public-demo`/`uta-ws-private-demo`, окружение `demo`. REST: фиксированный
`paptrading: 1`; WS: `wss://wspap.bitget.com/v3/ws/public` и `/private`.
Credential file начинается с `QXG-BITGET-DEMO-REST-1`. Профиль аккаунта
`uta-v3-demo`, `additional_profiles` включает `uta-ws-private-demo` по
необходимости. Доказательство UID и автоматическая сверка требуют грантов
`bitget.uta.demo.account.info` и `bitget.uta.demo.trade.order-info`.
14 REST, 8 public WS, 7 private WS, 6 RPC; отдельные бюджеты, часы,
авторизация и журнальная область, без переключения между окружениями.
Торговые сценарии проверяются на синтетическом upstream.
Без ключа `GET /api/v3/market/time` с `paptrading: 1` вернул HTTP 404
и код `40404`. Gateway использует этот маршрут для обновления часов Demo
перед подписью; в offline-тестах часы заданы заранее. Demo REST и private WS
нуждаются в подтверждённом источнике времени и проверке с Demo-ключом.

### Каналы WS и RPC

В live-каталоге 24 потока: 21 JSON topic — `ticker`, `books`, `books1`, `books5`, `books50`,
`rpi-books`, `rpi-books1`, `rpi-books5`, `rpi-books50`, `kline`,
`publicTrade`, `funding-rate`, `instruments`, `liquidation`, `margin-coins`,
`margin-loan`, `open-interest-limit`, `position-tier`, `reality-fills`,
`reality-orderbook`, `reality-orderbook-segmented`; SBE: `books50`, `books1`
(BBO), `publicTrade`. Demo содержит 8 публичных JSON-потоков.
У трёх Reality-каналов публичные данные, но по официальным контрактам
подписке нужны API-ключ и whitelist. Анонимный запрос вернул `30004`;
эти каналы нельзя считать доступными без авторизации.
Для RPI нужен символ из `GET /api/v3/market/rpi-symbols`: `ETHUSDT` для
`usdt-futures` проверен во всех четырёх каналах, а `BTCUSDT` вернул `30001`.
В live push `open-interest-limit` принимает `singleNotionalValue` наряду с
`notionalValue` из примера. В `margin-coins` и `margin-loan` ACK содержит
`arg.coin`, а live push указывает монету в строках `data`. Для такой
подписки Gateway передаёт исходный кадр только когда все строки относятся
к запрошенной монете. У `position-tier` подтверждены оба ACK, но документированный
первый snapshot не наблюдался. У `instruments` и `liquidation` ACK
подтверждены отдельно от появления событий.
Private (14 live/demo): `account`, `position`, `order`, `fill`, `fast-fill`,
`strategy-order`, `adl-notification`; `instType: "UTA"`, login ACK обязателен
до подписки. Trading RPC (12 live/demo): `place-order`, `cancel-order`,
`modify-order`, `batch-place`, `batch-cancel`, `batch-modify`.
Официальные страницы private-каналов и RPC перечисляют ровно эти наборы.
Не смешивать public/private/SBE профили и не переносить их квоты.

### SBE и coin-margined символы

SBE XML официально совпал с локальным. Бинарные кадры декодируются теми же
routing-правилами, что и JSON: instrument_type входит в routing, символ
проверяется по формату категории. `GET /api/v3/market/instruments` публикует
coin-margined инструменты с суффиксом `_CM` (например `BTCUSD_CM`). Этот
суффикс допустим только для `coin-futures`; для spot/usdt-futures он
отклоняется. На wire символ передаётся без изменений как в JSON, так и в SBE.
Название `Depth50` не ограничивает размер группы изменений: наблюдались
live-дельты с 51–70 изменениями на сторону. Декодер проверяет `count` по
оставшимся байтам кадра. Для `BTCUSD_CM` через Unix IPC подтверждены ACK
подписки и бинарные данные на `books50`, `books1` и `publicTrade`.

## Agent Hub: discovery, OAuth и допуск действий

Источники: [Agent Hub](https://www.bitget.com/docs/uta/agent-hub),
[protected resource metadata](https://agent.bitget.com/.well-known/oauth-protected-resource/mcp),
[authorization server metadata](https://agent.bitget.com/.well-known/oauth-authorization-server/oauth)
и сохранённые результаты `tools/list` и `search`. `scripts/bitget_agent_inventory.py
--resume-archive PATH --output DIR` использует архивные ответы. Сверка 210
архивных и 7 новых поисков нашла записи о входных параметрах всех 227
действий, объявленных в 13 группах. Это отдельная проверка от полноты
схем ответов и ACL (`coverage_proven=false`).

В [ai/tools.json](../exchanges/bitget/ai/tools.json) проверены `search`
и четыре публичных `read` selector: `get-rpi-symbols`, `getOpenInterest`,
`getTickers`, `getOrderbook`. Generic write selector запрещён. Развёртывание:
скопировать этот файл как `mcp-tools.json` рядом с защищённым `access.json`
(режим `0600`) и указать отдельный `effect: read` grant для каждого нужного
operation ID. В `params` входящего `/v1/call` передаются `name` и `params`
данного MCP действия. Runtime проверяет опубликованный descriptor, аргументы,
ACL и срок запроса. Для четырёх `read` также проверяются значение selector и
схема `structuredContent`. Для `search` проверяется локальная схема
`structuredContent` по сохранённым вариантам discovery: список групп либо
результаты запроса. Сервер не публикует `outputSchema` для `search`.
`success:false` классифицируется как `exchange_rejected`. Несовпадение схемы возвращает
`schema_mismatch` вместе с RAW. `raw_json` — исходный коррелированный JSON-RPC envelope,
включая ошибки и неизвестные поля. Четыре публичных `read` прошли через
штатные `gatewayd` и `gatewayctl`; смена selector и `limit=1001` отклонены
локально. OAuth metadata сохранена в
`research/bitget-agent-hub/authorization-server-metadata.json`.

```bash
python3 scripts/bitget_agent_oauth.py metadata --issuer https://agent.bitget.com/oauth
```

Этот запрос подтверждает `authorization_code` с PKCE S256, public client,
advertised scope `code`, callback `iss`, refresh, registration и revoke.
Issuer и token endpoint — `agent.bitget.com/oauth`. Причина прежнего exit 1:
URL браузерного согласия официально расположен на
`https://www.bitget.com/account/center/agent-subaccount-oauth`. Операторский
скрипт разрешает этот точный consent URL; HTTP-вызовы с credentials по
умолчанию остаются на `agent.bitget.com`. Live login/refresh/revoke требуют
отдельного интерактивного согласия владельца и защищённого локального
credential bundle. Нативный daemon не запускает браузер, не получает секрет
из аргумента IPC и не принимает URL от приложения. Скрипт реализует
RFC 9728/8414 discovery, state, loopback callback, зарегистрированный public
client либо явно разрешённую DCR, token exchange, refresh с ротацией и revoke;
TLS проверяется, redirects запрещены, bundle пишется атомарно с файлом 0600.
Токены не выводятся.

Исполняемые private MCP read/write, процесс preview/confirmation,
reconciliation по `clientOid` и подтверждённая привязка Agentic UID
остаются открытыми.

## VIP Line, Lo-La и Institutional

Официальные домены опубликованы в
[UTA Quick Start](https://www.bitget.com/docs/uta/quick-start#vip-line-domain-name);
REST использует `/api/v3/`, WebSocket — указанные хосты и пути:

| Профиль UTA | REST (HTTPS) | Public (`/v3/ws/public`) и SBE (`/v3/ws/public/sbe`) | Private (`/v3/ws/private`) |
|---|---|---|---|
| VIP Line | `vip-api.bitget.com` | `vip-ws.bitget.com` | `vip-ws.bitget.com` |
| Lo-La High-Speed | `vip-api-uta-a.bitget.com` | `vip-ws-uta-pub-a.bitget.com` | `vip-ws-uta-pri-a.bitget.com` |
| Lo-La High-Availability | `vip-api-uta.bitget.com` | `vip-ws-uta.bitget.com` | `vip-ws-uta.bitget.com` |

Bitget указывает явную замену домена после получения доступа через BD/RM.
Для runtime остаются открытыми проверка операций и квот, отдельные привязки
хостов и ACL. Entitlement и credentials для live-проверок не предоставлены.

## Проверки

- `gateway.source_contracts` компилирует все 684 структурные схемы и сравнивает
  386 verdicts с зафиксированным независимым reference audit.
- `gateway.source_inventory` проверяет согласованность групп, alias, примеров,
  современных профилей и XML.
- `gateway.bitget_review`, `gateway.bitget_public`, `gateway.bitget_compile`,
  `gateway.bitget_private`, `gateway.bitget_sbe`, `gateway.bitget_ws_json`,
  `gateway.bitget_ws_review`, `gateway.bitget_oauth`,
  `gateway.bitget_agent_inventory` и три тематических Python-набора
  (`bitget_rest_inventory`, `bitget_rest_reads`, `bitget_rest_commands`)
  входят в общую regression matrix.
- Публичные live probes: `gatewayd --probe-http` и `--probe-ws` используют
  только public reads, TLS, точные контракты и естественный drain.
  Проверка этой ревизии: 64/64 HTTP и 29/29 WS с 29 ACK подписки,
  29 ACK отписки, Binance public `time` RPC и нулём оставшихся сессий.
  В эти 29 входят 7 Demo WS, 4 RPI, 3 SBE и 3 потока OI/margin.
  Эти прогоны подтверждают проверенные операции, а не весь каталог.
- Независимый reference audit повторяется командой
  `python3 scripts/audit_bitget_contracts.py`. Она сравнивает результат с
  сохранённым отчётом и ничего не изменяет; `--write` — только после review.
  Старые исследовательские парсеры и промежуточные отчёты удалены. Новую версию
  официальных данных получать непосредственно из Zudoku и официальных страниц,
  не создавать универсальный crawler или автоматическую публикацию.

## Граница готовности

Подтверждены: полный REST-каталог, 351 descriptor, public reads, SBE XML,
public WS, Demo-каталог, MCP discovery и четыре public read действия.
Не подтверждены live: private REST с реальными ключами, private WS/RPC,
OAuth login/refresh/revoke, VIP/Lo-La, Institutional, Demo private,
private MCP read/write, reconciliation по `clientOid` и привязка Agentic UID.
Этап 7 не принят; этапы 8–12 не начинаются до полного выполнения его scope.
Никакая production сделка, перевод, withdrawal или изменение ключей не
выполняется без отдельного разрешения владельца.

## Официальные источники

- https://www.bitget.com/docs/uta/quick-start
- https://www.bitget.com/docs/uta/guide
- https://www.bitget.com/docs/uta/catalog
- https://www.bitget.com/docs/uta/agent-hub
- https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel
- https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro
- https://www.bitget.com/docs/catalog/account/account-settings
- https://www.bitget.com/docs/catalog/account/assets-balance
- https://www.bitget.com/docs/catalog/account/deposit-withdrawal
- https://www.bitget.com/docs/catalog/account/sub-accounts
- https://www.bitget.com/docs/catalog/market/market-data
- https://www.bitget.com/docs/catalog/market/public-configuration
- https://www.bitget.com/docs/catalog/market/trading-stats
- https://www.bitget.com/docs/catalog/account/margin-borrow
- https://www.bitget.com/docs/catalog/trading/order-management
- https://www.bitget.com/docs/catalog/trading/position-management
- https://www.bitget.com/docs/catalog/copy-trading/follower
- https://www.bitget.com/docs/catalog/reality/market-data
- https://www.bitget.com/docs/catalog/reality/basic-info
- https://www.bitget.com/docs/uta/enum
- https://www.bitget.com/docs/uta/error-code/restapi
- https://www.bitget.com/support/articles/12560603891109
- https://www.bitget.com/legacy-docs/uta/public/RPI-OrderBook
