# Внешняя приёмка Bitget UTA и Bybit V5

Состояние на 2026-12-19. Эти действия нужны только для подтверждения
конкретного внешнего доступа. До этой проверки независимые контракты,
разработка, fake-тесты и публикация срезов не требуют владельца.
[Матрица](production-acceptance.md) учитывает зависимости. Раздел BingX ниже
сохраняет инструкции для действующих контрактов.

## Подключение существующего доступа

На проверенном хосте нет активного `quaxis-gateway.service`, установленного
`~/.local/bin/gatewayd` и стандартной policy Gateway. Существующий Bitget
production HMAC уже подтвердил подписанные чтения; менять его для этих проверок
не нужно. Отдельные Bitget Demo, BingX и Agentic OAuth credentials не были
подключены. Файлы с исходными credentials не менялись.

1. Создать **отдельную** проверочную policy по
   [`config/access.example.json`](../config/access.example.json). Файл policy,
   ключ и локальный IPC token защищаются правами `0600` под UID демона
   (каталог `0700`). Указывать абсолютный путь к ключу; при systemd допустим
   `LoadCredential=` с путём в фактическом credential directory. Не передавать
   ключ через stdin IPC, argv, shell environment, чат или Git.
2. Использовать настоящий UID биржи, точные `exchange/profile/environment`,
   `account_ref` и существующий read-only ключ. Грант `effect: read` на
   проверяемую операцию и на её proof должен ссылаться на один `account_ref`
   и `credential`. При нескольких локальных приложениях привязать principal
   к конкретному UNIX UID и IPC token, храня в policy только SHA-256 токена.
3. Из корня репозитория запустить временный Gateway. `dir` ниже — уже
   подготовленный защищённый каталог; socket path должен быть коротким.

```bash
./build/debug/gatewayctl config validate --access "$dir/access.json" --catalog "$PWD/exchanges"
./build/debug/gatewayd --serve "$dir/access.json" --catalog-root "$PWD/exchanges" --socket "$dir/g.sock"
```

Для второго терминала (тот же `dir` и разрешённый principal):

```bash
ctl() { ./build/debug/gatewayctl --socket "$dir/g.sock" --token-file "$dir/token" "$@"; }
read_api() {
  jq -nc --arg op "$1" --arg ref "$2" --argjson p "$3" \
    '{request_id:"owner-read",operation:$op,account_ref:$ref,params:$p,timeout_ms:15000}' |
    ctl call | jq '{status,delivery,upstream_http_status,exchange_code}'
}
ctl health
ctl capabilities
```

`read_api` выводит только метаданные. Для принятого чтения нужны `OK`,
`RESPONSE_RECEIVED`, upstream HTTP 200 и success code `00000` (Bitget) или
`0` (BingX). Пустой валидный список доказывает исполнение чтения, но для
сверки history, trading events и ненулевых сумм нужны существующие записи.

## Bitget: пять `ACCESS_REQUIRED`

