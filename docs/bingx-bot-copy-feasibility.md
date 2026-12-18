# BingX Bot Copy Service v4.0: доступность данных и операций

Сверка официальных открытых источников: 2026-12-18. Это входные данные для
пересмотра ТЗ от 2026-12-17. Интеграция BingX не принята; таблицы ниже
отделяют факт публикации контракта от исполнения в Gateway.

## Источники и воспроизводимость

- [Точка входа docs-v3](https://bingx-api.github.io/docs-v3/#/en/info)
  перенаправляет в [актуальный API Portal](https://developers.bingx.com/api-docs/en?view=docs&id=apikey-create).
  Версия каталога `3.0.0` отделена от версии method/path. Для одной
  возможности выбирается наиболее новый действующий контракт:
  V3 для balance и klines, V2 для position history вместо V1. `GET
  /openApi/account/v1/uid` и `GET /openApi/swap/v1/positionSide/dual`
  остаются в текущем портале и не имеют опубликованной замены. Номер сам
  по себе не задаёт доступность, версию продукта или deprecation.
- [API Portal](https://developers.bingx.com/api-docs/?view=docs),
  [Changelog](https://developers.bingx.com/api-docs/?view=docs&id=changelog),
  [OpenAPI](https://developers.bingx.com/openapi.json),
  [Postman collection](https://developers.bingx.com/bingx-openapi.postman_collection.json).
  На дату сверки OpenAPI: 193 уникальных пути, 204 операции; SHA-256
  `1503ae6af3c4c735734b71966aee8410949e810cf6fc253435cc7c503ca05f3f`.
  `info.version=3.0.0` не определяет версию отдельных маршрутов.
  Спецификация охватывает USDT-M, Coin-M, Standard Futures, Spot, Copy Trade,
  Sub Account, Agent, Wallet/Fund, Wealth, Common и публикацию сигналов.
  Жизненный цикл WS и часть ограничений приведены в страницах портала
  дополнительно к OpenAPI.
  По префиксам путей: `swap` 65, `spot` 34, `cswap` 22, `copyTrading` 13,
  `wallets` 11, `agent` 9, `subAccount` 8, `account` 7, `api` 6,
  `wealth` 5, `contract` 3, `market`/`v1`/`activity` по 2,
  `user`/`content`/`social`/`fund` по 1. Путь может иметь несколько HTTP
  методов; для сопоставления используется пара method/path.
- [API FAQ](https://bingx.com/en/support/articles/18616973128975),
  [руководство](https://bingx.com/en/support/articles/18616918524175),
  [API Broker](https://developers.bingx.com/api-docs/?view=broker) и
  [документация для брокеров](https://bingx.com/en/support/articles/11257298778255).
- [Официальные AI Skills](https://github.com/BingX-API/api-ai-skills/tree/74472e365ab83d08734ff1e810c7e8d202687cdf)
  — дополнительный источник; на дату сверки это `HEAD` репозитория.
  Skills оборачивают операции OpenAPI. При разночтении сверяется карточка
  точного method/path в портале, например V2 Position History вместо
  приведённого в Skills V1. Торговые примеры не запускались.

Повторная сверка без ключа:

```sh
curl -fsS https://developers.bingx.com/openapi.json -o bingx-openapi.json
sha256sum bingx-openapi.json
jq -r '.paths | to_entries[] | .key as $path | .value | to_entries[] |
  [$path, .key, .value.operationId, .value["x-api-permission"],
   .value["x-rate-limit"]] | @tsv' bingx-openapi.json
```

Фильтры `copyTrading`, `social`, `strategy`, `grid`, `martingale`, `bot`
позволяют повторить поиск по путям. Отсутствие результата в OpenAPI само
по себе не доказывает отсутствия партнёрского API; проверяются также
страницы портала, FAQ, описания продуктов и условия доступа.

## Продукты и возможность автоматизации

| Продукт и официальный источник | Подтверждённое поведение | Открытый API и границы |
|---|---|---|
| [AI Strategy Lab / Strategy Plaza](https://bingx.com/en/support/articles/17003732357135) | В UI видны доходность live, просадка, дни работы, стиль, число подписчиков, AUM и profit share; создание, бэктест и копирование через UI. Fixed ratio пропорционален доле маржи стратегии в equity стратегии. Новая версия не мигрирует подписчиков старой. | `NO_DOCUMENTED_API` по проверенному публичному каталогу для discovery, версий, статистики и управления копированием. Наличие таблиц и графиков в UI не даёт разрешённого канала машинной выгрузки. |
| [Copy Trading Plaza](https://bingx.com/en/support/articles/14973121468815), [FAQ копировщика](https://bingx.com/en/support/articles/14463481517711) | У классического копитрейдинга есть витрина трейдеров и UI-режимы копирования; AI Master в этой витрине не доказывает тождество с API для Strategy Plaza. | В OpenAPI 13 операций Copy Trade v1: 8 Futures и 5 Spot. FAQ прямо оговаривает квалификацию лид-трейдера. Публичный список стратегий, команды запуска, аллокации, паузы и останова копирования **со стороны копировщика** в проверенной карте не найдены. |
| [Spot Grid Copy](https://bingx.com/en/support/articles/5042418864665), [Spot Grid](https://bingx.com/en/support/articles/11263074560783) | У Spot Grid документировано UI-копирование параметров и отдельный результат копировщика. В историческом руководстве share 8% при закрытии скопированной grid-стратегии. | `NO_DOCUMENTED_API` для каталога и управления экземпляром grid/copy. Spot fills и balances не содержат доказанной привязки к экземпляру бота. |
| [Futures Grid, Spot Infinity Grid и Futures Martingale (DCA)](https://bingx.com/en/bot-trading), [описания Grid](https://bingx.com/en/support/articles/11263041329167) | В UI показаны создание ботов, работающие и исторические экземпляры. Рекомендации витрины могут содержать **backtested APY**, это не live ROI. | `NO_DOCUMENTED_API` для перечисления, истории и управления экземплярами этих ботов в проверенном каталоге. OTC/TWAP и обычные биржевые ордера не воспроизводят их состояние. |
| [Signal Trading](https://bingx.com/en/support/articles/11812084706201), [Create Signal](https://developers.bingx.com/api-docs/?view=docs&id=signal-social-v1-swap-signal-post) | UI создаёт инструкцию для входящего TradingView webhook. Отдельный `POST /openApi/social/v1/swap/signal` публикует USDT-M сигнал и возвращает ссылку. | Создание сигнала требует KOL и `Signal Publishing`, 1/с и 100/день на UID. Это механизм публикации, а не запуск/пауза/остановка копирования чужого бота. Управление ключами и выдача квалификации для исследования не выполнялись. |
| [API Broker](https://developers.bingx.com/api-docs/?view=broker) | Партнёрская атрибуция и rebates за авторизованную торговлю пользователя. | Не обнаружено подтверждения привилегий на каталог Plaza, данные стратегий или команды копировщика. Нужен контракт BingX для этих операций и матрица доступов до выбора партнёрского варианта. |

Диапазон 10–32% из ТЗ не универсален. Источник AI Strategy Lab указывает
5–20% с отдельным расчётом **по каждой стратегии** и только при прибыли
копировщика. [32% объявлены для квалифицированных лидеров классического
Copy Trade](https://bingx.com/en/support/articles/12793977464335), а его
лимит выделяемой суммы не переносится на Strategy Plaza. Для сверки нужны
действующий продуктовый контракт и фактическая запись расчёта. Нельзя
уменьшать каждый прибыльный fill на процент комиссии стратегии.

В `/openApi/copyTrading/v1` опубликованы следующие 13 операций; у всех
квота 10/с на UID:

| Подсемейство | Чтения лидера | Действия лидера |
|---|---|---|
| `PFutures` | `traderDetail`, `profitHistorySummarys`, `profitDetail`, `tradingPairs` (Read) | `setCommission` (Perpetual Futures Trading). |
| `swap/trace` | `currentTrack` (Perpetual Futures Read) | `closeTrackOrder`, `setTPSL` (Perpetual Futures Trading; `setTPSL` также вес 2 по IP). |
| `spot` | `traderDetail`, `profitHistorySummarys`, `profitDetail`, `historyOrder` (Read) | `trader/sellOrder` (Spot Trading; вес 2 по IP). |

### Что доступно для каждого сценария

| Интерфейс | Каталог и параметры | История, метрики, PnL | Позиции, fills и атрибуция | Lifecycle и риск |
|---|---|---|---|---|
| AI Strategy Lab / Strategy Plaza | Каталог, детали, фильтры, конфигурация и версия подтверждены в UI. | Витринные метрики и результаты UI-бэктеста; официальный экспорт live equity, AUM history и вышедших стратегий не найден. | `My Copy Trading` показывает equity, зеркальные позиции и PnL; документированная связь strategy version → copy instance → order/fill не найдена. | UI поддерживает старт fixed ratio и параметры стратегии; OpenAPI для паузы, изменения аллокации, stop/restart и независимой проверки исхода не найден. |
| Spot Grid / Spot Infinity Grid | Параметры grid и витрина в UI; только Spot Grid Copy подтверждён как отдельная описанная функция копирования. | UI-история экземпляров и результат; публичный verified time series API не найден. | Spot balance/fills имеют ID обычных ордеров; принадлежность экземпляру grid не доказана. | UI-настройки бота не означают API управляемого lifecycle или per-bot risk limits. |
| Futures Grid / Futures Martingale (DCA) | Собственные экземпляры и параметры в Trading Bots UI; внешняя машина discovery не документирована. | История и PnL в UI; backtested APY не даёт ряд live доходностей/просадки. | Swap positions/orders/fills — данные аккаунта. Нет опубликованной гарантии поля идентификации бота. | Кнопки запуска и останова в UI. Нет подтверждённых follower API для паузы, close semantics и изменения капитала. |
| Signal Trading / Create Signal | UI-конфигурация входящего webhook; отдельная OpenAPI публикация сигнала с правом KOL. | Нет публичного API истории результатов стратегии и equity/funding/share. | Известен результат публикации сигнала, связь с fills подписчика не документирована. | Приём/публикация сигнала не предоставляют команды управления экземпляром другого бота. |
| Classic Spot / Perp Copy Trade | UI-каталог трейдеров и параметры фильтра/копирования. В API — профиль авторизованного лидера, Spot history или Swap tradingPairs. | Подписанные сводки и детализация прибыли лидера; нет доказанной follower equity curve и point-in-time universe. | `currentTrack` и Spot `historyOrder` относятся к лидеру. Нет опубликованного join для экземпляра копировщика. | Лидерские close/setTPSL/setCommission. [Perp fixed ratio](https://bingx.com/en/support/articles/15832862581785) и настройки копировщика подтверждены в UI; требуемые follower команды в OpenAPI не найдены. |
| AI Skills / публичный SDK | Обёртки тех же documented endpoints. | Набор доступен в пределах исходных прав/retention, отдельной истории ботов не добавляет. | Граница атрибуции та же, что у OpenAPI. | Торговые возможности SDK управляют обычными ордерами; follower lifecycle не появился. |
| Broker / специализированный доступ | Открытый broker reference описывает партнёрское подключение и referral/source. | Rebates и broker attribution не дают историю собственной или чужой bot strategy. | Подтверждена партнёрская атрибуция, контракт связи с copy instance не опубликован. | Дополнительные права по договору возможны; до ответа BingX нет основания проектировать такие методы. |

## Трассировка API к требованиям ТЗ

Пути в таблице начинаются с `/openApi`; источник каждой строки — OpenAPI,
а страницы портала ищутся по тому же пути или `operationId`. `DOCUMENTED`
здесь — вход для реализации: контракт обнаружен, покрытие не засчитано.
Для публичного рынка подпись и аккаунт не требуются. Приватный REST
использует `X-BX-APIKEY`, HMAC-SHA256 и timestamp; права проверяются для
конкретного продукта и аккаунта. Короткие `IP 2` / `IP 3` в `x-rate-limit`
обозначают группы, а не вес или допустимую частоту. Согласно
[официальным AI Skills](https://github.com/BingX-API/api-ai-skills/blob/74472e365ab83d08734ff1e810c7e8d202687cdf/skills/references/rate-limits.md),
прежние IP-пределы групп 2/3 сняты 2025-12-16. Это не отменяет других
ограничений сервиса и не повышает локальную квоту Gateway.
Для USDT-M [VST](https://bingx.com/en/support/articles/18616973128975) есть
`https://open-api-vst.bingx.com` и отдельное бюджетирование. Это не
доказательство Demo для Spot, Copy Trade или Strategy Plaza.

| ТЗ и данные/действие | Контракт и ограничения | Gateway и проверка |
|---|---|---|
| §3.1, §6 — каталог, ID/версия, параметры, owner, running days, число копировщиков, min capital и ограничения стратегии | Для Strategy Plaza, Grid/DCA — см. продуктовую таблицу. Подписанный `GET /copyTrading/v1/{PFutures,spot}/traderDetail` (Read, 10/с UID) возвращает обзор того трейдера, которому принадлежит авторизация; `daySize=7/30/90/180` не даёт equity curve и ID бота. | `NO_DOCUMENTED_API` для discovery ботов. Метрики лидера не включать в скоринг ботов. |
| §3.1, §4.1–4.9, §4.11, §4.14 и §9 — выборка закрытых сделок, equity, история AUM и стоимость исполнения по конкретной стратегии | Trader endpoints `GET /copyTrading/v1/PFutures/{profitHistorySummarys,profitDetail}`, `/swap/trace/currentTrack` (offset ≥0, limit ≤50) и Spot `/copyTrading/v1/spot/{profitHistorySummarys,profitDetail,historyOrder}` — подписанные данные лидера, 10/с UID; у `currentTrack` право чтения Perpetual Futures. Не заменяют live историю стратегии. | `NO_DOCUMENTED_API` для необходимой истории ботов. Сверять point-in-time данные и наличие атрибуции, прежде чем строить train/OOS выборки. |
| §3.4, §4.10 — метаданные, часы, статус и торговые ограничения | `GET /swap/v2/server/time`, `/swap/v2/quote/contracts`, `/swap/v1/tradingRules`, `/swap/v1/quote/tradingSchedule`, `/spot/v1/common/symbols`. Time — 10/с IP; правила 5/10с; schedule 20/10с IP по карточке портала (не-криптовалютные контракты). | Unix IPC: `time`, `contracts`, `trading-rules`, `trading-schedule` для Swap. Spot требует отдельного продуктового scope. |
| §3.4, §4.10, §4.13 — рынок для детектора режима и оценки исполнения | `GET /swap/v2/quote/{ticker,bookTicker,depth,trades,premiumIndex,fundingRate}`, `/swap/v3/quote/{klines,openInterest}`, `/swap/v1/market/markPriceKlines`. Свечи дают временной ряд, BBO — цену сравнения. | Unix IPC с public read grant; исходные рыночные значения сохранены. Данные не заменяют timestamp сигнала и attribution fills. |
| §3.4, §4.10, §4.13 — реальное время рынка | Swap public `wss://open-api-swap.bingx.com/swap-market`: `depth5@500ms`, `ticker`, `trade`, `kline_{interval}`, `bookTicker`, `markPrice`, `lastPrice`. Bounded GZIP и Ping/Pong. | Семь каналов в общем WS engine. IncrDepth — отдельный контракт: после reconnect требуется `action=all` на новом соединении, REST depth не даёт sequence baseline. |
| §3.4, §4.7–4.8, §4.13–4.14 — собственные balances, equity, leverage, режимы, PnL и ордера | `GET /swap/v3/user/balance`, `/swap/v2/user/{positions,commissionRate,income}`, `/swap/v2/trade/{allOrders,openOrders,allFillOrders,fillHistory,positionHistory,order,marginType,leverage}`, `/swap/v1/positionSide/dual`; Spot `/spot/v1/account/balance`, `/spot/v1/trade/{myTrades,historyOrders,openOrders}`. Read, UID до 30/с по методу. `income` — fund flow аккаунта. | `READY` для 14 production GET и четырёх VST GET, включая обе операции UID proof. Реальный подписанный ответ ещё не принят. Spot не входит в этот срез. |
| §3.4, §4.8, §4.13 — операции аккаунта в реальном времени | `POST/PUT/DELETE /user/auth/userDataStream` и private WS с listenKey. Swap: `ACCOUNT_UPDATE` (в т.ч. `FUNDING_FEE`), `ORDER_TRADE_UPDATE`/`TRADE_UPDATE`, `ACCOUNT_CONFIG_UPDATE`. WS payload не заменяет REST-книгу или доказательство принадлежности операции боту. | `DOCUMENTED`. Нужны provisioning/renewal/revoke, изоляция credential generation, reconnect + REST reconciliation; listenKey не передаётся SDK. |
| §3.3, §4.7–4.8, §4.12 — fixed ratio, аллокация, поддерживаемые TP/SL, пауза, стоп, restore | UI Strategy Plaza подтверждает fixed ratio. `POST /copyTrading/v1/swap/trace/{setTPSL,closeTrackOrder}` и `/copyTrading/v1/spot/trader/sellOrder` относятся к позициям лидера (10/с UID, некоторые с IP cost 2). Остановка открытия новых позиций и закрытие позиции — разные действия. | `NO_DOCUMENTED_API` для copy lifecycle бота. Контроль риска по аккаунту не является circuit breaker самой стратегии. Управление обычными ордерами нельзя выдавать за остановку копирования. |
| §3.3, §4.8, §4.13 — защитное исполнение на собственном счёте, если оно входит в утверждённый сценарий | Swap `POST/GET/DELETE /swap/v2/trade/order`; `POST /swap/v1/trade/amend` (5/с); `POST /swap/v1/trade/closePosition` (5/с); `POST /swap/v2/trade/order/test` (5/с UID, IP cost 2). `reduceOnly` и TP/SL зависят от position mode и параметров. Чтение по `clientOrderId` поддерживает recovery LIMIT/MARKET; для условных нужен `orderId`. | В срезе только `GET` деталей ордера. Потребность в write-контракте зависит от доказанной атрибуции или отдельно утверждённого исполнения на собственном счёте. |

`DOCUMENTED` в этом документе не является production-статусом. `ACCESS_REQUIRED`
присваивается в Gateway только после реализации и тестов при доказанном
ограничении. Неиспользуемые в данном сценарии Earn/Wealth, P2P, withdrawal,
автогенерация сигналов, TWAP, публикация стратегий и partner commission не
являются техническими зависимостями сами по себе.

### Контракты сетевого среза Gateway

| Операция | Вход / результат | Право, квота и проверка |
|---|---|---|
| `bingx.swap.market.time` | `GET /swap/v2/server/time`, без параметров; `data.serverTime` в мс. | Без API-ключа, локальный ACL `read`. Портал: 10/с на IP; Gateway: 60/мин плюс общая локальная квота. |
| `bingx.swap.market.contracts` | `GET /swap/v2/quote/contracts`, `symbol` необязателен. `data` — список контрактов. | Без API-ключа, локальный ACL `read`. Контракт поддерживает старый вызов без фильтра и проверяет wire для `symbol=BTC-USDT`. |
| `bingx.swap.market.ticker` | `GET /swap/v2/quote/ticker`, `symbol` необязателен; `data` — объект или массив. | Без API-ключа, локальный ACL `read`. Раздельные схемы успеха и ошибки. |
| `bingx.swap.market.book-ticker` | `GET /swap/v2/quote/bookTicker`, обязательный `symbol`; лучшие bid/ask и их объёмы в `data.book_ticker`, числовые лексемы доступны в `raw_json`. | Без API-ключа, локальный ACL `read`. `gateway.http_contract` проверяет точный URI и fixture с `lastUpdateId` больше `2^53`. |
| `bingx.swap.market.klines` | `GET /swap/v3/quote/klines`, обязательны `symbol` и `interval`; времена в мс. `limit ≤ 1440` для `1m` в production, `≤1000` для остальных интервалов и VST. `timeZone` 0 или 8, целое или соответствующая строка. | Без API-ключа, локальный ACL `read`. OHLCV — строки; время целым. Проверены timezone, limit, диапазон и общая квота с V2. |
| `bingx.swap.market.{depth,trades,funding-rate,premium-index}` | V2 `quote`: уровни `[price,qty]`, недавние публичные trades, ставки прошедших расчётов, текущие mark/index и время следующего расчёта. | `depth` не выдаёт sequence для IncrDepth; `trades.limit` не гарантирует точный размер выдачи; следующая ставка не выводится из settlement time. |
| `bingx.swap.market.open-interest` | V3 `/swap/v3/quote/openInterest`, массив, необязательный `symbol`. Действующий V3 указан в официальных AI Skills и проверен с фильтром и без. | Используется один V3 контракт без V2 fallback. Цена/количество не приводятся к `double`. |
| `bingx.swap.market.{mark-price-klines,trading-rules,trading-schedule}` | У этих разных семейств текущие маршруты только `/swap/v1/…`. Mark klines содержат `openTime`/`closeTime`; Trading Rules требует текущий `timestamp` без подписи; Trading Schedule без timestamp использует окно семь календарных дней UTC+8. | Правила и расписание не подменяют реальный статус исполнения. Расписание только для доступных TradFi contracts, production only. |

У всех quote-операций Gateway один IP-бюджет 500/10с, вес 1 и отдельный
**локальный** предел 1/с на операцию. Оба production REST-профиля также
используют один локальный IP-бюджет 10/с. Пределы не разделяются по
версии URL или по IPC-клиентам. Успех требует HTTP 200 и целочисленного `code=0`;
`100410` трактуется как ограничение частоты. Ответ с кодом ошибки не проходит
как успешный, даже при HTTP 200. Оригинальный `raw_json` возвращается без
пересериализации денежных чисел.

Шестнадцать публичных REST-чтений подтверждены через Unix IPC на
`bingx-2026-12-18-r9`: HTTP 200, `code=0`, статус Gateway `OK`, схема пройдена.
Семь production-операций унаследованы от r8; десять новых — depth, trades,
funding rate, premium index, V3 open interest, mark-price klines, trading rules,
trading schedule, а также VST BBO и V3 klines. Часы, BBO и свечи VST проверены
на официальном Demo origin, отдельно от production.
См. [метаданные наблюдений](../exchanges/bingx/live-market-evidence.json).
В первой проверке BBO дробные цены дали `SCHEMA_MISMATCH`: локальная схема
добавляла числовую нижнюю границу, для которой валидатор требует точное
сравнение. После удаления этой недокументированной границы BBO прошёл.

В r9 `bingx.vst.market.book-ticker` и `bingx.vst.market.klines` используют
официальный VST origin с независимыми квотами и ACL. Production и VST
не используются друг для друга как fallback.

В WebSocket торговые записи и candles проходят как события, не как
заменяемые агрегированные snapshots. Маршрутизация сверяет `dataType`
и символ внутри payload. Для `kline` поддерживаются описанный `data.K`
и наблюдаемый массив `data` с верхним `s`. Для `markPrice` поддерживаются
документированный `data.T` и наблюдаемый `data.E`. При отписке запоздалый
push не подтверждает ACK. Размеры GZIP/очередей и reconnect общие для Gateway.

Через штатный Unix IPC на production получены ACK и данные всех семи каналов
для `BTC-USDT`: `depth5@500ms`, `ticker`, `trade`, `kline_1m`, `bookTicker`,
`markPrice`, `lastPrice`. Отписка получила upstream ACK; сессия закрылась
естественно, без reconnect и overflow. Это подтверждение доставки и
маршрутизации, а не отдельный coverage-статус каталога: REST coverage не
описывает потоки. Изолированный `--probe-ws-bingx` также прошёл 7/7 с
subscribe/unsubscribe ACK и общим RAW для двух потребителей.

Непрерывный поток не должен откладывать отписку последнего клиента.
`empty_since` фиксируется при уходе потребителя, а не при каждом последующем
кадре. Регрессия проверяет, что новые сделки после unsubscribe не сбрасывают
grace timer.

### Signed REST: собственный USDT-M perpetual account

| Окружение и профиль | Операции и доказательство идентичности |
|---|---|
| Production, `swap-account` | `bingx.swap.account.{uid,balance,positions,commission-rate,income}` и `bingx.swap.trade.{order-history,open-orders,fill-history,position-history,order-info,margin-mode,leverage,position-mode,all-fill-orders}`. Обязателен grant на `bingx.swap.account.uid`: `GET /openApi/account/v1/uid`, `data.uid` — точное целое, связанное с подписавшим ключом, без UID в запросе. |
| VST, `swap-account-vst` | `bingx.vst.account.{uid,balance,positions}`, `bingx.vst.trade.open-orders`. Баланс, позиции и открытые ордера явно документируют `currency=VST`. Proof выполняется на VST origin с `bingx.vst.account.uid`: анонимный GET дошёл до `100413` (Missing API Key); успех подписанного чтения UID на VST пока есть только в тестах. |

Proof и чтение требуют совпадения `account_ref`, credential и generation.
Явный proof всегда запрашивается заново и проверяется до выдачи RAW.
Данные другого аккаунта, неправильная среда, отсутствующий proof grant и
несовпадающий UID закрывают доступ. Срез предназначен для собственного
аккаунта (`master` ссылается на тот же `id`); отдельная проверка иерархии
master/sub-account не реализована. Нельзя брать клиентский UID как proof из
`apiKey/query`. Баланс не используется как proof: AI Skills предупреждают,
что `userId` может быть замаскирован; OpenAPI показывает разные примеры
для USDT и USDC. Ни в одной среде нет fallback к замаскированному UID
или к часам и ключу другой среды.

Gateway добавляет `currency=USDT` или `VST` на маршрутах с таким параметром,
сверяет суффикс `-USDT` там, где передан `symbol`, и не смешивает profiles.
Position mode — документированное чтение режима всего perpetual-аккаунта.
Timestamp берётся из часов соответствующей среды. `recvWindow` ограничен
локально значениями 0–5000 мс. GET передаёт `X-BX-APIKEY` и подписывает
неэкранированные скалярные параметры в ASCII-порядке HMAC-SHA256 (lowercase
hex); клиент не передаёт timestamp, ключ или signature. Каждое чтение
проверяет upstream `code`, response schema и сохраняет исходный RAW. Для
109429 выключен retry: это отказ конкретного endpoint из-за серии ошибок.

Пределы UID из endpoint-документации применяются к UID независимо от ключа;
`margin-mode`, `leverage`, `position-mode` — 2/5/2 в секунду соответственно.
В каждом окружении сохраняется локальный суммарный предел 10 запросов/с
на IP, включая public reads и UID proof. Бюджеты не вычисляются из
идентификаторов IP-групп.

`fill-history` требует обе границы и `pageIndex ≥ 1`, `position-history` —
обе границы, `symbol` и `pageIndex ≥ 0`; максимальный span 7 и 90 суток
соответственно. Для `order-history` span ≤7 суток при наличии обеих дат,
для `all-fill-orders` обязательны обе даты, `symbol` и `tradingUnit`.
Основная карточка `allFillOrders` не объявляет `lastFillId` и `limit`,
хотя руководство сверки их упоминает. До подтверждения они не отправляются,
автоматический обход всей 90-дневной истории не гарантирован. Код не считает
PNL и не проводит сверку состояний после reconnect; только предоставляет
источники для такой сверки.

### Private WS: условия допуска

[Актуальные карточки портала](https://developers.bingx.com/api-docs/?view=docs&id=swap-ws-listenkey-post)
и [AI Skills](https://github.com/BingX-API/api-ai-skills/blob/74472e365ab83d08734ff1e810c7e8d202687cdf/skills/swap-ws-account/api-reference.md)
публикуют `wss://open-api-swap.bingx.com/swap-market?listenKey=…` и автоматическую
подачу account events без отправки market `sub`. ListenKey действует 60 минут;
PUT примерно каждые 30 минут. Уведомление `listenKeyExpired` само содержит
секрет и не должно попадать в RAW SDK. Документация расходится: карточки
показывают HMAC, [OpenAPI](https://developers.bingx.com/openapi.json) объявляет
`ApiKeyAuth`, curl выдачи посылает только `X-BX-APIKEY`, а curl PUT/DELETE
содержит только `listenKey`. Portal публикует 5/с на UID, Skills — 2/с.
PUT/DELETE заявляют HTTP 200 с пустым телом или `code=0`, 204 означает
отсутствие параметров, 404 — отсутствие ключа. FAQ портала указывает официальный
VST WS `wss://open-api-vst.bingx.com/swap-market`; выдача listenKey и автоматические
private pushes по этому адресу ещё не подтверждены.

Руководство портала по private WS failover уточняет: действующий listenKey
разделяется на уровне UID; POST возвращает тот же ключ и продлевает его срок,
DELETE отзывает его для всех соединений UID. Закрытие одной подписки IPC
не должно отзывать токен других клиентов. Общий broker требует для
credential-команд независимое восстановление исхода. Отдельный read-back
для утерянного ответа POST не опубликован; повторный POST — продление срока,
а не проверка статуса. Для активации нужны проверенная авторизация, учёт общей
аренды UID, безопасный исход при потерянном ответе и подтверждённое право
отзывa. После reconnect необходимы свежие balance, positions, open orders
и overlap fill history: private pushes не имеют общей последовательности.

## История, качество и возможности расчёта

- Live выборка стратегий нужна независимо от длины бэктеста. UI Lab даёт
  периоды 30/90/180 дней, 1/2 года для бэктеста, с кривой средств и
  записями сделок; это не подписанная выгрузка live-данных. Витринный ROI
  за один период не позволяет восстановить траекторию equity или MDD.
- Портал ограничивает `fillHistory` Swap последними 7 днями, до 1000
  результатов за запрос. Для отдельного `allFillOrders` руководство
  сверки указывает до 90 дней с окнами до 7 дней. `allOrders` — окно запроса
  до 7 дней; окно не равно retention. `positionHistory` — до 90 дней за
  запрос; `income` — до 90 дней по руководству сверки. Spot `myTrades` —
  последние 7 дней, лимит 500. Эти границы относятся к своему аккаунту.
- При наличии синхронного ряда equity и внешних потоков можно построить
  net return, MDD, Sharpe/Sortino/Calmar, volatility, CVaR/CDaR и корреляции.
  Для win rate, profit factor, среднего выигрыша/проигрыша, Kelly и net
  expectancy нужны однозначно закрытые сделки с аллокацией fees, funding и
  share. Одиночные fills без группировки позиции или капитал без учёта
  переводов не обеспечивают эти показатели.
- Slippage требует цены сравнения и времени решения/сигнала, стороны и
  фактических fills. Funding выплаты по account ledger — наблюдаемые;
  историческая funding rate — ставка, а не фактические расходы стратегии.
  Capacity/performance decay и устранение survivorship bias требуют
  наблюдений AUM, версии и статуса, включая ушедшие стратегии, а не текущую
  витрину. PnL аккаунта можно сверять в соответствующем API; PnL экземпляра
  копирования без проверенного ключа атрибуции нельзя обещать.

## Противоречия и решения по ТЗ

1. История «≥90 дней» не обеспечивает положительный **сопоставимый** ROI
   за 180 дней. Нужно выбрать: требовать полноценные 180 дней данных или
   отдельно утвердить политику недостаточной истории. Экстраполяция не
   считается наблюдением.
2. При `sum w = 1`, `w_i ≤ 0.05` необходимо минимум 20 допустимых
   стратегий; при `w_i ≤ 0.08` — минимум 13. Kelly caps, кластерные caps и
   turnover budget могут сделать задачу неразрешимой и при большем пуле.
   Cash и gradual deployment несовместимы с обязательной единицей только
   по стратегиям: владельцу нужно утвердить способ выражения резерва в
   ограничениях аллокатора и fallback.
3. Ежедневный быстрый контур не удовлетворяет требованию intraday
   stop/circuit breaker из §3.4. Нужны утверждённые частота, максимальная
   давность данных и семантика при потере потока, а также официальный
   lifecycle-метод для действия на уровне бота. Кнопка UI не даёт SLA.
4. Для 6–12 месяцев OOS с walk-forward нужны предшествующий training
   период, universe на дату решения, версии стратегий, fills, equity,
   funding/share и издержки без look-ahead. Account retention и UI
   backtests не покрывают этот набор. Backfill рынка подходит для
   RegimeDetector, но рынок не восполняет историю ботов.
5. Для автоматического копирования нужен официальный канал BingX с ID
   стратегии и её версии, ID экземпляра копирования, правами копировщика
   и условиями доступа к истории, атрибуции и lifecycle. Если такого
   контракта нет, владелец решает, допустим ли запуск только через UI и
   счётный мониторинг без обещания автоматического risk-stop.
6. Если выбран ограниченный сценарий мониторинга собственного аккаунта,
   нужно определить продукты, валюты расчёта, master/sub-account модель
   и раздельные read-only полномочия production/VST. Без подтверждённой
   атрибуции мониторинг не может присваивать account fills или PnL боту.

## Инфраструктурная граница и возможный гибрид

Приложение хранит в PostgreSQL время события и наблюдения, revision/version,
account alias, product, instrument metadata, equity/positions, клиентский
reference, order/fill IDs, комиссии, funding, share, переводы, журналы всех
переходов, источник и признаки пропусков. Стратегия и её copy instance
получают отдельные ключи только при официальной привязке. Базовые
PostgreSQL-компоненты библиотеки — `QXS::db` и `QXS::postgres`. Gateway
CommandJournal остаётся на SQLite. QXSLib JSON и LOG, C++23, user systemd
и Unix IPC используются со стороны приложения. Политики и биржевые
credentials остаются в gatewayd.

В родительской сборке приложение может задать
`QXSGATEWAY_ENABLE_QXSLIB_POSTGRES=ON` перед подключением Gateway, затем
связать свои targets с `QXSGateway::client`, `QXS::postgres`, `QXS::json` и
`QXS::log`. QXSLib подключается один раз, с тем же точным pin, что и Gateway.

Безопасный smoke для имеющегося `QXSGateway::client`: `Client::create`
с доверенными `Options.unix_socket` и `token_file`, затем `request` с
`Route::capabilities`, потом `Route::call` с телом
`{"request_id":"bingx-clock","operation":"bingx.swap.market.time","params":{}}`.
Требуется ACL `effect: read`. Проверять и транспортный outcome, и `status`
в JSON. Для `AsyncStream::subscribe` доступны операция `bingx.swap.ws.depth5`
с `{"symbol":"BTC-USDT"}` и `read` grant; нужны `subscribed` и `data` как
отдельные события. Для signed GET тот же SDK отправляет `Route::call` с
`account_ref`. Подключение credentials и пример проверки приведены в
[runbook](owner-acceptance.md#bingx-signed-reads).

Гибрид без приватных web endpoints: оператор запускает/останавливает
стратегию в UI, а сервис позже сверяет официально доступное состояние
собственного аккаунта. Это ручное управление без гарантии немедленного
останова, истории стратегии или правильной атрибуции её PnL. Если BingX
предоставит машинный экспорт либо партнёрский API, до интеграции нужны
официальные контракты discovery, attribution и lifecycle, sandbox,
permissions, правила хранения и обработки ошибок. Пользовательские cookies,
браузерная автоматизация финансовых операций и обход контроля доступа
не являются частью предлагаемой инфраструктуры.

## Уточнение у BingX

Официальное [API-руководство](https://bingx.com/en/support/articles/18616918524175)
направляет в [Help Center → Contact support](https://bingx.com/help).
Для продукта/договора можно попросить поддержку перенаправить запрос в
OpenAPI/Strategy Plaza или к команде [API Broker](https://developers.bingx.com/api-docs/?view=broker).
Запрос подготовлен, не отправлен:

> **Subject: Official Strategy Plaza API for follower analytics and copy management**
>
> We are evaluating an integration for a user's own BingX account. Does BingX
> provide a supported public or partner API for AI Strategy Lab / Strategy
> Plaza, spot or futures grid (including Infinity Grid), or Futures Martingale?
> Please distinguish these products from classic leader Copy Trading and from
> TradingView webhooks or the KOL Create Signal endpoint.
>
> For each available product, please provide documented REST/WS or export
> interfaces, versions and sample responses for:
>
> 1. Strategy discovery, immutable strategy/version IDs, configuration, policy
>    changes, live days, AUM, follower count, investable amounts and status,
>    including retired strategies.
> 2. Timestamped live equity/returns, drawdowns, positions and closed trades
>    with funding, fees, profit share and execution timestamps; please specify
>    pagination, retention and whether historical point-in-time universes or
>    licensed export are available.
> 3. Follower instance IDs and documented joins from each instance/strategy
>    version to the follower's orders, trades, positions, income and net PnL.
> 4. Follower-side fixed-ratio start, allocations/adjustments, prevent new
>    entries, resume, stop, and optional position close, with idempotency,
>    status/read-back and recovery semantics. Please distinguish stopping
>    copying from closing existing positions.
> 5. Eligible account types and regions, API key permissions, partner
>    onboarding, quotas, sandbox coverage and scope of any agreement.
>
> For our separate read-only USDT-M connection, please also confirm whether
> VST accepts an existing read-only key or requires a separate key,
> whether `GET /openApi/account/v1/uid` is supported on the VST origin and
> returns the exact UID associated with the submitted key, whether private
> listenKey issuance/renewal/revocation is supported in VST and on which
> origins, and whether `allFillOrders` accepts `lastFillId` and `limit` as
> described in the reconciliation guide. No trades or subscriptions need to
> be enabled on our behalf.
