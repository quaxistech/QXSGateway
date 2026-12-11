# WebSocket Execution Engine — этап 5

## Назначение

Один центральный менеджер для пяти бирж, а не пять WS clients. Сохраняет
проверенный каталог и принятый HTTP engine. Не является входящим сервером,
авторизацией или готовым биржевым SDK. Все private profiles и event/delta
channels без проверенного bootstrap/continuity hook остаются закрыты.

- `execution/ws_engine.*`: lifecycle, реестр, multiplexing, fan-out,
  потребители, квоты, heartbeat и reconnect, public RPC.
- `execution/ws_transport.hpp`, `qxs_ws_transport.*`: внутренний контракт,
  один QXS::websocket Client, bounded callback mailbox, DNS/TLS/WS через QXSLib.
- `execution/ws_codec.*`: zlib gzip decode, CRC и output bound, без повторной
  сериализации JSON. Не хранит compressed wire bytes в baseline.
- `execution/rate_limiter.*`: общие live clock methods HTTP/WS, retirement
  только завершённого connection scope, immutable IP/UID histories.

Публичный build-tree target `QXSGateway::websocket`, заголовок
`<quaxis/gateway/websocket.hpp>`. Владелец передаёт тот же `shared_ptr<RateLimiter>`
в HTTP и WS. Встроенный caller доверенный; `principal` не заменяет ACL.
Физические connection capacity leases принадлежат одному WS manager. Не
запускать несколько независимых менеджеров на один quota scope без координации.

## Сессия и потоки

Session key: exchange + полный проверенный protocol profile. Один immutable
snapshot, public/live/no auth. RPC endpoint не смешивается со stream endpoint.
Канал: operation ID + canonical symbol. Один subscribe для одинаковых
потребителей, multiple channels по совместимому socket. При полном socket
создаётся следующий в пределах capacity. Потребитель получает opaque ID,
проверяемый вместе с доверенным principal. `state()` и `next()` неблокирующие
относительно I/O (берут короткий mutex); чужой ID отклоняется.

ACK не означает LIVE; после ACK — SYNCING, после валидного snapshot — LIVE.
Новый consumer ждёт следующий полный snapshot. Все consumers получают одну
shared immutable RAW строку, отдельные bounded queues. При overflow конкретный
consumer отключается с `RESYNC_REQUIRED`, его очередь очищается. После
последнего consumer — grace, unsubscribe, lease освобождается только после
matching ACK или stopped. Idle session закрывается после тайм-аута. При
разрыве старые кадры не маршрутизируются; queues сбрасываются, новый epoch
и sequence=1 после нового ACK + snapshot. Quiet market становится STALE,
но не является основанием для закрытия живого транспорта. Не заявляется
поддержка delta reconstruction, order book CRC или lossless replay.

## Heartbeat и квоты

| Профиль | Heartbeat |
|---|---|
| Bitget UTA | text ping 30 s; pong 10 s local deadline |
| Binance Spot | RFC6455 Ping/Pong в Beast/QXSLib; rollover 23 h 50 min |
| BingX swap | server Ping (gzip/text), text Pong; bounded gzip |
| Bybit V5 spot | JSON ping 20 s; pong 10 s local deadline |
| Gate spot | RFC6455 Ping/Pong в Beast/QXSLib |

QXSLib automatic reconnect = 0. Gateway резервирует connect и каждый
application send, удерживает до completion. Неподтверждённое освобождение
capacity запрещено. Backoff с jitter, stable reset после 60 s и нового snapshot,
максимум 8 попыток по умолчанию. RPC public time: unique ID, correlation,
absolute deadline, no replay; 429/418 conservative cooldown с документированным
retryAfter где доступен. Локальный Binance application ceiling 2/s оставляет
headroom под protocol control; QXSLib не даёт hook для exact quota admission
автоматического Ping/Pong. Точный контроль всех таких кадров ещё требуется
для полной адаптерной приёмки. Не утверждаем абсолютное соблюдение всех квот
сверх реализованных контрактов. Данные профилей и лимиты не подменены.

