# Протокольные контракты — этап 3

> Исторический отчёт соответствующей поставки этапа 3. Числа тестов и ограничения ниже относятся к её ревизии. Актуальный нормативный документ — [SPEC v1.3](../SPEC.md), текущий кандидат — [stage3-acceptance.md](stage3-acceptance.md).

## Назначение

Один неизменяемый Revision хранит REST, проверенные протокольные профили, WS
подписки и WS RPC. Общая публикация MultiStore выполняется CAS. Невалидный
протокольный документ отклоняет весь кандидат. ResolvedStream и ResolvedRpc
удерживают owning shared_ptr конкретной ревизии. Существующий REST compiler
не переписывается. QXSLib v0.1.0 остаётся принятой зависимостью.

## Формат и границы доверия

manifest.json указывает protocols.json. Профили, подписки и RPC перечислены в
трёх обязательных массивах profiles, streams, rpcs. Источник доверия — C++
protocol_policy.cpp: JSON может подтвердить зарегистрированный набор, но не
назначить URL, auth, heartbeat или wire codec. Произвольные поля, дубли,
неполный набор, чужие id, topic/method отклоняются. REST и stream/RPC id не
пересекаются. Синтетический адаптер тестов может иметь пустой protocol trust.
Пока изменения набора/семантики протокольных профилей через reload запрещены,
совместимое обновление REST сохраняет неизменные протокольные контракты.
Новые профили и диалекты требуют review, изменения статической регистрации
и перезапуска, не динамического исполнения кода из JSON.

Protocol задаёт транспортный класс; FrameEncoding отделяет JSON, gzip, SBE,
FIX tag-value и гибрид. SessionAuth, Environment, Access и Heartbeat задают
классификацию, не реализацию аутентификации. Endpoint для FIX описан внутренним
представлением tcp+tls://host:port, не HTTP URL. Provisioned MMWS Bybit
имеет только известный path; отсутствующий host не выдумывается. Demo и
live разделены. Наличие профиля не разрешает соединение или операцию.
39 профилей в этом наборе — не число всех официальных интерфейсов пяти бирж.

## Проверяемые контракты публичных операций

| Биржа | Operation ID | Семантика |
|---|---|---|
| Bitget | bitget.uta.ws.ticker | UTA spot ticker, args, event/arg ACK; snapshot |
| Binance | binance.spot.ws.book-ticker | combined stream, SUBSCRIBE/UNSUBSCRIBE, string id; best bid/ask snapshot |
| BingX | bingx.swap.ws.depth5 | gzip public swap, dataType, reqType, string id; depth5@500ms snapshot |
| Bybit | bybit.spot.ws.ticker | spot tickers, req_id, op, success; snapshot |
| Gate | gate.spot.ws.ticker | spot.tickers, payload, event, numeric id, UTC time; update |
| Binance | binance.spot.ws.time | separate anonymous RPC session, method time, string id, integer serverTime, weight 1 |

При подготовке WS обязательны ровно symbol и доверенный StreamContext.
Request id положителен и не превышает 2^53-1 (локальное консервативное
ограничение). ASCII формат символа ограничен в зависимости от диалекта;
поддержка иных символов не объявлена. Gate получает положительный timestamp
от менеджера. Binance использует combined endpoint /stream и lower-case
символ в topic, а response проверяется по stream и data.s. Bitget UTA
использует instType/topic/symbol; Classic не используется. Для BingX
первичный опубликованный JS docs содержит несовпадающий пример dataType
в таблице ответа. Дополнительный официальный API reference описывает
явный интервал `BTC-USDT@depth5@500ms` и совпадающий response topic.
Ревизия BingX r6 сохраняет этот вариант без автоматического fallback.
Для snapshot проверяются code=0, точный topic, положительный ts и массивы
bids/asks (до пяти пар непустых строк). На e01f8e0 фактический успешный
subscribe ACK содержал string id, code=0, msg="", dataType="", data=null.
В ACK r6 допускается отсутствующий/пустой/совпадающий topic и
отсутствующий/null data, при точном string id и integer code=0.
Неверный непустой topic, иной тип topic или non-null data не являются ACK.
NACK с ненулевым целочисленным code сохраняет прежнюю классификацию.
Пустой topic не допускается для маршрутизации snapshot. Старый вариант без интервала не объявлен недействующим;
переход не является доказательством причины первоначального CONNECTING timeout.
На commit 2fc0d38 фактически подтверждены subscribe ACK, snapshot и
unsubscribe ACK BingX r6; все пять публичных потоков прошли live probe.

