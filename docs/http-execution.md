# Этап 4 — общий HTTP Execution Engine (кандидат)

База: принятый этап 3, 51/51 на целевой Ubuntu; GitHub HEAD
`29370a6bbebe665e175fc8a4592bbc0462543f3a` и четыре ранее применённых
локальных пакета. QXSLib v0.1.0 не меняется. CMake подключает принятые
модули `QXS::net` и `QXS::http`; повторная приёмка всей QXSLib не нужна.

## Реализация

- `execution/rate_limiter`: независимый от JSON/transport sliding window,
  scope IP/UID/account/master_account/API key/connection. Атомарный reserve
  всех групп; ticket удерживает расход через весь DNS/TLS/transfer, complete
  запускает полное окно. Невозможность сохранить cooldown -> fail closed.
  History не сбрасывается при новом ключе; несовпадающий maximum в том же
  scope/group/window отклоняется. Лимиты количества buckets/events, no eviction
  unexpired. `acquire` для синхронного события; `reserve`/`complete` для I/O.
  CapacityClaim leases относятся к WS manager, не реализованы в rate limiter.
- `execution/http_engine`: immutable snapshot, explicit allowlist, strict
  public GET/HEAD compilation. Round-robin между principals, per-origin/global
  active limit, bounded pending/request/cache, event-driven wake, независимые
  stop/deadline и shared RAW для single-flight. Future завершится ровно один раз
  при успешном admission. Не вызывает пользовательские handlers в scheduler.
- `execution/qxs_http_transport`: один долговечный QXS::http Client, никаких
  отдельных easy/multi HTTP клиентов, никаких credentials. DNS/IP/TLS policy
  и actual peer check в QXSLib, no redirect, no decompression, exact target.
  `make_scoped_transport` только доверенный embedding / локальная TLS fixture;
  daemon probe использует исключительно `make_public_transport`.
- `execution/http_response` + `exchanges/http_policy`: strict JSON, RAW без
  пересериализации, documented code and response validation, status/diagnostic
  category, header allowlist, Retry-After seconds/IMF-fixdate, safe retry jitter.
  Binance 418/429, Bybit 403/10006, BingX frequency code 100410; unknown business
  code не retryable. Cooldown общий для exchange/environment/egress. При
  Binance 418 без Retry-After консервативный fallback 72 h (максимальная
  документированная длительность текущей шкалы ban); Bybit 403 >=10 min.
  При 403 нельзя утверждать, что причина именно rate limit.
- `server_time_ms` использует конкретное поле и единицу endpoint, midpoint
  offset/uncertainty. Не изменяет OS clock и не разрешает signed operations.
  Cache никогда не сохраняет time; в текущих 18 descriptors cache TTL не включён.

## Account / credential boundary

`QuotaContext` не содержит секретов; идентичность IP не определяется из DNS
адреса биржи или из client input. Доверенный egress alias один для текущего
live процесса. UID/master/account/key независимы. В текущем публичном
executor все расходы scope IP; private non-IP scope или write не допускается.
AccountRegistry, CredentialProvider, ACL, key rotation, signed request compiler
и session-bound auth реализуются по SPEC §11.2.1 на защищённом этапе и в
адаптерах. Private write до journal запрещён. Один daemon остаётся owner всех
shared pools. Cross-account WS multiplex допустим только с доказанной
семантикой конкретного протокола. Не создаём socket на каждую запись ключа.

## Приёмка и запуск

```
python3 scripts/check_gateway.py --phase all --jobs 1
./build/debug/gatewayd --check-catalog-set exchanges
./build/debug/gatewayd --probe-http exchanges
```

19 Debug + 19 Release + 19 ASan/UBSan + 4 TSan = 61 ожидаемый offline test.
Новые `gateway.rate_limiter` (включая TSan), `gateway.http_engine` (controlled
fake transport), `gateway.http_pool` (реальные два TLS GET на один TCP,
строгий target, exact origin, SSRF rejection; временный CA). Остальные 51 тест
сохраняются. Fake test не проверяет QXS/libcurl runtime; loopback проверяет.
Live probe выполняет 15 public GET: time, metadata, ticker по одной серии на
каждую биржу, один process/pool. Метаданные HTTP/status/attempts/new_connections/
raw_bytes, offset/uncertainty, pending и active. Успех требует probe_passed=15,
probe_total=15, pending=0, active=0, exit 0. Не печатает full RAW в терминал.
Реальный HTTP отказ, geographic restriction, TLS/DNS, schema mismatch не
маскируются. Offline catalog inspection не активирует сеть.