| Точный operation ID | Источник, требования | Доказательство Gateway |
|---|---|---|
| `bitget.uta.account.max-borrowable` | [Margin Borrow](https://www.bitget.com/docs/catalog/account/margin-borrow), GET `/api/v3/account/max-borrowable`, UTA management read, `coin`. | Подписанный REST, same-key proof, схема и UID quota; HTTP 400 / `25657`. |
| `bitget.uta.account.fixed-loan.rates` | [Fixed-Rate Borrowing](https://www.bitget.com/docs/catalog/account/margin-borrow), GET `/api/v3/account/fixed-loan/rates`, UTA management read, `coin`, необязательный `term`. | То же, fixture с точными строками ставки, 10/с UID; HTTP 400 / `25657`. |
| `bitget.uta.account.reality-fills` | [Reality Market Data](https://www.bitget.com/docs/catalog/reality/market-data#get-reality-fills), GET `/api/v3/account/reality-fills`, UTA trade read, whitelist, `symbol`. | Подписанный REST, same-key proof, схемы/квота; HTTP 400 / `40025`. |
| `bitget.uta.account.reality-orderbook` | [Reality OrderBook](https://www.bitget.com/docs/catalog/reality/market-data#get-reality-orderbook), GET `/api/v3/account/reality-orderbook`, UTA trade read, whitelist, `symbol`. | Подписанный REST, same-key proof, схемы/квота; HTTP 400 / `40025`. |
| `bitget.uta.account.reality-orderbook-segmented` | [Segmented OrderBook](https://www.bitget.com/docs/catalog/reality/market-data#get-reality-orderbook-segmented), GET `/api/v3/account/reality-orderbook-segmented`, UTA trade read, whitelist, `symbol`. | Подписанный REST, same-key proof, схемы/квота; HTTP 400 / `40025`. |

Доказательства: [review](../exchanges/bitget/research/contracts/rest-execution-review.json),
[Gateway live metadata](../exchanges/bitget/research/contracts/rest-gateway-live.json),
[контрактные тесты](../tests/unit/bitget_private_test.cpp) и
[коды Bitget](https://www.bitget.com/docs/uta/error-code/restapi).

**Manual repayment / Fixed Loan.** HTTP 400 / `25657` указывает на режим
погашения; `fixed-loan/orders` и `history-orders` уже прошли безопасную
проверку с текущим ключом. Для повторной приёмки достаточно существующего
UTA, уже находящегося в Manual Repay, с read permission и грантом
`bitget.uta.account.info` тем же ключом. Владелец может проверить наличие
режима в интерфейсе **Assets → Unified Trading Account → Borrow/Repay**,
без его изменения. Наличие Demo для fixed-loan API не подтверждено; деньги
или новый заём для проверки не нужны. `max-renewable` проверять только при
наличии уже существующего действующего займа, иначе остаётся проверенный
отказ для недействительного ID. `borrow/renew/repay` остаются fake-only.

**Reality.** В [описании Reality Fills WS](https://www.bitget.com/docs/uta/websocket/reality/public/Reality-Fills-Channel)
предписано обратиться к BD за whitelist. В API Management на странице
аккаунта проверить существующий read key; у BD уточнить entitlement UID,
ключа и нужного продукта на три REST и три WS. Публично описанного
переключателя whitelist в UI или эквивалента в Demo нет. Для данных рынка
не требуется совершить сделку, пополнить счёт или включать Write. Для WS
нужен `additional_profiles: ["uta-ws-reality"]`, `account.info` и
отдельный `read` grant на `bitget.uta.ws.reality-{fills,orderbook,orderbook-segmented}`.
У штатного Gateway на нынешнем ключе после login получено `30035` и сессия
завершена. Отсутствие событий `fills` после успешного ACK возможно: канал
не выдаёт снимок истории.

После предоставления подходящего уже разрешённого аккаунта, где alias `uta`
соответствует записи policy:

```bash
read_api bitget.uta.account.max-borrowable uta '{"coin":"USDT"}'
read_api bitget.uta.account.fixed-loan.rates uta '{"coin":"USDT","term":"30"}'
read_api bitget.uta.account.reality-fills uta '{"symbol":"RAAPLUSDT","limit":"1"}'
read_api bitget.uta.account.reality-orderbook uta '{"symbol":"RAAPLUSDT"}'
read_api bitget.uta.account.reality-orderbook-segmented uta '{"symbol":"RAAPLUSDT"}'
printf '%s\n' '{"type":"subscribe","request_id":"reality-1","operation":"bitget.uta.ws.reality-orderbook","account_ref":"uta","params":{"symbol":"RAAPLUSDT"}}' |
  timeout 45s ./build/debug/gatewayctl --socket "$dir/g.sock" --token-file "$dir/token" subscribe |
  jq -c '{type,status,subscription_id}'
```

## Bitget Demo: private REST, WebSocket и RPC

Официальные [REST](https://www.bitget.com/docs/uta/demo-trading/rest-api) и
[WS](https://www.bitget.com/docs/uta/demo-trading/websocket) требуют KYC и
отдельного Demo API key. Путь: **Sign in → Demo mode → Personal Center →
API Key Management**. Если ключ уже есть, достаточно подключить его с
подходящим read permission. Только если Demo-приёмка нужна и ключа нет,
владелец может выдать Demo read-only key с разрешённым egress IP. Реальное
пополнение не требуется. Формат [Bitget HMAC](bitget-contracts.md#приватные-чтения-подпись-и-identity)
с заголовком `QXG-BITGET-DEMO-REST-1`. Профиль `uta-v3-demo`, окружение
`demo`, для WS дополнительный профиль `uta-ws-private-demo`. Подписка
требует `bitget.uta.demo.account.info` и grant на нужный WS ID тем же
credential. Пример с alias `uta-demo`:

```bash
read_api bitget.uta.demo.account.info uta-demo '{}'
printf '%s\n' '{"type":"subscribe","request_id":"demo-1","operation":"bitget.uta.demo.ws.order","account_ref":"uta-demo","params":{}}' |
  timeout 45s ./build/debug/gatewayctl --socket "$dir/g.sock" --token-file "$dir/token" subscribe |
  jq -c '{type,status,subscription_id}'
```

Все семь private topics заведены в каталоге Demo; официальный WS reference
подтверждает private origin, но не публикует отдельной таблицы поддержки
событий по Demo. Событие требуется сверх ACK:

| Topic | Когда может появиться событие | Статус Demo |
|---|---|---|
| `order` | Изменение состояния ордера. | Проверить подписку и наблюдение за существующей Demo-активностью; подтверждения нет. |
| `fill` | Исполнение Demo-ордера. | ACK отдельно от fill; подтверждения нет. |
| `fast-fill` | [Обычное исполнение UTA](https://www.bitget.com/docs/uta/websocket/private/Fast-Fill-Channel); strategy и copy fills исключены контрактом. | Проверить у Bitget поддержку Demo; обычный `fill` сам по себе ничего не доказывает о `fast-fill`. |
| `strategy-order` | Переход состояния условного ордера поддерживаемого типа. | Уточнить допустимые Demo-сценарии; подтверждения нет. |
| `adl-notification` | [Попадание в очередь ADL или исполнение ADL](https://www.bitget.com/docs/uta/websocket/private/ADL-Notification-Channel). | Официальный триггер/фикстура Demo не найдены; нужен официальный ответ или воспроизводимый sandbox event. |

Для каждого ID `bitget.uta.demo.ws.<topic>` сначала проверять login и ACK.
Для вызова RPC необходим отдельный Demo write grant и отдельный сценарий с
виртуальными активами; production trades для доказательства события не нужны.
Обычная production signed проверка получает `account` и `position`; пять
перечисленных каналов в ней подтвердили ACK без событий.

## Bitget: профили с отдельным доступом

- **VIP Line / Lo-La.** [UTA Quick Start](https://www.bitget.com/docs/uta/quick-start#vip-line-domain-name)
  описывает URL и обращение к BD/RM. Если договор уже есть, запросить у
  менеджера, какие из VIP Line, Lo-La High-Speed, Lo-La High-Availability
  и SBE включены, egress allowlist, затрагиваемый UID/ключ, общие и отдельные
  квоты, поддерживаемые REST и WS routes. В обычной API Management проверить
  текущий read key; менять уровень или покупать доступ для теста не нужно.
  Demo соответствия не объявлено. Профили VIP/Lo-La ещё не зарегистрированы,
  поэтому команды приёмки Gateway для этих адресов пока нет.
- **Institutional Loan / Risk Unit.** [Официальное описание](https://www.bitget.com/support/articles/12560603836687)
  указывает Pro1+, KYB, заявка через менеджера или `institutional@bitget.com`;
  UTA Advanced Mode и разрешённые subaccounts для Risk Unit, Demo и master
  не могут быть участниками. Если продукт уже подключён, владелец сверяет
  Risk Unit с менеджером и использует существующий management-read key
  master для `read_api bitget.uta.ins-loan.risk-unit uta '{}'` и
  `bitget.uta.account.info` в том же scope. Для `loan-order` нужна
  действующая связь ключа и аккаунта/продукта по
  [контракту](https://www.bitget.com/docs/catalog/institutional-loan/loan);
  нет необходимости брать заём только для проверки. REST evidence есть в
  review, фактическое принятие продуктом не подтверждено.
- **Custody / STP / Stock+.** Определять доступ отдельно по
  [Custody](https://www.bitget.com/docs/catalog/custody/custody),
  [STP group](https://www.bitget.com/docs/catalog/stp-group/uta-account-stp-group)
  и [Stock+](https://www.bitget.com/campaigns/bitget-stock-plus). Custody требует
  существующей привязки программы хранения; проверять
  `read_api bitget.uta.custody.binding-info uta '{"custodyChannel":"osl"}'`
  (подставить уже подключённого провайдера) только с management read.
  Для STP master UTA management read:
  `read_api bitget.uta.account.stp-groups uta '{}'`; пустой список допустим,
  создавать группу ради теста не нужно. Stock+ требует отдельной проверки
  доступности продукта по юрисдикции и правам; ни открытие брокерского счёта,
  ни торговля не являются условиями локальных тестов. Demo не подтверждён.
- **Tax-only.** [Tax Records](https://www.bitget.com/docs/catalog/tax/tax-records)
  и [Tax Filing API](https://www.bitget.com/taxes-api). Использовать
  существующий отдельный tax-only key по инструкции продукта; сначала
  проверить, доступен ли `bitget.uta.account.info` тому же ключу. Нельзя
  заменить этот proof более сильным ключом. Demo не подтверждён. При
  принятом proof можно читать `bitget.uta.tax.records` c
  `bizType: "SPOT"`, `startTime` и `endTime` в мс строками для имеющегося
  интервала. Если proof недоступен, нужна документированная альтернативная
  привязка tax key к UID; это также программная граница.

## Bitget Agent Hub

Здесь API key не нужен. По [инструкции Bitget](https://www.bitget.com/support/articles/12560603894122)
согласие оформляется на [Agentic Account OAuth](https://www.bitget.com/account/center/agent-subaccount-oauth):
пользователь входит, выбирает или создаёт Agentic account и одобряет доступ.
Публичные metadata проверяются без входа:

```bash
python3 scripts/bitget_agent_oauth.py metadata --issuer https://agent.bitget.com/oauth
```

Для выделенного OAuth-теста оператор использует существующий public OAuth
client и его зарегистрированный порт (`--client-id`, `--port`), либо явно
согласует `--register` (DCR). `login`, `refresh` и `revoke` принимают одинаковые
`--issuer https://agent.bitget.com/oauth --file "$dir/bitget-agent.json"`;
`login` дополнительно принимает `--uid` Agentic account. Bundle пишется
атомарно и не выводится; revoke проверять только на согласии выделенного
тестового клиента. В публичной части не нужно вносить деньги, а отдельной
Demo среды OAuth официально не найдено. Этот lifecycle проверен на fake
сервере. Вход владельца сам по себе не завершает интеграцию: ещё нужны
проверенные private selectors и способ подтвердить Agentic UID; preview,
confirmation и reconciliation для write также не готовы.

## Bybit signed reads

Использовать ключ основного или subaccount UTA на global mainnet
(строго **Read-Only**, `readOnly=1`; ключи с `readOnly=0` отклоняются с
`ACCESS_DENIED`). Testnet, Demo и
региональные hostname пока не активированы: не подменять ими `api.bybit.com`.

Файл credential, права `0600`, четыре LF-строки для HMAC:

```text
QXG-BYBIT-V5-LIVE-1
HMAC-SHA256
<API key>
<API secret>
```

Для RSA вторая строка — `RSA-SHA256`, после ключа — unencrypted RSA PEM.
Не передавать материал через argv, чат, Git или логи. В policy: `exchange`
`bybit`, профиль `v5`, окружение `live`, `uid` равен Bybit `userID`.
Для subaccount `master` — внутренний id основного аккаунта. Одному
credential нужны read grants на `bybit.v5.account.account-info`,
`bybit.v5.account.wallet-balance`, `bybit.v5.position.position`,
`bybit.v5.order.open-order`, `bybit.v5.order.order-list`,
`bybit.v5.order.execution` и guard `bybit.v5.user.apikey-info`.
Последний ID не вызывается клиентом и не возвращает payload: Gateway
сверяет `userID`, `readOnly=1`, `uta=1`, `isMaster` и `parentUid`.

```bash
read_api bybit.v5.account.account-info bybit-live '{}'
read_api bybit.v5.account.wallet-balance bybit-live '{"accountType":"UNIFIED","coin":"USDT"}'
read_api bybit.v5.position.position bybit-live '{"category":"linear","settleCoin":"USDT"}'
read_api bybit.v5.order.open-order bybit-live '{"category":"linear","settleCoin":"USDT"}'
read_api bybit.v5.order.order-list bybit-live '{"category":"linear","limit":20}'
read_api bybit.v5.order.execution bybit-live '{"category":"linear","limit":20}'
```

До предоставления ключа эти операции остаются `READY`. Успешный ответ
через IPC нужен для `LIVE_VERIFIED`; synthetic fixtures его не заменяют.

Для проверки нового ключа на VDS используется отдельный одноразовый запуск
`gatewayd --inspect-bybit-key FILE --catalog-root DIR`. Он читает время Bybit
и подписывает только `GET /v5/user/query-api`. Результат с UID, связанным
родителем и флагами разрешений сохраняется в закрытом каталоге оператора.
Оригинальный ответ биржи и ключ не выводятся. Перед проверкой фиксированного
набора чтений передать оба подтверждённых UID через `--bybit-subaccount` и
`--bybit-parent`. При расхождении UID дальнейшие запросы отклоняются.

Одноразовый запуск может использовать зашифрованный credential systemd с
разрешениями записи на бирже, поскольку команда не поднимает listener и
отправляет только фиксированные GET. Действующая политика демона для
подписанных чтений сохраняет требование `readOnly=1`. Метаданные одноразовой
проверки не подтверждают приёмку через IPC.

## BingX signed reads

Использовать существующий ключ с правом **Read**:
[User Center → API Management](https://bingx.com/en/accounts/api).
Проверить [API FAQ](https://bingx.com/en/support/articles/18616973128975);
если ключа нет и нужна конкретная live-проверка, создать только read-only
с egress allowlist, после обычной идентификации/проверки безопасности BingX.
Для чтений собственного аккаунта регистрация Broker, особый уровень
аккаунта, торговля и депозит не нужны. Для VST сначала выяснить, подходит
ли уже имеющийся ключ в Demo, и какой UID ему соответствует.
Поддержка отдельных ключей на VST не предполагается автоматически.

Материал BingX хранится тремя LF-строками: маркер среды, API key, secret.
Production `QXG-BINGX-SWAP-REST-1`, профиль `swap-account`, `live`;
VST `QXG-BINGX-SWAP-VST-1`, профиль `swap-account-vst`, `demo`.
Каждому аккаунту в локальной policy присваивается собственный `id` с
`master`, равным этому `id`, отдельный alias и credential record.
Proof production — `bingx.swap.account.uid`, VST — `bingx.vst.account.uid`.
Штатная проверка с alias `bingx-live` и `bingx-demo`:

```bash
read_api bingx.swap.account.uid bingx-live '{}'
read_api bingx.swap.account.balance bingx-live '{}'
read_api bingx.swap.account.positions bingx-live '{"symbol":"BTC-USDT"}'
read_api bingx.vst.account.uid bingx-demo '{}'
read_api bingx.vst.account.balance bingx-demo '{}'
read_api bingx.vst.trade.open-orders bingx-demo '{}'
```

В r8 signed REST проверен офлайн через Unix IPC и SDK с fake upstream;
точный `data.uid` должен подтвердиться на официальной среде. Запрос
без ключа к UID route VST получил `100413`; этот ответ не подтверждает
доступность подписанного вызова. В r9 через Gateway подтверждены публичные
VST-часы, BBO и V3 klines. Private WS ещё требует listenKey lifecycle и
восстановления после разрывов.
Запрос в официальную поддержку об API ботов, атрибуции и follower lifecycle
[подготовлен](bingx-bot-copy-feasibility.md#уточнение-у-bingx), не отправлен.
