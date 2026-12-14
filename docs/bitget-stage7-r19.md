# Этап 7: кандидат r19-fix1 — управление аккаунтами, STP, Earn, ордера и Stock+

База r18 `6a0f30554b6968d5de81842907cf299774a95dfb`, дерево `6599f4e125df934510d31b959adbd43c508b8f55`. QXSLib v0.2.0 без изменений: `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`. Приёмка владельца: 139 offline, 64 HTTP, 8 WS, 1 RPC, 16 успешных RAW и 3 ожидаемых отклонения. Это checkpoint, не приёмка этапа 7.

## Покрытие и официальные источники

26 новых POST (11 admin, 14 write, 1 transfer), 306/338 unique REST baseline. Все новые операции DOCUMENTED; 52 исторических LIVE_VERIFIED сохраняются. Полный каталог дескрипторов Stock+, STP и institutional-rate-limit покрыт; это не подтверждает private live execution. Сохранены точные source IDs, hashes, wire links, permissions и quotas. Запросы в fixtures синтетические, success responses взяты из официального corpus.

| Endpoint (POST /api/v3/) | Effect | Permission | Квоты | Wire source |
|---|---|---|---|---|
| `account/set-leverage` | `admin` | `uta_mgt_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/account-settings) |
| `account/adjust-account-mode` | `admin` | `uta_mgt_write` | 1/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/account-settings) |
| `account/set-collateral-type` | `admin` | `uta_mgt_write` | 2/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/account/Set-Collateral-Type) |
| `convert/small-assets-trade` | `write` | `uta_trade_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/small-assets) |
| `user/create-sub` | `admin` | `uta_mgt_master_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/sub-accounts) |
| `user/create-custody-sub` | `admin` | `uta_mgt_master_write` | 1/1000ms | [Bitget](https://www.bitget.com/docs/catalog/custody/custody) |
| `account/create-stp-groups` | `admin` | `uta_mgt_master_write` | 20/1000ms | [Bitget](https://www.bitget.com/docs/catalog/stp-group/uta-account-stp-group) |
| `user/delete-sub` | `admin` | `uta_mgt_master_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/sub-accounts) |
| `user/freeze-sub` | `admin` | `uta_mgt_master_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/sub-accounts) |
| `account/add-groups-members` | `admin` | `uta_mgt_master_write` | 20/1000ms | [Bitget](https://www.bitget.com/docs/catalog/stp-group/uta-account-stp-group) |
| `account/remove-groups-members` | `admin` | `uta_mgt_master_write` | 20/1000ms | [Bitget](https://www.bitget.com/docs/catalog/stp-group/uta-account-stp-group) |
| `user/set-rate-limit-quota` | `admin` | `uta_mgt_write` | 5/1000ms | [Bitget](https://www.bitget.com/docs/catalog/account/rate-limit-quota) |
| `earn/cashplus/redeem` | `write` | `uta_mgt_write` | 1/1000ms | [Bitget](https://www.bitget.com/docs/catalog/earn/cashplus) |
| `earn/elite-subscribe` | `write` | `uta_mgt_write` | 5/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/earn/elite/Elite-Subscribe) |
| `earn/elite-redeem` | `write` | `uta_mgt_write` | 5/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/earn/elite/Elite-Redeem) |
| `earn/savings/redeem` | `write` | `uta_mgt_write` | 10/1000ms, 1/60001ms | [Bitget](https://www.bitget.com/docs/catalog/earn/savings) |
| `earn/savings/subscribe` | `write` | `uta_mgt_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/earn/savings) |
| `earn/sharkfin/subscribe` | `write` | `uta_mgt_write` | 10/1000ms | [Bitget](https://www.bitget.com/docs/catalog/earn/sharkfin) |
| `trade/modify-order` | `write` | `uta_trade_write` | 10/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/trade/Modify-Order) |
| `trade/batch-modify-order` | `write` | `uta_trade_write` | 10/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/trade/Batch-Modify-Orders) |
| `trade/cancel-strategy-order` | `write` | `uta_trade_write` | 10/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/strategy/Cancel-Strategy-Order) |
| `trade/modify-strategy-order` | `write` | `uta_trade_write` | 10/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/strategy/Modify-Strategy-Order) |
| `stockplus/asset/transfer` | `transfer` | `uta_mgt_trade_write` | 5/1000ms | [Bitget](https://www.bitget.com/legacy-docs/uta/stockplus/asset/Transfer) |
| `stockplus/trade/place-order` | `write` | `uta_trade_write` | 30/30000ms, 1/20ms | [Bitget](https://www.bitget.com/legacy-docs/uta/stockplus/trade/Place-Order) |
| `stockplus/trade/modify-order` | `write` | `uta_trade_write` | 30/30000ms, 1/20ms | [Bitget](https://www.bitget.com/legacy-docs/uta/stockplus/trade/Modify-Order) |
| `stockplus/trade/cancel-order` | `write` | `uta_trade_write` | 30/30000ms, 1/20ms | [Bitget](https://www.bitget.com/legacy-docs/uta/stockplus/trade/Cancel-Order) |

## Scope и семантика

Существующий `PrivateExecutor` дополнен `authorize_request` для trusted operation registration. Он выполняется до proof и journal; внутренний account.info не наследует scope callback исходной операции. Новый ACL field `target_uids` разрешён только для шести конкретных admin-операций (adjust-account-mode, delete-sub, freeze-sub, add/remove-groups-members, set-rate-limit-quota). Каждый UID должен принадлежать зарегистрированному дочернему аккаунту того же master, exchange, profile и environment. Master key не даёт wildcard. Reload разрешает только сохранение или сужение scope, не повышение прав. Для adjust-account-mode разрешены self/явный child, для delete/freeze/STP — только явные child, для квоты master указывает список дочерних UID, sub может не указывать UID или указать собственный. Create-sub создаёт только unified; Classic fallback отсутствует.

Пример дополнительного поля существующего grant (не полная access policy, UID фиктивный):

```json
{"operation":"bitget.uta.user.freeze-sub","account_ref":"master-ref","credential":"master-key","effect":"admin","target_uids":["101"]}
```

Stock+ transfer использует отдельный Effect::transfer и требует доказанных `uta_mgt` и `uta_trade` RW, не просто разрешения торговли. Это консервативная локальная комбинация claims, не новое название поля Bitget. Для новых trade POST сохраняется общая с GET квота 30/30s и минимальный интервал 20ms. Для Savings redeem добавлен локальный интервал строго больше 60s. Provider-specific entitlement (MM/PRO, custody, STP и т. п.) остаётся за биржей.

Batch modify использует локальный объект `orders`, но отправляет документированный верхнеуровневый JSON array. Одна категория, до 20 элементов, без повторных orderId/clientOid. Семантические проверки включают положительные точные десятичные строки, уникальность UID/coin lists, leverage/position mode, collateral, order selectors, price/qty, TP/SL, Stock+ conditional orders и expiry. Внутренние суммы не переводятся в double. Для различий и ограничений источника см. `research/contracts/rest-r19-review.json`.

Все новые команды используют прежний durable intent и внешнюю сверку: один dispatch, UNKNOWN_OUTCOME при ACK или неопределённом исходе, отсутствие retry, отсутствие повторной отправки после рестарта. Отсутствие коррелируемого terminal readback не маскируется статусом confirmed. Добавлена совместимость неизменённых исторических fingerprints r18, только для реально существовавших тогда операций; новые операции не получают её. Journal schema и SPEC не меняются.

## Приёмка

Нативные тесты проходят через настоящие catalog/PrivateExecutor/SQLite journal с fake transport, без реальных финансовых вызовов. Новый набор `gateway.bitget_r19` проверяет независимый список 26 routes/effects/permissions/quotas, source digests, закрытые schemas, fixtures и request wire. Расширены прежние тесты, которые раньше утверждали отсутствие теперь реализованных маршрутов, с сохранением проверок безопасности. Первоначальная цель r19: 45 Debug + 45 Release + 45 ASan/UBSan + 7 TSan = 142; live HTTP 64, WS 8, RPC 1, RAW 19. Полная целевая матрица ещё не проверена. Ограниченная native/Python проверка описана в delivery logs.

## Исправление r19-fix1: IPC integration fixture

Фактическая приёмка r19 2026-12-14: Debug 45/45, Release 45/45, ASan/UBSan 44/45. `gateway.secure_service` прервался на `ws_read(a)` при ожидании unsubscribe ACK. В журнале нет ASan/UBSan diagnostic, но старый Python client сообщал только `unexpected server frame` без opcode. Поэтому конкретный wire frame не установлен. Старый клиент не принимал control/continuation frames и не читал socket во время CLI/ACL reload. При непрерывном fake feed это могло приводить к backpressure (закрытие медленного клиента — предусмотренная production политика). Поведение production server и QXSLib не меняется.

Исправление: один reader на соединение, FIFO inbox не более 4096 сообщений и 16 MiB wire payload, без отбрасывания сообщений, с обработкой masked client Ping/Pong/Close, server unmasked frames, fragmentation и точных binary payload. Невалидный кадр, EOF, незапланированный CLOSE и переполнение остаются ошибками. Проверки ACL revoke теперь требуют нормальный close от отозванного consumer, а проверка ротации credentials требует коррелированный pong и свежие данные у незатронутого consumer. Все прежние assertions сохранены либо усилены. Нативный transport и финансовые контракты идентичны исходному r19.

Добавлен `gateway.ws_fixture_client`: 10 socket-регрессий, включая непрерывную отправку 500 кадров во время имитации блокирующего foreground RPC, точный порядок, Pong, Close, fragmentation, extended lengths, ограниченную очередь и EOF. Отдельный CTest watchdog `gateway.catalog` повышен до 240 s: r19 ASan уже занял 111.20 s из прежних 120 s; production deadlines не меняются. Новая цель: 46 Debug + 46 Release + 46 ASan/UBSan + 7 TSan = 145, прежние live probes. Полная целевая матрица fix1 ещё не пройдена.

## Оставшиеся контракты

32 уникальных маршрута, 28 POST и 4 GET. Нужны отдельно подтверждённые семантика cross-UID transfers/positions, custody/broker and credential handling, вывод средств, точная числовая сериализация Cash+, Reality и сложные strategy variants, P2P permissions и налоговый ключ. Не включаем их посредством автоматической регистрации без proof/ACL/wire semantics. Ниже точный остаток по сохранённому официальному baseline:

- `GET /api/v3/account/deposit-address`
- `GET /api/v3/account/sub-deposit-address`
- `GET /api/v3/broker/query-sub-apikey`
- `GET /api/v3/tax/records`
- `POST /api/v3/account/cancel-withdrawal`
- `POST /api/v3/account/move-positions`
- `POST /api/v3/account/sub-master-transfer`
- `POST /api/v3/account/switch`
- `POST /api/v3/account/withdrawal`
- `POST /api/v3/broker/create-sub`
- `POST /api/v3/broker/create-sub-apikey`
- `POST /api/v3/broker/delete-sub-apikey`
- `POST /api/v3/broker/modify-sub`
- `POST /api/v3/broker/modify-sub-apikey`
- `POST /api/v3/broker/modify-subaccount-email`
- `POST /api/v3/broker/sub-deposit-address`
- `POST /api/v3/broker/sub-withdrawal`
- `POST /api/v3/earn/cashplus/subscribe`
- `POST /api/v3/ins-loan/bind-uid`
- `POST /api/v3/p2p/ad-create`
- `POST /api/v3/p2p/ad-operate`
- `POST /api/v3/p2p/ad-update`
- `POST /api/v3/p2p/order-pay`
- `POST /api/v3/p2p/order-release`
- `POST /api/v3/trade/cancel-reality-order`
- `POST /api/v3/trade/place-reality-order`
- `POST /api/v3/trade/place-strategy-order`
- `POST /api/v3/user/create-custody-sub-api`
- `POST /api/v3/user/create-sub-api`
- `POST /api/v3/user/delete-sub-api`
- `POST /api/v3/user/sub-account/agent-create`
- `POST /api/v3/user/update-sub-api`

Private live verification, полный WS JSON/RPC, MCP/OAuth, T01–T25 и production stage acceptance остаются открыты. Этап 7 не принят.
