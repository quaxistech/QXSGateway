# Production-приёмка Bitget и Bybit

Целевой объём и нормативные проверки: [SPEC §9 и T01–T25](../SPEC.md).
Исходная точка 2026-12-19: `main` / `origin/main` `314b821`, чистое дерево.
Приёмка открыта. Corpus — материал для review; `DOCUMENTED` — описанный
кандидат; `READY` — исполнение и контрактные тесты; `LIVE_VERIFIED` — успешная
фактическая проверка конкретной операции/среды. Production-активация
дополнительно требует настроенного демона, явной policy и приёмки применимых
критериев. Исторический probe или локальная allowlist её не заменяют.

| Требование | Существующий контракт / тест на исходной точке | Пробел / внешняя зависимость | Способ проверки |
|---|---|---|---|
| Bitget REST: каталог, точные подпись/RAW, ACL, квоты (T02–08, T13, T16, T21, T25) | r26: 358 REST, 112 `LIVE_VERIFIED`, 241 `READY`, 5 `ACCESS_REQUIRED`; [review и тесты](bitget-contracts.md#проверки) | Manual Repay и Reality whitelist для пяти GET; действующий loan ID для положительного `max-renewable`; подтверждение tax-only identity | Повторный diff официального каталога, компилятор review, fixtures; затем безопасный signed IPC с существующим разрешённым доступом |
| Bitget Demo/private WS/RPC (T09–11, T17–18, T25) | 14 REST, 8 public и 7 private WS, 6 RPC в Demo; `gateway.bitget_private`, `gateway.bitget_ws_json`, `gateway.bitget_ws_review`. Live: все семь private subscribe ACK, события `account` и `position` | Отдельный Demo key; события пяти live topics и Demo private events не подтверждены. ACK не доказывает поступление данных | Fake login/ACK/NACK, reconnect и журнал; read-only Demo при ключе, записи только fake или явно разрешённый sandbox |
| Bitget SBE, VIP/Lo-La и специальные продукты (T14, T21) | 3 публичных SBE потока, официальный XML v5, `gateway.bitget_sbe`; REST institutional/custody/STP в review | Отдельные VIP/Lo-La routes и quotas не приняты. Entitlement, egress и доступ к продуктам — у провайдера | Сверить оформленные профили и условия; fixtures/изоляция и только разрешённые чтения |
| Bitget Agent Hub OAuth/private tools (T15–17) | `gateway.mcp_client`, `gateway.mcp_access`, `gateway.bitget_oauth`; discovery и пять публичных MCP операций проверены через IPC | Живое согласие отдельного Agentic account, подтверждённая response schema и путь Agentic UID; preview/reconciliation private writes открыты | Fake OAuth/UID/revoke; затем подтверждённый private read и сводка метаданных |
| Bybit V5 REST corpus/review и публичное исполнение (T02–04, T06–08, T13, T21) | Corpus: 457 записей REST в индексе, 440 уникальных method+path, 7 общих маршрутов; r4: `DOCUMENTED` `time`, `tickers`, `instruments`, отдельная public allowlist/probe; `gateway.multi_catalog`, `gateway.http_contract` | Нет детерминированного runtime-review за пределами исходных контрактов; покрытие рыночных чтений и selective teardown при IP-ban неполные | Закрепить решения review и fixtures, проверить генерацию, deny/RAW/errors, безопасный probe на назначенном origin |
| Bybit signed read-only (T05–08, T16, T25) | В corpus есть auth/clock/headers и модели окружений; signer/runtime trust отсутствуют | Нет same-key proof, read-only credentials live/Testnet/Demo не предоставлены | Независимые HMAC/RSA vectors, exact GET/POST bytes через fake transport, clock/rate/errors, ACL/UID; затем signed read-only в каждом доступном окружении |
| Bybit public JSON WS (T08–12, T21) | Один runtime spot ticker; corpus: 55 тем; `gateway.protocol_contract`, `gateway.ws_codec`, `gateway.ws_engine` | Остальные каналы, category-specific квоты и непрерывность delta ещё предстоит проверить | Fake ACK/NACK, heartbeat, gap/bootstrap/fan-out; безопасные открытые потоки на проверенных origins |
| Bybit private/trade WS, SBE/MMWS, FIX (T14, T17–18, T23, T25 по применимости) | Страницы и исследовательские профили; runtime закрыт | Wire/session/ACL и доступ; для MMWS выданный host/schema, для FIX provisioned профиль. Решение владельца: оставить SBE/MMWS и FIX вне обязательной приёмки или включить конкретные профили T14/T23 с предоставленным доступом | Контракт и fake fixtures до допуска; эффект подтверждать раздельно, вне live writes |
| Общая эксплуатация (T01, T10–12, T16–20, T22, T24–25) | Shared tests, `scripts/check_gateway.py`, принятые этапы 1–6, существующие BingX/Binance/Gate.io | Нет совместного production-прогона Bitget+Bybit с восстановлением и измерениями | Ubuntu, точная offline-матрица, ≥10 локальных клиентов, остановка/рестарт, отключение одной биржи, fan-out, CPU/RSS и размеры очередей, изоляция ключей |

Эксплуатационные действия для уже выданного доступа — в
[runbook](owner-acceptance.md). Ни один production T01–T25 не засчитывается
по этой исходной инвентаризации. После неё Bybit r6 добавил review/compiler,
шесть публичных чтений и offline-контракт двух signed UTA reads; это не
закрывает матрицу целиком.

## Выполненные сверки

| Дата UTC / среда | Проверка | Фактический результат |
|---|---|---|
| 2026-12-19 / официальный Bitget UTA catalog | `bitget_documentation.py --refresh`, CLI с TLS и проверкой robots.txt | 19 групп, 349 записей / 345 уникальных routes, diff `added=[]`, `changed=[]`, `removed=[]` относительно r26 |
| 2026-12-19 / локальная Ubuntu 26.04.1 LTS | `compile_bitget_rest.py` и `audit_bitget_contracts.py` | Сошлись закреплённые review/артефакты и 698 схем; 36 известных противоречий в примерах источника, 0 структурных ошибок схем |
| 2026-12-19 / официальный Agent Hub, публичные metadata | `bitget_agent_oauth.py metadata --issuer https://agent.bitget.com/oauth` | Подтверждены resource, issuer, authorization code/PKCE S256, public client, refresh и revoke metadata. Consent, tokens и private tools не вызывались |
| 2026-12-19 / опубликованная Bybit V5 документация | Pre-upgrade order history и trade history | Обе страницы всё ещё указывают окончание поддержки `category=spot` в августе 2026. Наличие страниц не подтверждает доступность; spot остаётся выключенным |
| 2026-12-19 01:54 UTC / Ubuntu 26.04.1 LTS, публичные live origins пяти бирж | `gatewayd --probe-http exchanges`, Bybit r5 | 68/68, 0 retries, 0 pending/active после прогона. Все шесть Bybit запросов: `OK`, `RESPONSE_RECEIVED`, HTTP 200 / `retCode=0`; три новых проверены для `spot/BTCUSDT` |
| 2026-12-19 01:56 UTC / Ubuntu 26.04.1 LTS, временный Unix IPC | `gatewayctl call` шести публичных Bybit operations, global `api.bybit.com` | Все шесть: `OK`, `RESPONSE_RECEIVED`, HTTP 200 / `retCode=0`. Приватных payload нет |
| 2026-12-19 / локальный fake upstream | `gateway.bybit_private` | Независимые HMAC-SHA256 hex и RSA-SHA256 Base64 vectors, exact GET query и POST JSON bytes, отказ testnet/write/неопределённого времени, same-key UID proof, изоляция credential и отсутствие RAW при ошибке proof. Live signed read не выполнялся: ключ не предоставлен |
| 2026-12-19 02:36 UTC / Ubuntu 26.04.1 LTS, публичные live WS | `gatewayd --probe-ws exchanges` | 37/37 потоков и Binance `time` RPC, 37 subscribe/unsubscribe ACK, 0 reconnect, 0 sessions после drain. Bybit spot `ticker`, `public-trade` и `orderbook.1`: ACK, snapshot и unsubscribe ACK. У `public-trade` 15 локальных отказов квоты контрольных сообщений; это не отказ биржи и не потеря ACK. Heartbeat в этом коротком окне не наблюдался |
