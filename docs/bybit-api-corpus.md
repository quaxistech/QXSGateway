# Локальный корпус актуального Bybit API

Это исходная карта для review, отдельно от runtime-каталога и
[production-приёмки](production-acceptance.md).

## Источник

Нормативный снимок — [bybit-exchange/docs](https://github.com/bybit-exchange/docs)
`521b73510c16d4ae8ab4d3405514e9076109cbfd`, время коммита
`2026-12-18T16:15:02+08:00`. Публичная витрина:
[Bybit API Documentation](https://bybit-exchange.github.io/docs/v5/intro).

Действующая торговая версия — **V5**. Старые торговые версии не сохранялись.
Сгенерированный API Explorer и неполный `yml-folder/v5` не используются как
источник: они покрывают только часть групп и отстают от MDX. Официальные
примеры SDK тоже не являются wire-контрактом: на одной странице HTTP-пример
и пример Go расходятся по параметрам. В корпусе оставлены HTTP и JSON.

Повторное извлечение из того же checkout:

```bash
python3 scripts/extract_bybit_docs.py --docs /path/to/bybit-docs
```

Скрипт отказывается работать, если `HEAD` checkout не равен зафиксированному
коммиту.

## Где читать при реализации

Не перечитывать портал и не открывать весь корпус. Для одной операции:

1. Найти метод и путь в
   [`exchanges/bybit/research/contracts/endpoints.json`](../exchanges/bybit/research/contracts/endpoints.json).
2. Открыть только указанную группу в
   [`exchanges/bybit/research/contracts/groups/`](../exchanges/bybit/research/contracts/groups/).
3. Брать параметры, примечания и примеры этой страницы. Денежные и
   количественные поля остаются строками, как в официальном JSON.
4. Квоты, коды ошибок, enum, demo и подпись читать из reference-страниц той
   же группы, а не выводить из соседнего endpoint.

Снимок содержит 511 контрактных страниц, 24 справочные страницы, 457 REST
записей в индексе (440 уникальных method+path), 55 WebSocket topic и
4 FIX-сообщения. 149 страниц исключены и
перечислены в
[`exclusions.json`](../exchanges/bybit/research/contracts/exclusions.json).
`activated` остаётся `false`.

## Что входит

Опубликованная боковая панель V5: Market, Trade, Bot, Strategy, Spot Margin,
Position, Account, Asset, User, Institution, SBE, Tax, RFQ, Affiliate,
Referral, Crypto Loan (New), Broker, File, Finance, Bybit Card, Web3,
Pre-upgrade и WebSocket Stream. Отдельно включены текущие продуктовые
интерфейсы, которые не являются старой версией торгового API:

- FIX — только подтверждённый spot order entry: `NewOrderSingle (D)`,
  `AtomicReplaceRequest (XAR)`, `OrderCancelRequest (F)`, `ExecutionReport (8)`.
- P2P — текущие `/v5/p2p/...`, включая chat/order WebSocket.

Tax в актуальной панели лежит в `v5/tax`, но пути остаются
`/fht/compliance/tax/v3/...`. Это текущий tax API, а не заменённый торговый
V3. Дублирующая боковая панель `docs/v3` исключена.

## Что исключено

| Раздел | Причина |
|---|---|
| `v5/abandon` | Страницы помечены оставленными или заменёнными. |
| `v5/crypto-loan` | В панели подписан `Crypto Loan (legacy)`. Текущее семейство — `v5/new-crypto-loan`. |
| `v5/stocks` | Панель скрывает RWA Stocks до публичного запуска. |
| `v5/spread` | Spread Trading закомментирован в текущей панели. |
| `v5/websocket/system` | System WebSocket закомментирован. |
| `docs/v3` | Дублирует текущие tax-страницы. |
| `api-explorer` и YAML | Неполный сгенерированный срез, не нормативный MDX. |
| Bybit Pay, Byreal | Отдельные продукты и сайты документации, не V5 биржевого API. |

Pre-upgrade остаётся в опубликованной панели, поэтому страницы сохранены.
Документация заранее указывала, что `category=spot` для части pre-upgrade
чтений прекращается в конце августа 2026. На 2026-12-19 этот срок уже прошёл;
перед реализацией этих чтений нужно повторное официальное подтверждение.
Сверка 2026-12-19: страницы order history и trade history ещё опубликованы,
предупреждение об августе 2026 не снято. Spot pre-upgrade не допускается.

## Общие правила, которые нельзя выводить заново

Подпись V5: `timestamp + apiKey + recvWindow + queryString` для GET и
`timestamp + apiKey + recvWindow + raw JSON body` для POST. HMAC-SHA256
кодируется lowercase hex, RSA-SHA256 — base64. Заголовки:
`X-BAPI-API-KEY`, `X-BAPI-TIMESTAMP`, `X-BAPI-SIGN`, необязательный
`X-BAPI-RECV-WINDOW` (по умолчанию 5000 мс) и `X-Referer` только для broker.
Окно времени: `server_time - recv_window <= timestamp < server_time + 1000`.
Часы берутся из `GET /v5/market/time`.

В шаге 3 [Integration Guidance](https://bybit-exchange.github.io/docs/v5/guide)
есть противоречие: текст предлагает поместить подпись в `X-BAPI-API-KEY`,
тогда как таблица заголовков и HTTP-примеры используют `X-BAPI-SIGN`.
Для реализации верна таблица и примеры, не эта фраза.

Успешный REST-конверт — `retCode=0`, `retMsg`, `result`, `retExtInfo`, `time`.
`retCode=10006` означает превышение UID rate limit. HTTP 403
`access too frequent` — превышение IP-лимита; документация требует остановить
сессии и ждать не меньше 10 минут. Базовый IP-лимит — 600 запросов за 5 секунд
на `api.bybit.com`, `api.bytick.com` и локальные hostname. Заголовки ответа
`X-Bapi-Limit`, `X-Bapi-Limit-Status`, `X-Bapi-Limit-Reset-Timestamp` относятся
к конкретному endpoint и UID, не заменяют таблицу квот.

Основные origin:

| Среда | REST | WebSocket |
|---|---|---|
| Production | `https://api.bybit.com`, `https://api.bytick.com` | `wss://stream.bybit.com/v5/public/{spot,linear,inverse,option}`, private `wss://stream.bybit.com/v5/private`, trade `wss://stream.bybit.com/v5/trade` |
| Testnet | `https://api-testnet.bybit.com` | `wss://stream-testnet.bybit.com/v5/...` |
| Demo | `https://api-demo.bybit.com` | `wss://stream-demo.bybit.com` только для private; public берётся с production, trade WS в Demo не поддерживается |

Региональные hostname не взаимозаменяемы: `api.bybit.tr`, `api.bybit.kz`,
`api.bybitgeorgia.ge`, `api.bybit.ae`, `api.bybit.eu`, `api.bybit.id`,
`api.manepa.jp`, `api.spark-fintech.com`. EEA API ограничен функцией
подключения сторонних приложений для API broker. Список доступных Demo
endpoint находится на странице Demo Trading Service и не равен production.

WebSocket: не больше 500 новых соединений за 5 минут на IP и не больше 1000
market-data соединений на IP отдельно для Spot, Linear, Inverse и Options.
Приватные topic `execution`, `order`, `position`, `wallet` имеют all-in-one и
category-форму; их нельзя смешивать в одной подписке. Level 1 order book —
только snapshot. SBE и MMWS требуют отдельного institutional entitlement;
адрес не выводится из публичного `/v5/public`.

## Одинаковые пути

[`shared-paths.json`](../exchanges/bybit/research/contracts/shared-paths.json)
фиксирует семь method+path, описанных более чем на одной текущей странице.
`GET /v5/asset/transfer/query-account-coins-balance` документирован и в Asset,
и в P2P: это один путь. Пять `/v5/earn/advance/...` используются разными
продуктами Advanced Earn. Страницы не взаимозаменяемы: параметры и примеры
нужно брать из страницы конкретного продукта, а не из первой найденной копии.

## Runtime r10

`bybit.v5.account.account-info` принимает документированный ответ Bybit без
`retExtInfo` и `time`, сохраняя проверку полей маржинального состояния.
`bybit.v5.bot.futures-grid.get-detail` читает только заранее проверенные
идентификаторы из `bybit_bot_ids` в гранте конкретного субаккаунта. Подпись,
ответ и повторная проверка прав привязаны к этому гранту. Удаление доступа
применяется при reload, расширение требует контролируемого рестарта. Пустые
числовые поля сохраняются как сведения об отсутствии значения. Ответ Detail
сам по себе не подтверждает закрытие позиции или высвобождение средств.

Одноразовая проверка фактического субаккаунта через Gateway подтвердила
маржинальное состояние, UTA-кошелёк, позиции, активные ордера, историю
ордеров и историю исполнений. Для чтения безопасно переводимого остатка
Bybit вернул `10005`, несмотря на наличие `SubMemberTransferList`.
Контракт Detail проверен на имитации, фактического ID для запроса не было.

## Runtime r8

Добавлены подписанные чтения `bybit.v5.bot.futures-grid.validate-input`,
`bybit.v5.asset.balance.account-coin-balance` и `bybit.v5.asset.transfer.unitransfer-list`.
Допуск привязан к подтверждённому UTA read-only ключу, UID субаккаунта и его
зарегистрированного родителя. История требует подтверждённого права `SubMemberTransferList`
и точного UUID операции. Validate допускает основные параметры USDT и использует POST без
автоповтора. Параметры защитных ордеров требуют подтверждения единиц. Неоднозначные
ответы и данные вне scope скрываются. Проверки подписанных методов выполнены
на имитации. На VDS установлен r8 с выключенными private execution и writes.
Сборки Debug и Ubuntu 24.04 Release прошли по 47 тестов. Публичный
`bybit.v5.market.time` после перезапуска вернул HTTP 200 и код 0.
Предыдущие бинарники и каталог Bybit сохранены в
`/var/backups/quaxis/gateway-bybit-read.0cWRpnZ9`.

В r8 Create, Detail, Close и Universal Transfer оставались вне разрешённого набора.
Публичный контракт не установил однозначный способ обнаружить Futures Grid bot
после потери ответа Create. До подтверждения действует `BLOCKED_NATIVE_DISCOVERY`.

## Runtime r7: public reads и signed UTA reads

`python3 scripts/compile_bybit_rest.py` проверяет детерминированную генерацию
runtime JSON, trust и fixtures из [review-ledger](../exchanges/bybit/research/contracts/rest-execution-review.json)
и закреплённых страниц. `--generate` применяется после явного review.
Все семь общих маршрутов сверяются с индексом и остаются вне runtime.

Доверенный валидатор до account proof дополнительно проверяет `settleCoin`:
для [executions](https://bybit-exchange.github.io/docs/v5/order/execution) он
недопустим в spot, для [open orders](https://bybit-exchange.github.io/docs/v5/order/open-order)
в option разрешены USDT и USDC. Источник: закреплённый корпус `v5-order`
от 2026-12-18, сверка 2026-12-20.

В runtime 26 публичных чтений Market. Из них 20 новых имеют статус `READY`;
параметры, ограничения и источники перечислены в `market_review.pages`.
Шесть публичных чтений — `LIVE_VERIFIED` только для фактически выполненных
безопасных запросов global mainnet. Три исходных контракта сохранены.
`kline`, `orderbook` и `recent-trade` проверяют category-specific лимиты;
неизвестные поля запроса запрещены, цены и объёмы остаются строками.
Общий IP budget — 600/5 с. Локальный потолок 10/с не называется биржевой квотой.

Подписанные `account.account-info`, `account.wallet-balance`, `position.position`,
`order.open-order`, `order.order-list` и `order.execution` имеют статус `READY`:
descriptor, HMAC/RSA signer, UID quota (`50/s`), cursor pagination (где
документирована) и fake same-key proof есть, live-ключа в приёмке нет.
Для `retCode=10006` блокируются только UID-группы квоты исходного запроса,
включая обращения с другим ключом или IP того же UID. Публичный запрос без
UID не блокирует egress по этому коду. HTTP 403 и 429 имеют приоритет.
`query-api` — внутренний proof, не клиентская операция: ответ может содержать
идентификатор ключа. Для допуска нужен UTA read-only key (строго `readOnly=1`,
`uta=1`) и grant на proof тем же credential; ключи с `readOnly=0` отклоняются
с `ACCESS_DENIED`, операции записи не зарегистрированы. Локальный допуск времени для медленного `/v5/market/time` —
до 5 с, при этом окно Bybit `server_time + 1000` остаётся авторитетом
(`10002`). Testnet, Demo и региональные origin не активированы.
Формат ключа и команды — в [runbook](owner-acceptance.md).

Публичный WS включает 40 потоков:

- `spot`, `linear` и `inverse`: `ticker`, `public-trade`, `kline`, `price-limit`,
  `orderbook-{1,50,200,1000}`, `orderbook-rpi`, `orderbook-full`;
- `linear` и `inverse` дополнительно: `all-liquidation`, `adl-alert`, `insurance`;
- `option`: `ticker`, `orderbook-{25,100}` по символу и
  [public-trade](https://bybit-exchange.github.io/docs/v5/websocket/public/trade)
  по `base_coin`. `COMMAND_RESP` без `req_id` сопоставляется по единственной
  теме в списках успеха и отказа в рамках текущей сессии.

`publicTrade` доставляется как событие и при wire `type=snapshot`. Для
[ADL](https://bybit-exchange.github.io/docs/v5/websocket/public/adl-alert)
и [страховых пулов](https://bybit-exchange.github.io/docs/v5/websocket/public/insurance-pool)
Gateway передаёт `snapshot` и `delta` как отдельные события без замены всей
серии по одному обновлению. Обе формы ADL наблюдались 2026-12-20 на inverse.

Для [полной книги](https://bybit-exchange.github.io/docs/v5/websocket/public/full-ob)
на 2026-12-20 Gateway буферизует delta и получает снимок через общий HTTP engine.
Первый RAW — REST envelope с меткой `source=rest_snapshot` в метаданных IPC.
Только при совпадении `seq` и `u` в буфере клиент получает снимок и последующие
WS-сообщения. Разрыв `u` или `u=1` требует повторной синхронизации. Действуют
лимиты очередей и размера сообщения; слишком большой снимок не обрезается.

По [ticker](https://bybit-exchange.github.io/docs/v5/websocket/public/ticker)
и [лимитам](https://bybit-exchange.github.io/docs/v5/rate-limit) на 2026-12-20:
для spot и option ticker только snapshot. Для linear/inverse `cs` —
cross sequence, не непрерывная нумерация по символу. Локальная защита
требует растущий `cs` для delta. Бывает, что первый snapshot и delta
приходят до ACK: до подтверждения они остаются в пределах лимитов очереди
текущего канала и общего бюджета, без доставки подписчикам. При регрессии, отсутствии базы или новом
подписчике нужна ресинхронизация. Level 1 не применяет `delta`; для остальных
[глубин](https://bybit-exchange.github.io/docs/v5/websocket/public/orderbook)
и RPI новый snapshot заменяет базу, delta требует роста `u` и `seq`.
Общие лимиты всех четырёх профилей — 500 новых
соединений за 5 минут и 1000 market-data соединений на IP отдельно на
категорию. Экземпляры `WsEngine` с общим `RateLimiter` резервируют место
до подключения и освобождают после остановки, не после завершения handshake.
Между отдельными процессами общего счётчика нет.
Потолок 40 каналов и 5 контрольных сообщений в секунду локальный,
не биржевая квота. При HTTP 403 (`Throttle::blocked`) `RateLimiter::ban_live`
помечает домен `(bybit, live, egress)`: `WsEngine` закрывает только
затронутые сессии Bybit и не делает reconnect до окончания cooldown (не
затрагивая остальные биржи).
