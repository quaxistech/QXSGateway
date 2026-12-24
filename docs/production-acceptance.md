# Production-приёмка Bitget и Bybit

Целевой объём и нормативные проверки: [SPEC §9 и T01–T25](../SPEC.md).
Состояние релиза `QXSGateway v0.1.0` разделено на три уровня:

1. **Готовность к локальной эксплуатации публичного API (`Bitget UTA`, `Bybit V5`):** достигнута.
2. **Готовность к интеграции прикладных сервисов (`QXSAdmin`, `QXSList`):** достигнута.
3. **Готовность к полноценной торговой эксплуатации:** отложена (приватные live-ключи, торговые операции и независимый торговый аудит не активированы).

Решения владельца от `2026-12-23`:
- обязательность двух последовательных чистых независимых ревью снята только для ограниченного релиза `v0.1.0` (требования безопасности будущего торгового релиза сохраняются);
- `Bybit` signed read-only принимает строго `readOnly=1` (`readOnly=0` отклоняется с `ACCESS_DENIED`);
- `Bybit SBE/MMWS` и `FIX` исключены из обязательного scope `v0.1.0` и сохранены в перечне отложенных возможностей;
- `Bitget VIP/Lo-La`, отсутствие приватных ключей и `OAuth consent` не блокируют публичную локальную эксплуатацию.

Corpus — материал для review; `DOCUMENTED` — описанный
кандидат; `READY` — исполнение и контрактные тесты; `LIVE_VERIFIED` — успешная
фактическая проверка конкретной операции/среды. Исторический probe или
локальная allowlist не заменяют приватную или торговую приёмку.

| Требование | Контракт / тест | Пробел / внешняя зависимость | Способ проверки |
|---|---|---|---|
| Bitget REST: каталог, точные подпись/RAW, ACL, квоты (T02–08, T13, T16, T21, T25) | r26: 358 REST, 112 `LIVE_VERIFIED`, 241 `READY`, 5 `ACCESS_REQUIRED`; [review и тесты](bitget-contracts.md#проверки) | Manual Repay и Reality whitelist для пяти GET; действующий loan ID для положительного `max-renewable`; подтверждение tax-only identity | Повторный diff официального каталога, компилятор review, fixtures; затем безопасный signed IPC с существующим разрешённым доступом |
| Bitget Demo/private WS/RPC (T09–11, T17–18, T25) | 14 REST, 8 public и 7 private WS, 6 RPC в Demo; `gateway.bitget_private`, `gateway.bitget_ws_json`, `gateway.bitget_ws_review`. Live: все семь private subscribe ACK, события `account` и `position` | Отдельный Demo key; события пяти live topics и Demo private events не подтверждены. ACK не доказывает поступление данных | Fake login/ACK/NACK, reconnect и журнал; read-only Demo при ключе, записи только fake или явно разрешённый sandbox |
| Bitget SBE, VIP/Lo-La и специальные продукты (T14, T21) | 3 публичных SBE потока, официальный XML v5, `gateway.bitget_sbe`; REST institutional/custody/STP в review | Не блокирует `v0.1.0` (решение владельца). Отдельные VIP/Lo-La routes и quotas не приняты; entitlement и доступ — у провайдера | Сверить оформленные профили и условия; fixtures/изоляция и только разрешённые чтения |
| Bitget Agent Hub OAuth/private tools (T15–17) | `gateway.mcp_client`, `gateway.mcp_access`, `gateway.bitget_oauth`; discovery и пять публичных MCP операций проверены через IPC | Отсутствие OAuth consent не блокирует `v0.1.0`. Живое согласие отдельного Agentic account и схема private tools отложены | Fake OAuth/UID/revoke; затем подтверждённый private read и сводка метаданных |
| Bybit V5 REST (T02–04, T06–08, T13, T21) | [r7](bybit-api-corpus.md): 440 уникальных маршрутов, 7 пересечений исключены; три исходных и 23 генерируемых public reads; `gateway.bybit_compile` | Проверка конкретного запроса не подтверждает все категории и варианты ответа | Проверка ledger, fixtures и public probe |
| Bybit signed read-only (T05–08, T16, T25) | Account info, balances, positions, open orders, history, executions; внутренний same-key proof (`readOnly=1` строго), HMAC/RSA, `gateway.bybit_private` | Нет live evidence собственного UTA (не блокирует публичный `v0.1.0`) | Vectors, clock, quotas, ACL, signed reads при отдельном допуске |
| Bybit public JSON WS (T08–12, T21) | 40 потоков spot/linear/inverse/option, `gateway.protocol_contract`, `gateway.ws_engine`; IP-ban по egress | Реальные события зависят от рынка; полная книга требует доступного REST bootstrap | ACK/NACK, heartbeat, snapshot/delta, resync, fan-out, public probe |
| Bybit private/trade WS, SBE/MMWS, FIX (T14, T17–18, T23, T25 по применимости) | Страницы и исследовательские профили; runtime закрыт | Исключены из обязательного scope `v0.1.0` (решение владельца); сохранены как отложенные возможности | Контракт и fake fixtures до допуска; эффект подтверждать раздельно, вне live writes |
| Общая эксплуатация (T01, T10–12, T16–20, T22, T24–25) | Shared tests, `scripts/check_gateway.py`, принятые этапы 1–6, существующие BingX/Binance/Gate.io | Нет совместного production-прогона Bitget+Bybit с восстановлением и измерениями | Ubuntu, точная offline-матрица, ≥10 локальных клиентов, остановка/рестарт, отключение одной биржи, fan-out, CPU/RSS и размеры очередей, изоляция ключей |

Эксплуатационные действия для уже выданного доступа — в
[runbook](owner-acceptance.md). `gateway.secure_service` проверяет Unix IPC
двух экземпляров, условное управление и совместный fan-out на fake upstream.
Это не подтверждает SSH, GUI или production T01–T25.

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
| 2026-12-22 02:33 UTC / Ubuntu 26.04.1 LTS, публичные live origins | `gatewayd --probe-http`, `--probe-ws`, `--probe-mcp`, `bitget_agent_oauth.py metadata` | HTTP: 88/88 (`retries=0`, `pending=0`, `active=0`); WS: 72/72 потоков + Binance `time` RPC (`connections=11`, `subscribe_acks=72/72`, `unsubscribe_acks=72/72`, `nacks=0`, `reconnects=0`, `fanout=653`, `overflow=0`, `natural_drain=true`); MCP discovery `2025-11-25` OK; OAuth metadata OK |
| 2026-12-23 / Ubuntu 26.04.1 LTS, `QXSLib v0.2.1` (`d25e677`), `QXSGateway v0.1.0` | `check_gateway.py --phase all --jobs 1`; `gatewayd --probe-http`, `--probe-ws`, `--probe-mcp` | Матрица: 148/148 (Debug 47/47, Release 47/47, ASan 47/47, TSan 7/7, 0 skipped, 0 warnings); WS: 72/72 + Binance `time` RPC (`connections=11`, `subscribe_acks=72/72`, `unsubscribe_acks=72/72`, `nacks=0`, `reconnects=0`, `fanout=459`, `overflow=0`, `natural_drain=true`); MCP discovery `2025-11-25` OK; HTTP: 87/88 (`retries=0`, `pending=0`, `active=0`) — на `bitget.uta.public.annoucements` внешний upstream вернул `HTTP 200` / `00000` в новом формате `data:{list,cursor}` (нестабильно чередуется с массивом/`cTime`), зафиксировано как внешний upstream drift в backlog |
