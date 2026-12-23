# Bitget UTA — источники, контракты и границы

Дата сверки: 2026-12-18. Нормативный scope — [SPEC.md](../SPEC.md).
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

- 349 записей / 345 уникальных method+path; 698 структурных схем.
- 360 положительных и 36 отрицательных структурных примеров. Отрицательные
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

В r25 обновлён список типов и подтипов объявлений
`GET /api/v3/public/annoucements`.
Типы `trading_competitions_promotions`, `institutional_services` и `fiat`
проверены через `gatewayctl call` по Unix socket. Подтип описывает ответ
и не является параметром запроса. XML, опубликованный в
[SBE Introduction](https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro),
совпал с локальным после XML-каноникализации: schema ID 1, version 5,
templates 1001, 1002, 1003.

Повторная сверка Zudoku от 2026-12-18 выявила семь новых операций
[Fixed-Rate Borrowing](https://www.bitget.com/docs/catalog/account/margin-borrow):
четыре `GET /api/v3/account/fixed-loan/{rates,orders,history-orders,max-renewable}`
и три `POST /api/v3/account/fixed-loan/{borrow,renew,repay}`. Все семь включены
в r26. GET требуют `uta_mgt` и имеют квоту 10/с на UID. Только
`history-orders` принимает cursor; у `orders` cursor есть в ответе, но
его нет среди параметров запроса. Для POST нужны `uta_trade_write` и
отдельное разрешение ACL `trade`, квота 2/с на UID. У них нет `clientOid`:
CommandJournal сохраняет отпечаток команды, не повторяет POST при
неопределённом исходе и ожидает внешней сверки. Команды не исполнялись в live.

В r26 `assets[].loan` — необязательная точная строка; обновлены формулы
`debt` и `interestBase`. В документации withdrawal records появился статус
`cancel`; смена repay mode отклоняется Bitget при активном fixed loan.
Для `create-sub` снято устаревшее ограничение lowercase, сохранён предел
20 символов. Обновлены описания `delegateType` в ответах order details,
history и pending, а для Reality у `place-order` срок действия задаёт
`rTokenTimeInForce`. Новую сверку можно выполнить командой
`scripts/bitget_documentation.py --refresh --output <новый каталог>`.

## REST: каталог и runtime

`python3 scripts/compile_bitget_rest.py` проверяет 358 REST-дескрипторов
(344 live UTA V3 и 14 Demo). `/api/v3/account/switch` исключён как переход
на Classic; компилятор проверяет, что это единственное исключение принятого
снимка из 345 уникальных method+path. Все 358 операций имеют runtime-привязку. Для
`custom-collateral-coins` справочник описывает общий список, но запрос без
ключа вернул HTTP 400 / `40006`. Подписанное чтение через `gatewayd` вернуло
HTTP 200 / `00000`; требуется read-grant и доказательство ключа, квота
остаётся 10 запросов в секунду на IP. Прямой вызов без подписи не допускается.
`account.info`, `account.assets` и `account.funding-assets` подтверждены через
Unix IPC Gateway с реальным UTA-ключом и локальными read-only grants.
В [rest-gateway-live.json](../exchanges/bitget/research/contracts/rest-gateway-live.json)
сохранены статусы и результаты проверки схем без приватных payload.
Итого в `coverage.json`: 112 `LIVE_VERIFIED` (53 public, из них один Demo, и
59 signed GET), 5 `ACCESS_REQUIRED`, 241 `READY` и 0 `DOCUMENTED`.
`fixed-loan/orders` и `fixed-loan/history-orders` вернули валидные ответы через
Unix IPC. `fixed-loan/rates` и `max-borrowable` отклонены по режиму погашения
(`25657`), три Reality REST-чтения — по ограничению аккаунта (`40025`).
`fixed-loan/max-renewable` с контрольным `orderId=0` вернул `25200`
([ошибка валидации](https://www.bitget.com/docs/uta/error-code/restapi));
успешный ответ для действующего займа не подтверждён.
Review-файлы содержат source_url, hashes, параметры, квоты, схемы и примеры.
Ревизия каталога — `bitget-2026-12-18-r26`. Переход с r24 требует рестарта:
у `custom-collateral-coins` изменился класс доступа, а проверка reload
запрещает менять его для существующего operation ID.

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
определяет цикл). `cursor` извлекается по пути из дескриптора; отсутствие
или неверный тип — malformed, пустая строка — конец. Для операций с
подтверждённым `null` в конце списка задано `null_is_terminal`; `history-strategy-orders`
поддерживает строковый и фактически возвращаемый целочисленный cursor без
преобразования в double. `last_item_cursor`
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
и `permissions`. Для master `parentId` равен `null` или пустой строке, для
sub — реальный UID master. `permType` принимает `read-and-write` и
`read_and_write`, для ключей только на чтение — `read-only` или `read_only`.
Неизвестный тип отклоняется.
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
`GET /api/v3/market/time` с `paptrading: 1` вернул HTTP 404 / `40404`.
Часы Demo обновляются отдельным `bitget.uta.demo.market.instruments`:
`GET /api/v3/market/instruments?category=SPOT&symbol=BTCUSDT` с `paptrading: 1`
вернул `200` / `00000` и документированные millisecond headers
`X-BG-REQUEST-ACCEPT-TIME` и `X-BG-RESPONSE-COMPLETE-TIME`. Gateway проверяет
оба заголовка, затем оценивает RTT и смещение как для остальных источников.
Часы хранятся в `uta-v3-demo`. Для live-проверки подписанного Demo REST и
Demo private WS нужен отдельный Demo-ключ.

### Каналы WS и RPC

В live-каталоге 24 потока: 21 JSON topic — `ticker`, `books`, `books1`, `books5`, `books50`,
`rpi-books`, `rpi-books1`, `rpi-books5`, `rpi-books50`, `kline`,
`publicTrade`, `funding-rate`, `instruments`, `liquidation`, `margin-coins`,
`margin-loan`, `open-interest-limit`, `position-tier`, `reality-fills`,
`reality-orderbook`, `reality-orderbook-segmented`; SBE: `books50`, `books1`
(BBO), `publicTrade`. Demo содержит 8 публичных JSON-потоков.
У трёх Reality-каналов публичные данные, но по официальным контрактам
подписке нужны API-ключ и whitelist. Анонимный запрос вернул `30004`;
после прямого подписанного login с числовым ACK `0` все три подписки
на `/v3/ws/public` вернули `30035` без `arg`; на `/v3/ws/private` вернули
`30001`. Gateway использует профиль `uta-ws-reality` на `/v3/ws/public`
с изоляцией по account/credential. Нужны дополнительный профиль аккаунта,
отдельный read-grant на подписку и подписанный `account.info` тем же ключом
для UID proof. Отказ `30035` завершает подписки данной сессии без повтора.
Повтор через Unix IPC Gateway завершил все три подписки `ACCESS_DENIED` и
оставил 0 сессий. Для получения данных нужен ключ с Reality whitelist.
Для RPI нужен символ из `GET /api/v3/market/rpi-symbols`: `ETHUSDT` для
`usdt-futures` проверен во всех четырёх каналах, а `BTCUSDT` вернул `30001`.
В live push `open-interest-limit` принимает `singleNotionalValue` наряду с
`notionalValue` из примера. В `margin-coins` и `margin-loan` ACK содержит
`arg.coin`, а live push указывает монету в строках `data`. Для такой
подписки Gateway передаёт исходный кадр только когда все строки относятся
к запрошенной монете. У `position-tier` прямо на upstream подтверждён snapshot
с объектом `data`, где `data.symbol` заменяет отсутствующий `arg.symbol`.
Gateway проверяет официальную и наблюдаемую формы с точным сопоставлением
символа. `liquidation` допускает подписку на всю категорию или конкретный
символ. `instruments` публикует только изменения; ACK не подтверждает доставку
события.
Private (14 live/demo): `account`, `position`, `order`, `fill`, `fast-fill`,
`strategy-order`, `adl-notification`; `instType: "UTA"`, login ACK обязателен
до подписки. Через Gateway с read-only grants получены 7 live ACK подписки,
7 локальных ACK отписки и данные `account`, `position`. На остальных пяти
каналах в окне наблюдения событий не было. Trading RPC (12 live/demo):
`place-order`, `cancel-order`,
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

Через Unix IPC на r25 подтверждены данные 17 из 18 анонимных live
JSON-каналов и всех восьми публичных Demo-каналов. Наблюдения для 17
рассмотренных live topics сохранены в
[ws-r21-review.json](../exchanges/bitget/research/contracts/ws-r21-review.json);
`ticker` проверен отдельно. `instruments` остался `READY`: ACK есть,
изменения инструмента не пришли. Demo `publicTrade` пришёл на
`BTCUSDT` `usdt-futures` в отдельном прогоне.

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
Реестр принимает только `search`, `read` и `write` с обязательной локальной
схемой успешного ответа. Для `read` и `write` также обязательны фиксированный
selector и схема запроса. Для приватных операций и OAuth bundle требуется
точный issuer `https://agent.bitget.com/oauth`; публичные операции не требуют OAuth.
Клиент принимает SSE с LF, CRLF или CR и проверяет обязательные поля блоков
`content` (`text`, `image`, `audio`, `resource`, `resource_link`).
Пустой массив `content` допустим и не отменяет проверку `structuredContent`.
HTTP 429 ограничивает группу Agent Hub на данном egress, включая закрытие
сессии. Используется `Retry-After` с локальным минимумом 60 с.
`success:false` классифицируется как `exchange_rejected`. Несовпадение схемы возвращает
`schema_mismatch` вместе с RAW. `raw_json` — исходный коррелированный JSON-RPC envelope,
включая ошибки и неизвестные поля. 2026-12-18 `search` и четыре публичных
`read` получили `OK`, HTTP 200 и прошли валидацию через Unix IPC
`gatewayd`; [сводка](../exchanges/bitget/research/contracts/mcp-gateway-live.json).
Смена selector и `limit=1001` отклоняются локально. Полнота исполнения
остальных действий MCP не подтверждена. OAuth metadata сохранена в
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
Публичный `search` показывает login-required селекторы `getAccountInfo`,
`getAccountAssets` и `getAccountFundingAssets`; для первого объявлены
`params: {}` и чтение режимов аккаунта. Discovery не указывает, что
`structuredContent` содержит проверяемый Agentic UID и по какому пути.
Кандидат в proof требует схемы или безопасного подписанного наблюдения.
UID, введённый оператором в OAuth bundle, сам по себе такого доказательства
не даёт.

Если клиент вызывает сам identity proof с его закреплёнными аргументами,
Gateway возвращает именно тот RAW-ответ, в котором проверен Agentic UID.
Fake upstream покрывает один вызов на успешную проверку и отсутствие RAW при
несовпадающем UID (`gateway.mcp_access`).

## VIP Line, Lo-La и Institutional

Домены сверены 2026-12-20 по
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

- `gateway.source_contracts` компилирует все 698 структурных схем и сравнивает
  386 verdicts с зафиксированным независимым reference audit.
- `gateway.source_inventory` проверяет согласованность групп, alias, примеров,
  современных профилей и XML.
- `gateway.bitget_review`, `gateway.bitget_public`, `gateway.bitget_compile`,
  `gateway.bitget_private`, `gateway.bitget_sbe`, `gateway.bitget_ws_json`,
  `gateway.bitget_ws_review`, `gateway.bitget_oauth`,
  `gateway.bitget_agent_inventory` и три тематических Python-набора
  (`bitget_rest_inventory`, `bitget_rest_reads`, `bitget_rest_commands`)
  входят в общую regression matrix.
- В `gateway.bitget_private` по каждому из 358 дескрипторов проверяются
  runtime method/path/origin, положительный wire contract, отклонение
  неизвестного поля и другого класса доступа, квоты, RAW, success/error
  envelope и отклонение повреждённого success. Для всех 305 signed
  операций проверяются выбор signer и изоляция Demo/live, permission и
  binding `account.info`; у всех 109 команд подтверждена привязка
  journal/reconciliation (13 с зарегистрированным read-back, 96 с
  внешней сверкой). Это проверка по fixture каждой операции, сверх
  сверки хешей. Отдельные ACL, dispatch через IPC, аварии и предметные
  граничные варианты покрываются сценариями по семействам; полного
  семантического прогона каждого `READY` по IPC это не доказывает.
- На Ubuntu 26.04.1 LTS с согласованным набором каталогов Bitget r26 и
  BingX r7 прошли Debug 44/44, Release 44/44, ASan/UBSan 44/44 и TSan 7/7,
  без пропусков. TSan покрывает ядро, квоты, SQLite CommandJournal и
  admission; каталог, HTTP/WS-движки и транспорты, демон и IPC SDK
  проверены в остальных конфигурациях.
- Закреплённая QXSLib v0.2.0 (`6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`)
  прошла Debug 39/39, Release 39/39, ASan/UBSan 39/39 и TSan 37/37,
  включая PostgreSQL wire, реальный PostgreSQL и integration. Отдельная
  фаза stress завершила 1730 повторов в Release, ASan/UBSan и TSan.
  Родительская сборка проверена со связкой `QXSGateway::client` и
  `QXS::postgres` из одного checkout QXSLib.
- Публичные live probes: `gatewayd --probe-http` и `--probe-ws` используют
  только public reads, TLS, точные контракты и естественный drain.
  HTTP-прогон от 2026-12-17: 65/65, в том числе Demo market instruments
  с принятым образцом часов. В одном WS-прогоне получены данные на 29/29
  потоках, 29 ACK подписки и 29 ACK отписки, но Binance `time` RPC не
  прошёл. В отдельном расширенном прогоне прошли 29/29 потоков и RPC,
  в более узком — 15/15 и RPC; в обоих drain оставил 0 сессий.
  2026-12-18 кандидат r25 повторно прошёл 65/65 публичных HTTP-запросов
  без повторов и ожидающих запросов. Повтор на r26: 65/65, 65 dispatch,
  0 retry, 0 pending и 0 active после завершения.
  В расширенный набор входят 7 Demo WS, 4 RPI, 3 SBE и 3 потока OI/margin.
  Повторный расширенный WS-прогон r25: 28/29, `time` RPC успешен,
  29/29 subscribe и unsubscribe ACK, 0 сессий; `Demo kline` в этом окне
  не прислал кадр, затем доставил данные через штатный IPC. При массовой
  подписке через один IPC-клиент соединение было закрыто; в групповых
  прогонах `books1` получал `RESYNC_REQUIRED`. Изолированная подписка
  `books1` получила данные и завершилась с 0 очередей переполнения,
  0 сессий и 0 активных каналов. В отдельной проверке fan-out 12 клиентов
  открыли 24 подписки на Bitget ticker и BingX depth5: два upstream-соединения,
  0 reconnects/overflow, получены ACK подписок и отписок, после idle drain
  счётчики сессий и каналов вернулись к нулю. Медиана до первого кадра составила
  2,16 с для Bitget и 1,91 с для BingX, пик RSS daemon — 34 472 KiB.
  Повтор на r26 с `books1`, `books` и `position-tier` в раздельных IPC
  подписках: три ACK, три канала с данными, три ACK отписки, 0 reconnects
  и overflow; сессии, каналы и потребители вернулись к нулю.
  Повтор fan-out на r26 с 12 клиентами и 24 подписками также завершился
  полным drain: два upstream-соединения, 0 reconnects и overflow,
  медианы 2,04 с (Bitget) и 2,22 с (BingX), пик RSS 34 392 KiB.
  Полный `--probe-ws` на r26: 29/29 потоков и публичный `time` RPC,
  29/29 ACK подписки и отписки, 8 соединений, 0 reconnects и overflow,
  естественный drain до 0 сессий, каналов и потребителей.
- Независимый reference audit повторяется командой
  `python3 scripts/audit_bitget_contracts.py`. Она сравнивает результат с
  сохранённым отчётом и ничего не изменяет; `--write` — только после review.
  Старые исследовательские парсеры и промежуточные отчёты удалены. Новую версию
  официальных данных получать непосредственно из Zudoku и официальных страниц,
  не создавать универсальный crawler или автоматическую публикацию.

## Граница готовности

Подтверждены перечисленные REST-чтения, SBE XML и доставка бинарных кадров,
указанные public WS, private WS login и ACK, данные `account` и `position`,
публичный источник часов Demo и MCP discovery. Торговые REST/WS RPC
проверяются на синтетическом upstream.

Открыты события пяти private WS-каналов, успешные
Reality-подписки, Demo private, VIP/Lo-La, часть Institutional, Stock+ и
Custody, полный MCP-каталог и private read/write с доказуемым Agentic UID,
OAuth login/refresh/revoke, preview/confirmation и reconciliation по
`clientOid`. Для доступных только по entitlement профилей нужны точные
привязки продуктов, квоты и разрешённые ключи; для OAuth — отдельное
согласие владельца на Agentic account. Этап 7 не принят; дальше следует
этап 8 — Bybit V5 по [ROADMAP.md](../ROADMAP.md).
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
