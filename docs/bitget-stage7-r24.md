# Bitget UTA r24

База — принятый r23 `fb273ec925f31dd88c19bc3cabb7ccfed62ec1f2`: 157 offline, 64 HTTP, 15 WS/ACK, 1 Binance RPC, 19 RAW diagnostics. SPEC не изменён.

## Торговый RPC

Шесть topics: `place-order`, `cancel-order`, `modify-order`, `batch-place`, `batch-cancel`, `batch-modify`. ID `bitget.uta.ws.trade.<topic>`. Доверенные контракты используют общий приватный WS scheduler, UID proof, REST validators и rate limiter. Общая область durable command ID REST/WS предотвращает повторный dispatch при смене транспорта; конфликт идентификатора возвращает `COMMAND_CONFLICT`. Коррелированный ACK не считается доказательством выполнения сделки. Для четырёх операций place/cancel (включая batch) используется независимое чтение состояния; modify/batch-modify требуют внешней сверки. Повторная отправка неизвестного исхода запрещена. Тесты — реальный SQLite journal и общий WS engine, синтетическая сеть.

## Demo

Отдельные ID `bitget.uta.demo.*`, REST `uta-v3-demo`, WS `uta-ws-public-demo`/`uta-ws-private-demo`, окружение `demo`. REST: фиксированный `paptrading: 1`; WS: `wss://wspap.bitget.com/v3/ws/public` и `/private`. Файл credential (обычный защищённый файл владельца, без доступа группы/прочих) отличается первой строкой: `QXG-BITGET-DEMO-REST-1`. Остальные строки как у live credential. Live credential отвергается в demo и наоборот. Отдельные UID/clock/quotas/journal; нет fallback. 14 REST descriptors, 8 public WS, 7 private WS, 6 RPC. Не предполагается поддержка вывода, RPI, Reality или SBE в Demo. Применён консервативный локальный профиль WS квот, не заявленный биржей лимит. Источники: https://www.bitget.com/docs/uta/demo-trading/restapi и https://www.bitget.com/docs/uta/demo-trading/websocket .

Политика: account.profile=`uta-v3-demo`, account.environment=`demo`, additional_profiles=[`uta-ws-private-demo`]. Grants только на нужные `bitget.uta.demo.*` ID. Для проверки конкретного аккаунта требуется grant на `bitget.uta.demo.account.info`. Для восстановления ордеров — `bitget.uta.demo.trade.order-info`. Не помещать production ключ в demo-файл.

## MCP Agent Hub

`gatewayd --probe-mcp` — явная локальная диагностика discovery, без исполнения tools. Endpoint закреплён в доверенном C++ профиле. Реализованы initialize, согласование поддерживаемой редакции 2025-11-25/2025-03-26, session headers, JSON-RPC correlation, конечные SSE replies, `tools/list` со всеми страницами, bounded tool catalog, `tools/call` с локально review-approved exact descriptor и input/output validation, запрет неизвестных и изменённых tools, уведомление list_changed, close, rate limits и deadlines. Для externally acquired bearer: `--mcp-token-file /absolute/protected/file`, без пробелов и завершающего перевода строки; не передавать секрет в argv или чат. 401/403 очищают bearer и сессию. Данные не журналируются как команды. Проверено на синтетическом сервере, не на реальном Agent Hub.

Официальные источники: https://www.bitget.com/docs/uta/agent-hub и https://agent.bitget.com/mcp . Hosted endpoint подтверждён, а выдача фактических tools, версия, OAuth issuer/client/redirect/registration metadata не получены. Не придуманы OAuth endpoints или разрешения. `ai/tools.json` не содержит вымышленных review-approved tools. Browser OAuth/refresh/revoke, stateless 2026-07-28 (если требуется сервером), side-effect MCP/ACL/journal и интеграция в IPC остаются неполными. MCP probe не выполняет торговых операций. Статусы READY/LIVE_VERIFIED не выставлены без доказательств.

## Приёмка

351 REST descriptors = 337 уникальных in-scope live + 14 demo aliases; Classic switch исключён как ранее. 32 каталожных публичных Bitget потоков (24 live, 8 demo), 14 private streams + 12 RPC зарегистрированы отдельно в trusted adapter. Не смешивать счётчик public catalog с private executable contracts. Сохранены предыдущие live public probes, добавлен offline MCP test. Target: 160 offline (51*3+7), 64 public HTTP, 15 WS/ACK, 1 public Binance RPC, 19 RAW. Дополнительный локальный MCP discovery регистрирует реальный результат отдельно. Полная Stage 7 acceptance ещё не доказана: hosted tool catalog, OAuth flow, реальные demo/private entitlement и review всех статусов остаются открыты. Никаких реальных финансовых операций при тестировании.