## Лимиты и выполнение

16 sessions, 40 channels/session, 512 consumers, 128/principal, 16 queued
packets/consumer, 1 MiB message/consumer, 16 MiB logical consumer bytes,
512 events/8 MiB transport mailbox. QXSLib собственные bounded queue/DNS/IO
limits действуют дополнительно. Это не строгий общий RSS cap. Два потока:
QXS I/O и scheduler, не по потоку на consumer. Mailbox notifications будят
scheduler сразу; до 25 ms периодический wait только для timers/quotas,
idle wait до 1 s. Parsing и gzip выполняются scheduler, не сетевым callback.
Mailbox overflow -> fail-closed весь текущий engine, transport drain и явные
ошибки; не скрывать сообщения. Shutdown закрывает admission и abort/drain
QXS transport, освобождает leases после подтверждённого stop. QXS DNS drain
может зависеть от системного resolver. Не использовать io_context::stop вместо drain.

## Тестирование

- `gateway.ws_codec`: exact JSON, malformed/truncated, trailing/multi-member,
  bounded inflate, compressible oversized data.
- `gateway.ws_engine`: два consumers одного upstream stream, multiplex двух
  symbols, ACK vs LIVE, shared exact RAW, principal isolation, independent
  slow consumer overflow, reconnect/new epoch, old session reject, RPC ID,
  unsubscribe ACK/idle close. Fake transport тестирует actual manager.
- `gateway.ws_transport`: реальный loopback WSS, temporary CA, два сообщения
  одного TLS socket, exact binary echo, scoped origin, public loopback deny,
  stop/drain, HTTP 403 upgrade rejection с сохранением стадии и статуса. Python fixture не production implementation.
- `gateway.ws_bingx`: TLS failure и задержанный stopped, capacity recovery,
  stale generation, gzip Ping/Pong, ACK/snapshot, два consumers, независимый
  Binance stream, NACK/invalid gzip и drain.
- Расширен `gateway.rate_limiter`: shared live clock concurrent reservation,
  retirement и сохранение IP budget, запрет retirement pending ticket.

Последний проверенный комплект: 73/73 offline test cases (23 Debug, 23 Release,
23 ASan/UBSan, 4 TSan), 15/15 live HTTP, 4/5 live streams + RPC OK. Текущий
комплект исправляет подтверждённый ACK envelope и расширяет регрессии
внутри существующих тестов; capture-поставка e01f8e0 прошла 73/73 offline.
Счётчик остаётся 73, требуется повторная сборка и проверка r6.
Отдельно `gatewayd --probe-ws exchanges`: 5 public snapshots, по 2 consumers
на поток, matching shared payload, 5 unsubscribe ACK и public Binance time RPC.
Ожидается 6 connections (5 streams + separate RPC) без reconnect, но фактические
показатели выводятся честно. Никаких ключей/ордеров, нет listener. Full target
build и реальные запросы требуют проверки на целевой машине.

## Диагностика неполной live-приёмки BingX

Прежний probe завершился `PROBE_TIMEOUT`, `CONNECTING`, `last_status=OK`.
Это не подтверждает ни отказ конкретной стадии DNS/TCP/TLS/upgrade, ни
невалидность прежнего subscription topic. QXSLib v0.1.0 уже предоставляет
`Event.stage`, `error`, `peer_close_code`, `http_status`, `generation`;
Gateway теперь сохраняет эти поля, классифицирует отказ и не сбрасывает
предыдущий failure при повторном CONNECTING. HTTP status 0 означает отсутствие
доступного ответа. Bounded trace (512 записей) содержит session/profile/generation,
причины connect/close/send/ACK/NACK/snapshot/heartbeat/quota и числовые ошибки;
перезапись старых записей учитывается счётчиком. Не выводятся raw messages,
URL, headers, error.message(), close reason или credentials. `CONNECTING` event
не означает завершение DNS; `open` означает успешный upgrade.

