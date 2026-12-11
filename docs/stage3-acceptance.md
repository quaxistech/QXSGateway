# Этап 3 — общий контракт пяти бирж: принят

Дата 2026-12-11. База: GitHub main `29370a6bbebe665e175fc8a4592bbc0462543f3a`
плюс три локально применённых пакета этапа 3. Последний пользовательский
журнал: 42/42 (13×3+3), 5 exchanges, 18 REST, 5 streams, 1 RPC, 39 protocol
profiles, 0 executable. Изменения GitHub не производились. Текущий комплект
повышает ревизии всех пяти manifests (compiled policy изменилась), не меняет
QXSLib и не удаляет исходные contracts или тесты.

## Общий контракт и библиотечная граница

- `quota_contract.hpp/cpp`: QuotaCharge, CapacityClaim, QuotaPlan и
  QuotaDefinitions. Общая validation группы по scope/window; разный weight
  допустим, различный maximum в одном окне — нет. Конфликт rate/capacity,
  дубли и нулевые значения отклоняются. `ProtocolQuotaRule` — явная связь
  action/plan/source; отсутствие действия означает unsupported, а не бесплатный
  доступ. Не limiter, не reservation, не ACL.
- `catalog.cpp`: тот же registry квот проверяет REST profile/operation и
  WS/RPC profile. REST compiler по-прежнему формирует exact weighted charges,
  WS/RPC — owned plan; независимый connection lease приобретается до connect,
  channel lease до subscribe; освобождение после доказанного disconnect/ACK.
- `advanced_contract.hpp/cpp`: bounded inspection Bitget SBE v5, Binance FIX
  SOFH, FIX role/recovery/session metadata, MCP version-aware response and
  discovery page inspection. Никакой semantic decode, сетевых вызовов,
  регистрации MCP tool по одному имени или автоматического replay FIX.
- `include/quaxis/gateway/catalog.hpp` — публичный заголовок; CMake aliases
  `QXSGateway::domain/runtime/config/catalog`, C++23 propagation; daemon/tests
  configurable. Parent project подключает Gateway до отдельного QXSLib.
  Один pinned checkout и одна библиотечная реализация. Пока build-tree API,
  не стабильный ABI, install package или embedded execution. Daemon сохраняется
  для общих соединений, подписок, квот, ключей и изоляции клиентов.

## Quota evidence

| Профиль | Документированный контракт | Консервативная local policy |
|---|---|---|
| Bitget UTA public WS | connect 300/IP/5min, simultaneous 100/IP, subscription requests 240/hour/connection, subscribe/unsubscribe 50/5s independently, ping 10/5s, max 1000 channels | 40 channels; unsubscribe также учитывается в 240/hour |
| Binance Spot JSON Streams | 5 incoming messages/s/connection, 1024 streams/connection | shared connect pool 300/5min/IP с public RPC |
| Binance Spot public RPC | connect weight 2, time weight 1; shared IP REQUEST_WEIGHT REST/RPC | 100 weight/s + 1200/min; separate control 5/s |
| Bybit V5 public spot | 500 connect/5min/IP, 1000 concurrent market-data connections/IP/category | 5 control/s, 40 channels |
| BingX swap / Gate spot | профильные wire rules, точные quotas требуют дальнейшей сверки | 10 connect/5min/IP, 8 connections/IP, 5 control/s, 40 channels |

Числа local.* — решения проекта, не официальные limits. Динамические
ceilings, reset headers, остальные endpoints/scopes и limiter clock/reserve/
release semantics проверяются в execution engines. Официальные источники:
[Bitget UTA Quick Start](https://www.bitget.com/docs/uta/quick-start),
[Binance Streams](https://developers.binance.com/en/docs/products/spot/web-socket-streams),
[Binance WS RPC](https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-api.md#rate-limits),
[Bybit limits](https://bybit-exchange.github.io/docs/v5/rate-limit),
[BingX WS](https://bingx-api.github.io/docs/#/swapV2/socket),
[Gate WS](https://www.gate.com/docs/developers/apiv4/ws/en/).

## Advanced framing and lifecycle

Bitget authoritative XML `exchanges/bitget/schemas/sbe/bitget-v5.xml`, schema
1/version 5, header 8 bytes little-endian. Template 1001 root40/group16+16;
1002 root64/no group; 1003 root16/group40. Trailing varString8. Inspector
checks version/template/root/group lengths and complete trailing data with
bounded arithmetic, no allocation based on group count. Old integration
examples of another XML version not used as fixtures. Semantic mantissa,
sequence, enum, category and symbol decoding belongs to adapter stage 7;
inspector does not declare LIVE or decode prices.

Binance FIX tag-value/hybrid/SBE roles OE/DC/MD, SOFH 6-byte little-endian
prefix, encoding 0xEB50 and 20-byte SBE header for the verified dialect.
Inspector reads total frame length, not full-message completeness. FIX
logon signature, message dictionary, sequence state/recovery, order/report
correlation and capacity/quota details require endpoint-specific implementation.
Bybit FIX4.4 OE live/testnet and reset/no-resume semantics separate; never apply
Binance layout automatically. References: [Bitget SBE](https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro),
[Binance FIX](https://developers.binance.com/en/docs/products/spot/fix-api),
[Bybit FIX](https://bybit-exchange.github.io/docs/fix-api/guide).

MCP protocol editions 2025-03-26 and 2025-11-25 (initialized), 2026-07-28
(stateless request metadata) are distinct. Actual supported edition of a
hosted CEX server is not inferred. JSON-RPC response IDs and envelopes
checked, tools/list page bounded and names unique, inputSchema object,
nextCursor checked. The original tool schema remains RAW; discovery is only
review evidence. OAuth, negotiated capability rules, transport, tool effects,
full schema validation and tool execution are adapter work. Source:
https://modelcontextprotocol.io/ ; [Agent Hub](https://www.bitget.com/docs/uta/agent-hub).

## Gate for stage 4

| Criterion | Candidate |
|---|---|
| SPEC v1.3 | All 16 sections, T01–T22 retained, T23 FIX/T24 multi-exchange/library added |
| Five adapters and trusted map | 5 immutable revisions, 39 profiles; full endpoint inventory remains stage 7–11 |
| Offline operation contracts | 18 REST, 5 WS, 1 RPC, exact wire bytes and correlation; no dispatch |
| Shared quota/advanced contract | Implemented and new regression tests |
| Library reuse | Build-tree catalog consumer test; daemon retained |
| Target matrix | 16 debug + 16 release + 16 ASan/UBSan + 3 TSan = 51 expected |

New registered tests: `gateway.quota_contract`, `gateway.advanced_contract`,
`gateway.sbe_schema`. Existing 13 tests in full profiles and three TSan tests
unchanged except revision expectations. TSan excludes JSON/catalog/launcher.
Expected CLI counts remain 5/18/5/1/39, executable 0, activated false.
The candidate does not become accepted until the target matrix passes.
No external API call, auth, trading, private subscription or production
installation is authorized. The next development stage is HTTP Execution
Engine, not a second catalog rewrite. All unimplemented endpoint-level
functionality stays in mandatory stages 4–12; no requirement is dropped.

## Подтверждённая целевая приёмка

Журнал владельца после исправления trailing whitespace SPEC: Debug 16/16, Release 16/16, ASan/UBSan 16/16, TSan 3/3; всего 51/51 без пропусков. 5 exchange sets, 18 REST, 5 WS, 1 RPC, 39 profiles. Этап 3 принят. Условия выше описывают историческую поставку. Следующий кандидат — HTTP Execution Engine, SPEC v1.4.