PreparedStream и PreparedRpc владеют всеми байтами и identity. Классификатор
работает после строгого JSON parse и декомпрессии, не меняет RAW. Проверяется
маршрутизация и минимальный envelope, не полная схема биржевого payload.
ACK/NACK не означают исполнение ордера или LIVE. RPC классификация отдельно
от подписок; time не принимает params/credentials, успех требует положительный
целочисленный serverTime. RPC error не является решением о retry.
Большинство fixtures синтетические; регрессия ACK BingX r6 воспроизводит
фактическую структуру ответа, захваченную при публичном live probe e01f8e0.

## Официальные источники и профильные отличия

- Bitget: https://www.bitget.com/docs/uta/quick-start ; https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel ; https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro ; https://www.bitget.com/docs/uta/agent-hub . Text ping/pong, публичный/приватный UTA, SBE и Agent Hub. Точные login timestamp units требуют review конкретного контракта.
- Binance: https://developers.binance.com/en/docs/products/spot/web-socket-streams ; https://developers.binance.com/en/docs/products/spot/web-socket-api ; https://github.com/binance/binance-spot-api-docs/blob/master/web-socket-api.md#check-server-time ; https://developers.binance.com/en/docs/products/spot/sbe-market-data-streams ; https://developers.binance.com/en/docs/products/spot/fix-api . Control ping/pong, 24h lifecycle, request weight, SBE требует ключ Ed25519; FIX OE/DC/MD и три документированных режима ports 9000/9001/9002. Публичный RPC не смешивать с private RPC даже при совпадающем адресе.
- BingX: https://bingx-api.github.io/docs/#/swapV2/socket ; https://github.com/BingX-API/docs . Английские разделы Swap V2 в опубликованном JS bundle: connect, gzip, heartbeat, subscribe/unsubscribe, depth. Серверный Ping и клиентский Pong; private listenKey только от доверенного session manager. Дополнительный официальный reference: https://bingx-api.github.io/api-ai-skills/ .
- Bybit: https://bybit-exchange.github.io/docs/v5/ws/connect ; https://bybit-exchange.github.io/docs/v5/websocket/public/ticker ; https://bybit-exchange.github.io/docs/v5/websocket/trade/guideline ; https://bybit-exchange.github.io/docs/v5/sbe/sbe-basic-info ; https://bybit-exchange.github.io/docs/fix-api/guide . JSON ping, подписки по продуктам, отдельно trade RPC, MMWS SBE provisioned paths и FIX live/testnet.
- Gate: https://www.gate.com/docs/developers/apiv4/ws/en/ ; https://www.gate.com/docs/developers/agent/en/ . WS control ping/pong, числовой id, spot.tickers, RPC, SBE, MCP. Не считать CEX MCP инструментами wallet DEX.

## Что ещё не реализовано и не разрешено

Ни одного сетевого подключения, подписки, реального RPC, торговой команды,
использования ключей или ACL. SBE/FIX/MCP пока профили: нет декодеров, session
state machine, OAuth/discovery, schema negotiation или проверенных операций
этих протоколов. Нет полной инвентаризации, private WS login и trade RPC.
До исполнения необходимо проверить текущие per-session и IP quotas, shared
REST/WS weights, connection/reconnect budgets, heartbeat deadlines,
expiry/rollover, schema versions. RPC weight 1 не заменяет общую IP quota.
Не применять локальные REST quotas как биржевые WS ограничения.

Этап 5 должен связывать кадр с epoch, pending command, session и профилем.
Bitget ACK без id требует сериализации pending по tuple; не сопоставлять по
случайному порядку. Не выставлять LIVE после одного ACK. Ограничить gzip
до и после декомпрессии, проверить integrity, sequence/gap, stale и fan-out.
Классификаторы являются закрытыми C++ wire-диалектами; новые диалекты требуют
расширения реализации и fixtures, а не произвольных шаблонов в JSON.

Полная синхронизация SPEC v1.3 с исходным v1.2 остаётся незакрытой.
Нормативный SPEC.md не заменяется сокращённым документом. ROADMAP сохраняет
12 этапов и точный статус. Это описание фактической текущей реализации.

## Проверка

После переноса полных файлов в проект: python3 scripts/check_gateway.py
--phase all --jobs 1. Ожидается 13 тестов Debug, Release и ASan/UBSan, 3 TSan,
всего 42. TSan по-прежнему исключает JSON-зависимые модули. CLI check-catalog-set:
5 exchanges, 18 documented_operations (REST), 5 documented_streams,
1 documented_rpc, 39 protocol_profiles, 0 executable_operations, activated=false.