Журнал следующей проверки подтверждает шесть успешных BingX Upgrade (101),
admission subscribe, затем malformed_stream_frame / SCHEMA_MISMATCH, без ACK,
NACK, snapshots или quota denials. Остальные четыре потока и RPC прошли;
natural_drain=true, sessions=0. Ошибка generic:125 следует после protocol_error
и не доказывает первичную сетевую проблему. Следующий isolated probe на
commit e01f8e0 воспроизвёл шесть успешных Upgrade и получил шесть ACK,
каждый с соответствующим ID. Первый фактический decoded RAW:

```json
{"id":"1","code":0,"msg":"","dataType":"","data":null}
```

Прежний classifier считал присутствующий пустой topic несовпадающим,
закрывал соединение до snapshot. Исправление r6 допускает этот конкретный
вариант ACK, не меняет snapshot routing, timeout, quota, gzip или transport.
В регрессии проверяется точный captured subscribe ACK и синтетический
unsubscribe ACK той же формы; фактический unsubscribe и snapshot ещё
не получены, поэтому полной live-приёмки пока нет.

Контракт BingX r6: тот же официальный public endpoint, topic
`BTC-USDT@depth5@500ms` с явно документированным интервалом. Старый JS bundle
указывает `BTC-USDT@depth5`, но содержит другой пример response dataType.
Дополнительный официальный reference согласует request и response topic с
интервалом. Не используется fallback к другим topic/endpoint; старая форма
не доказана неверной. ACK по точному string ID, integer code=0,
отсутствующему/пустому/совпадающему topic и отсутствующему/null data.
Ненулевой integer code остаётся NACK. Snapshot только с matching dataType,
code=0, положительным ts и проверенными asks/bids. ACK без snapshot не LIVE.
Gzip и server Ping/client Pong остаются обязательными; квоты и тайм-ауты
не увеличиваются для обхода ошибки.

Полная приёмка требует 5/5 shared streams, per-operation subscribe ACK,
snapshot, unsubscribe ACK, отсутствие NACK и mailbox overflow, RPC OK и
естественный drain (sessions/channels/consumers/queued bytes=0 до shutdown).
`acceptance_passed` отражает именно эти проверки. При отказе отдельный
`./build/debug/gatewayd --probe-ws-bingx exchanges` проверяет BingX с двумя
потребителями; RPC в этой диагностике не запускается. Не считать изолированный
probe заменой полной проверки. Для установления точного контракта предусмотрен
явный диагностический режим:

```bash
./build/debug/gatewayd --probe-ws-bingx exchanges --capture-public-frames
```

Decorator существующего WsTransport сохраняет первые 12 TX/RX записей,
не более 16 KiB исходных байтов на запись. При превышении лимита выдаются
метаданные без частичного кадра; bounded gzip decode выполняется после
shutdown/join. JSON RAW сохраняется строкой, непарсируемые байты — hex.
TX означает попытку передачи, не ACK. Доступен только trusted public/live/no-auth
BingX swap-ws-public с фиксированным endpoint; обычный daemon и общий probe
RAW не выводят. Сбор записей не меняет транспорт, validation, quota или LIVE.
Тест `gateway.ws_bingx` проверяет запрет private/foreign origin, exact bytes
и bounded capture; `gateway.catalog_cli` проверяет запрет других CLI режимов.
Если сеть недоступна, фиксировать стадию и
ошибку, не утверждать успешную live-приёмку.

## Официальные источники

- Bitget UTA Quick Start: https://www.bitget.com/docs/uta/quick-start
- Binance Spot: https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-streams.md
- Binance RPC: https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-api.md
- BingX swap V2: https://bingx-api.github.io/docs/#/swapV2/socket (официальный docs bundle); дополнительный reference https://bingx-api.github.io/api-ai-skills/
- Bybit: https://bybit-exchange.github.io/docs/v5/ws/connect
- Gate: https://www.gate.com/docs/developers/apiv4/ws/en/
- QXSLib v0.1.0: docs/websocket.md и include/qxs/websocket/client.hpp,
  pinned commit 1f0703d459774571bc2e94d3539dd73ed07e4f70.
