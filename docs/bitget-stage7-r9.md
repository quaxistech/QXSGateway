# Bitget UTA V3 — r9, публичные RAW и подписанные GET

**Кандидат, не Production Ready и не завершение этапа 7.** База r8 успешно прошла 106 офлайн-тестов на целевой машине. Отдельно 54/65 публичных HTTP, 5/5 WS и 1/1 RPC. 10 несовпадений response schema и один отказ авторизации не позволили опубликовать r8.

## Реальные данные, не предположения

Снимок `tests/unit/fixtures/bitget/live-r8/` — 19 анонимных публичных GET пользователя от 2026-12-13 UTC. SHA-256 и длина каждого RAW проверяются. 16 ответов HTTP 200 / 00000, три подтверждённых отказа. Официальные JSON examples не заменяются. Изменения 10 success schemas:

- `market.coins`: `data[].chains[].contractAddress` string|null; USDT и BTC сохраняются как отдельные fixtures.
- `market.cash-dividend-records`: исходный документированный array и наблюдавшийся объект `{"list":null}`; неизвестная непустая обёртка пока не принимается. `null` не превращается в пустую строку или выдуманные записи.
- `reality.dividends`: четыре поля `splitDenominator`, `splitNumerator`, `splitValidDate`, `stockDividendPerShare` string|null.
- `reality.earnings-forecast`: `publicationDeadline` string|null.
- `reality.inner-trades`: `designatedExerciseDate` string|null.
- `reality.share-capital-change`: `otherShares`, `preferredShares` string|null.
- `reality.suspension-resumption-info`: `suspensionPrice` string|null.
- `reality.valuation-indicators`: `equityValue` string|null.
- `reality.states`: исходный массив и точная вложенная структура нового объекта; обязательные поля нового варианта.
- `reality.stock-info`: `name` string|null.

Для всех 19 ответов подготовлен native offline replay с точным сохранением RAW, включая классификацию отказов; 31 намеренно повреждённый fixture должен отклоняться. Эти native тесты подлежат запуску на целевой машине. Сами схемы и fixtures проверены Python jsonschema до поставки.

## Неразрешённые противоречия и публикация

`GET /api/v3/account/custom-collateral-coins`: официальный IP-публичный endpoint, но фактический HTTP 400 / 40006 Invalid ACCESS_KEY. Дескриптор остаётся DOCUMENTED, операция исключена из production allowlist и из success probe. Не переклассифицируем её в private без доказанного permission и UID quota. Не пробуем произвольные ключи. Для двух long-short endpoints `period=1d` запрещён локально, поскольку upstream возвращает 40034; 5m сохранён. Диагностика повторяет все 19 запросов, разделяет 16 успехов и 3 точных ожидаемых отказа. Если отказ изменился или исчез, приёмка кандидата останавливается для повторного исследования; это не автоматическое включение API.

`--publish-candidate` — явный checkpoint только после 109/109 ожидаемых офлайн-тестов, 64/64 callable public HTTP (52 Bitget + 12 остальных бирж), 5/5 WS, 1/1 RPC, и всех независимых RAW-проверок. Он **не** означает приёмку всей биржи. Старый `--publish` не поддерживается, поскольку нельзя выдать незавершённый Bitget за принятый. `--check` не коммитит. Полный этап 7 остаётся открыт. Никаких reset/stash/force push, реальных ключей или финансовых действий.

## Дополнительные 17 подписанных чтений

В исходном принятом корпусе были изучены методы, поля, permission, endpoint quota и примеры ответов. Точные исходные хэши в `research/contracts/rest-r9-review.json`. 95/338 runtime descriptors, включая 53 документированных публичных и 42 private GET; один публичный descriptor заблокирован.