## Границы и решения

- На текущем этапе нет inbound listener, полномасштабного daemon dispatch,
  ACL/secrets/signing/private, production config activation, WS/FIX/MCP.
- `HttpEngine` принимает один закреплённый snapshot; совместное переключение
  активной ревизии и limiter across engines, перенос quota namespace и
  ResourceBudget integration обязательны при реализации runtime/server.
  TSan проверяет limiter, но не весь HTTP execution/JSON/QXS transport.
- Header allowlist сохраняет Binance/Gate/Bybit quota metadata. Точное
  reconciliation динамического server usage/remaining/reset и negotiated
  elevated quotas требуется на соответствующих адаптерах. Не утверждаем,
  что локальный limiter видит запросы других процессов с тем же external IP.
- QXS v0.1.0 не предоставляет selective origin teardown в общем Multi cache.
  При Bybit IP ban текущий cooldown запрещает дальнейшие запросы, idle cache
  закрывается по policy; немедленный close именно Bybit sessions требуется
  до полной приёмки адаптера. Не останавливаем остальные биржи из-за 403.
- Бюджеты retained queue 32 MiB / QXS transport 88 MiB / cache 8 MiB —
  логические, не RSS cap. Переданные future payloads принадлежат consumers,
  будут учитываться incoming server delivery queues; JSON DOM/allocator overhead
  дополнителен. Active defaults 4, 16 TCP, 4/host, 16 cache. Не фиксируем число
  аккаунтов/ключей; реальные caps и workload определяются в runtime settings.
- Signed time estimator — диагностический sample, не clock synchronizer.
  Требуются профильные signature vectors, свежесть, offset bounds, clock drift
  monitoring и auth gates до допуска private read/write. Не ставим заглушки.

## Источники проверенных wire и rate contracts

- Bitget UTA Quick Start / Market: https://www.bitget.com/docs/uta/quick-start ; https://www.bitget.com/docs/catalog/market/market-data
- Binance Spot REST: https://developers.binance.com/en/docs/products/spot/rest-api ; https://github.com/binance/binance-spot-api-docs/blob/master/rest-api.md
- BingX swap reference (официальный английский JSON corpus внутри bundle): https://github.com/BingX-API/docs/blob/main/static/js/app.e395a71d01c8ea1b13f6.js
- Bybit V5: https://bybit-exchange.github.io/docs/v5/market/time ; https://bybit-exchange.github.io/docs/v5/market/tickers ; https://bybit-exchange.github.io/docs/v5/market/instrument ; https://bybit-exchange.github.io/docs/v5/rate-limit ; https://bybit-exchange.github.io/docs/v5/error
- Gate V4: https://www.gate.com/docs/developers/apiv4/en/spot/ ; https://www.gate.com/docs/developers/apiv4/en/
- QXSLib accepted commit: https://github.com/quaxistech/QXSLib/tree/1f0703d459774571bc2e94d3539dd73ed07e4f70 (docs/http.md, include/qxs/http/client.hpp, include/qxs/net/endpoint.hpp).

Предыдущий этап принят по журналу владельца. Эта поставка проверена локально
на уровне C++23 syntax с декларациями принятой зависимости и isolated rate
limiter tests; полная целевая сборка и реальные запросы не выполнялись в
изолированном окружении. Не объявлять этап 4 закрытым до получения отчёта.

## Подтверждённая приёмка этапа 4

Целевая Ubuntu: Debug 19/19, Release 19/19, ASan/UBSan 19/19, TSan 4/4; 15/15 live HTTP reads, 0 retries, 9 новых соединений. Этап 4 принят. Общие production clock methods RateLimiter используются совместно с WS engine, исходные требования приватной авторизации и deployment не отменяются.
