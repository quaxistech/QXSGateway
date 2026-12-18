# BingX Bot Copy Service v4.0: доступность данных и операций

Сверка официальных открытых источников: 2026-12-18. Это входные данные для
пересмотра ТЗ от 2026-12-17. Интеграция BingX не принята; таблицы ниже
отделяют факт публикации контракта от исполнения в Gateway.

## Источники и воспроизводимость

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
- [Прежняя публикация API](https://github.com/BingX-API/docs/tree/4cf51018b3f077782f9b58d70d9470730fa54597)
  и [официальные AI Skills](https://github.com/BingX-API/api-ai-skills/tree/74472e365ab83d08734ff1e810c7e8d202687cdf)
  — дополнительные источники. Skills оборачивают операции Open API;
  их торговые примеры не запускались.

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

## Трассировка API к требованиям ТЗ

Пути в таблице начинаются с `/openApi`; источник каждой строки — OpenAPI,
а страницы портала ищутся по тому же пути или `operationId`. `DOCUMENTED`
здесь — вход для реализации: контракт обнаружен, покрытие не засчитано.
Для публичного рынка подпись и аккаунт не требуются. Приватный REST
использует `X-BX-APIKEY`, HMAC-SHA256 и timestamp; права проверяются для
конкретного продукта и аккаунта. `x-rate-limit` различает UID limits и
IP-стоимость. Число без окна в OpenAPI нельзя считать лимитом «в секунду».
Для USDT-M [VST](https://bingx.com/en/support/articles/18616973128975) есть
`https://open-api-vst.bingx.com` и отдельное бюджетирование. Это не
доказательство Demo для Spot, Copy Trade или Strategy Plaza.

| ТЗ и данные/действие | Контракт и ограничения | Gateway и проверка |
|---|---|---|
| §3.1, §6 — каталог, ID/версия, параметры, owner, running days, число копировщиков, min capital и ограничения стратегии | Для Strategy Plaza, Grid/DCA — см. продуктовую таблицу. Подписанный `GET /copyTrading/v1/{PFutures,spot}/traderDetail` (Read, 10/с UID) возвращает обзор того трейдера, которому принадлежит авторизация; `daySize=7/30/90/180` не даёт equity curve и ID бота. | `NO_DOCUMENTED_API` для discovery ботов. Метрики лидера не включать в скоринг ботов. |
| §3.1, §4.1–4.9, §4.11, §4.14 и §9 — выборка закрытых сделок, equity, история AUM и стоимость исполнения по конкретной стратегии | Trader endpoints `GET /copyTrading/v1/PFutures/{profitHistorySummarys,profitDetail}`, `/swap/trace/currentTrack` (offset ≥0, limit ≤50) и Spot `/copyTrading/v1/spot/{profitHistorySummarys,profitDetail,historyOrder}` — подписанные данные лидера, 10/с UID; у `currentTrack` право чтения Perpetual Futures. Не заменяют live историю стратегии. | `NO_DOCUMENTED_API` для необходимой истории ботов. Сверять point-in-time данные и наличие атрибуции, прежде чем строить train/OOS выборки. |
| §3.4, §4.10 — метаданные, часы, статус и торговые ограничения | `GET /swap/v2/server/time`, `/swap/v2/quote/contracts`, `/swap/v1/tradingRules`, `/swap/v1/quote/tradingSchedule`, `/spot/v1/common/symbols`. Time — 10/с IP; правила 5/10с; schedule 20/10с IP (не-криптовалютные контракты). Точность, диапазон и status проверять по полям соответствующего продукта. | `time` и `contracts` подключены к Unix IPC; `contracts` принимает официальный необязательный `symbol`. Остальные операции остаются вне первого среза: они зависят от продукта и модели исполнения. |
| §3.4, §4.10, §4.13 — рынок для детектора режима и оценки исполнения | `GET /swap/v2/quote/{ticker,bookTicker}` и `/swap/v3/quote/klines`. Свечи дают временной ряд для детектора, BBO — публичную цену сравнения в момент наблюдения. | `ticker`, `book-ticker` и `klines` подключены к Unix IPC с public read grant. Рыночные наблюдения не заменяют время сигнала, fills и атрибуцию к боту. |
| §3.4, §4.10, §4.13 — реальное время рынка | Swap public `wss://open-api-swap.bingx.com/swap-market`, `{symbol}@depth{level}@{interval}`, `{symbol}@ticker`, `{symbol}@trade`, `{symbol}@kline_{interval}`; отдельные Spot profiles. Ping/Pong и bounded GZIP; не смешивать snapshot и incremental depth. | Уже есть `bingx.swap.ws.depth5` (`depth5@500ms`), тест `gateway.ws_bingx` и безопасный public probe. Остальные потоки `DOCUMENTED`, проверять ACK/NACK, match topic, recovery и exact RAW. |
| §3.4, §4.7–4.8, §4.13–4.14 — собственные balances, equity, leverage, режимы, PnL и ордера | `GET /swap/v3/user/balance`, `/swap/v2/user/{positions,commissionRate,income}`, `/swap/v2/trade/{allOrders,openOrders,allFillOrders,fillHistory,positionHistory,marginType,leverage}`, `/swap/v1/positionSide/dual`; Spot `/spot/v1/account/balance`, `/spot/v1/trade/{myTrades,historyOrders,openOrders}`. Read; UID от 2 до 10/с по методу, плюс IP-стоимость, где объявлена. `income` — fund flow аккаунта, не отчёт по боту. | `DOCUMENTED`. Нужны проверка UID/ключа, GET-векторы, grants, точные page/time/ID boundaries, account isolation и live read-only с предоставленным доступом. |
| §3.4, §4.8, §4.13 — операции аккаунта в реальном времени | `POST/PUT/DELETE /user/auth/userDataStream` и private WS с listenKey для соответствующего продукта. Swap: `ACCOUNT_UPDATE` (в т.ч. `FUNDING_FEE`), `ORDER_TRADE_UPDATE`. WS payload не заменяет REST-книгу или доказательство принадлежности операции боту. | `DOCUMENTED`. Нужны provisioning/renewal/revoke, изоляция credential generation, reconnect + REST reconciliation; без отправки ключа в SDK. |
| §3.3, §4.7–4.8, §4.12 — fixed ratio, аллокация, поддерживаемые TP/SL, пауза, стоп, restore | UI Strategy Plaza подтверждает fixed ratio. `POST /copyTrading/v1/swap/trace/{setTPSL,closeTrackOrder}` и `/copyTrading/v1/spot/trader/sellOrder` относятся к позициям лидера (10/с UID, некоторые с IP cost 2). Остановка открытия новых позиций и закрытие позиции — разные действия. | `NO_DOCUMENTED_API` для copy lifecycle бота. Контроль риска по аккаунту не является circuit breaker самой стратегии. Управление обычными ордерами нельзя выдавать за остановку копирования. |
| §3.3, §4.8, §4.13 — защитное исполнение на собственном счёте, если оно входит в утверждённый сценарий | Swap `POST/GET/DELETE /swap/v2/trade/order`; `POST /swap/v1/trade/amend` (5/с); `POST /swap/v1/trade/closePosition` (5/с); `POST /swap/v2/trade/order/test` (5/с UID, IP cost 2). `reduceOnly` и TP/SL зависят от position mode и параметров; `clientOrderId` проверяется через чтение статуса. | `DOCUMENTED`. Нужны journal, сохранение неопределённого результата, запрет повторной отправки, signed bytes, fake/VST. Без доказанной атрибуции к копируемой стратегии или отдельного решения владельца нельзя использовать как замену её lifecycle. |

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
| `bingx.swap.market.klines` | `GET /swap/v3/quote/klines`, обязательны `symbol` и `interval`; окна `startTime`/`endTime` в мс, `limit ≤ 1440`, `timeZone` 0 или 8. `data[]` — OHLCV строками и время целым числом. | Без API-ключа, локальный ACL `read`. Тесты проверяют официальный пример, неверный timezone, превышение limit, перевёрнутое окно и общую квоту с V2. |

У всех quote-операций Gateway один IP-бюджет 500/10с, вес 1 и отдельный
**локальный** предел 1/с на операцию. Оба production REST-профиля также
используют один локальный IP-бюджет 10/с. Пределы не разделяются по
версии URL или по IPC-клиентам. Успех требует HTTP 200 и целочисленного `code=0`;
`100410` трактуется как ограничение частоты. Ответ с кодом ошибки не проходит
как успешный, даже при HTTP 200. Оригинальный `raw_json` возвращается без
пересериализации денежных чисел.

Все пять REST-чтений `bingx-2026-12-18-r7` подтверждены в production
через Unix IPC: HTTP 200, `code=0`, статус Gateway `OK`, схема пройдена.
См. [метаданные наблюдений](../exchanges/bingx/live-market-evidence.json).
В первой проверке BBO дробные цены дали `SCHEMA_MISMATCH`: локальная схема
добавляла числовую нижнюю границу, для которой валидатор требует точное
сравнение. После удаления этой недокументированной границы BBO прошёл.

На официальном `open-api-vst.bingx.com` отдельно проверены публичные
`server/time`, `bookTicker` и V3 `klines` для `BTC-USDT`: HTTP 200, `code=0`,
в обоих market-ответах пришли данные. Это прямые HTTP-наблюдения среды VST.
У пяти REST-операций Gateway используется production origin; VST не является
резервным адресом и пока не подключён к Gateway. Для authenticated account
monitoring нужны ключи соответствующего окружения и подтверждённая привязка
к UID; для private WS дополнительно нужен отдельный VST/live цикл listenKey.
`GET /openApi/v1/account/apiPermissions` описывает права текущего ключа,
но его пример не содержит UID. `GET /openApi/account/v1/apiKey/query`
принимает целевой UID и возвращает сведения о ключах; входной UID нельзя
считать доказательством личности подписавшего запрос. Пример
`GET /openApi/swap/v3/user/balance` содержит `userId`, но для USDT и USDC
показывает разные значения: по нему нельзя выводить неизменный UID для
всех валют. Контракт привязки нужно подтвердить для выбранного продукта,
account model и среды. Эти API не нужны пяти публичным чтениям.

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
отдельные события. Приватные API BingX в текущий список SDK не входят.

Гибрид без приватных web endpoints: оператор запускает/останавливает
стратегию в UI, а сервис позже сверяет официально доступное состояние
собственного аккаунта. Это ручное управление без гарантии немедленного
останова, истории стратегии или правильной атрибуции её PnL. Если BingX
предоставит машинный экспорт либо партнёрский API, до интеграции нужны
официальные контракты discovery, attribution и lifecycle, sandbox,
permissions, правила хранения и обработки ошибок. Пользовательские cookies,
браузерная автоматизация финансовых операций и обход контроля доступа
не являются частью предлагаемой инфраструктуры.