| Operation ID suffix | Required upstream claims | Endpoint rate |
|---|---|---|
| `account.financial-records` | `uta_mgt` | 20/s/UID |
| `account.funding-financial-records` | `uta_mgt` | 10/s/UID |
| `account.deposit-records` | `uta_mgt` | 10/s/UID |
| `account.withdrawal-records` | `uta_mgt` | 10/s/UID |
| `user.sub-list` | `uta_mgt_master` | 10/s/UID |
| `trade.unfilled-orders` | `uta_trade` | 20/s/UID |
| `position.current-position` | `uta_trade` | 20/s/UID |
| `position.history-position` | `uta_trade_write` | 20/s/UID |
| `position.adl-rank` | `uta_trade_write` | 1/s/UID |
| `copy.copy-max-transferable` | `uta_mgt` | 1/s/UID |
| `copy.copy-profit-details` | `uta_trade` | 1/s/UID |
| `copy.copy-settings` | `uta_trade` | 5/s/UID |
| `copy.copy-transfer-record` | `uta_mgt` | 1/s/UID |
| `copy.current-copy` | `uta_trade` | 10/s/UID |
| `copy.current-positions` | `uta_trade` | 1/s/UID |
| `copy.current-tpsl-orders` | `uta_trade` | 1/s/UID |
| `copy.tpsl-order-history` | `uta_trade` | 1/s/UID |

Все запросы используют существующий PrivateExecutor, статическую регистрацию, проверенный account.info, существующий SigningClock, HMAC/RSA, общую IP+UID квоту и один QXSLib transport. Каждый operation ID требует явного ACL grant. `uta_mgt_master` и `uta_trade_write` — внутренние claims, не придуманные поля Bitget. Первое получаем только из успешной проверки master UID / parentId и наличия `uta_mgt`. Второе — только при `uta_trade` и `permType=read-and-write`. Последнее необходимо для GET history-position и adlRank по документации, но локальный effect остаётся read. Никаких отправок торговых команд. Проверки cache-hit включают отказ subaccount в sub-list и read-only key в ADL. Подписанный projectId передаётся только в scope выбранного account_ref; на текущем этапе нет ACL отдельного projectId внутри одного аккаунта, ownership проверяет биржа. Не делегировать grant приложениям, которым нельзя видеть все copy-проекты аккаунта.

Общие cursor modes: `min_item_cursor` выбирает минимальный десятичный orderId всех записей без uint64/double overflow, пустой массив завершает выдачу, неправильный или недостающий ID — ошибка. `has_more_path` учитывает явный boolean, false — конец даже с непустым cursor, true с пустым/отсутствующим cursor — malformed. Copy follower возвращает `nextCursor` или `cursor` в соответствии с конкретным endpoint. Автоматического запроса следующих страниц нет. Временные окна 30/90 дней проверяются по документированным ограничениями; входные timestamps и limit строго decimal. Финансовый `type` остаётся открытой bounded строкой ASCII (документированный изменяемый набор enum, локальный фильтр не выдаётся за полную сверку enumeration). Проверка 90-дневной доступности истории на стороне биржи; локальная проверка не привязана к wall clock при подготовке старых запросов. Поля `>...` для current/history position в исходном OpenAPI приведены к объектам в `data.list` согласно официальным примерам; ADL object/array сохранены как две типизированные альтернативы; nullable fee/feeCoin основаны на официальном примере.

## Источники

- https://www.bitget.com/docs/catalog/market/market-data
- https://www.bitget.com/docs/catalog/market/public-configuration
- https://www.bitget.com/docs/catalog/reality/market-data
- https://www.bitget.com/docs/catalog/reality/basic-info
- https://www.bitget.com/docs/catalog/account/assets-balance
- https://www.bitget.com/docs/catalog/account/deposit-withdrawal
- https://www.bitget.com/docs/catalog/account/sub-accounts
- https://www.bitget.com/docs/catalog/trading/order-management
- https://www.bitget.com/docs/catalog/trading/position-management
- https://www.bitget.com/docs/catalog/copy-trading/follower
- https://www.bitget.com/docs/uta/enum

См. точные записи в retained source corpus; никакой live-проверки приватных GET без реальных разрешённых ключей не заявляем. Нельзя считать все 95 операций READY или LIVE_VERIFIED. Оставшиеся 243 REST, финансовые write/reconciliation, расширенный subaccount management, полные WS/RPC/SBE/MCP/OAuth, demo/VIP/institutional и итоговая приёмка ещё не завершены. QXSLib v0.2.0 без изменения.
