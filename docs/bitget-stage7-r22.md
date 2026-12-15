# Bitget Stage 7 — r22 candidate

База: принятый r20 (`0a4b9144b41a9e3f7e6dd0f5a19102946977c3c9`). r21 не опубликован: 154/154 offline, 64/64 HTTP, 15/15 first stream frames, 1 public RPC, но 9/15 unsubscribe ACK. После запроса unsubscribe books50 получен malformed_stream_frame, разорван общий JSON-сеанс. Исходный кадр не записан: точное нарушение провайдера неизвестно.

## Реализация

- После идентификации точного маршрута подписки в стадии unsubscribe запоздавшие data frames не валидируются и не выдаются потребителю; ACK/NACK обрабатываются отдельно. Ошибочные данные активной подписки остаются ошибкой. Нельзя считать data frame подтверждением отписки.
- Зарегистрированы отдельные доверенные private WS contracts `bitget.uta.ws.account`, `position`, `order`, `fill`, `fast-fill`, `strategy-order`, `adl-notification`. Источник: захваченные официальные примеры в `exchanges/bitget/research/contracts/protocols.json` (индексы 21,24,25,30,32,33,34) и https://www.bitget.com/docs/uta/quick-start .
- Login: существующий credential parser, HMAC/RSA, подписанный timestamp в миллисекундах, подтверждённое серверное время, `GET/user/verify`. ACK обязателен. REST account.info с тем же ключом до открытия сокета; preflight неблокирующий, с использованием общего control reserve. Локальные консервативные proof claims: uta_mgt для account, uta_trade для остальных; реальное entitlement провайдера требует проверки. Не предполагается, что login подтверждает UID. Сеансы изолированы по аккаунту/credential. Quiet channels переходят в LIVE по ACK без синтетической выдачи данных, отсутствие событий не является stale. Snapshot channels ждут реального snapshot.
- Для доступа к private WS требуется `uta-ws-private` в additional_profiles, явный read grant на конкретную операцию и на `bitget.uta.account.info` с тем же credential. Никаких автоматических разрешений или реальных приватных операций в приёмочных командах.
- Публичные каталог и REST revision не изменены относительно r21. Private WS зарегистрированы в отдельном доверенном реестре исполнения; в manifest public stream count не включены.

## Приёмка

Локальные native suites и Python suites в delivery/native-harness; настоящий QXSLib, mock transport, SQLite journal. Проверены официальные примеры, HMAC, UID proof, pending/denied admission, разделение UID, совместная подписка и unsubscribe drain. Production service/private_ws проверены syntax-only; полная интеграция daemon, live private WS и sanitizers здесь не запущены. Целевая матрица остаётся 154 offline, 64 HTTP, 15 WS, 1 RPC, 19 RAW diagnostics; все ACK обязательны. Исправление live r21 требует подтверждения новой приёмкой. Публикация после успешных проверок.

## Граница

Stage 7 OPEN: 15 REST (keys, P2P, Tax, Agent), private trading WS RPC, MCP/OAuth и дополнительные протокольные/entitlement проверки. Classic switch вне UTA-only scope, не реализован. Не меняются SPEC, QXSLib, статусы REST или критерии приёмки. Не считать регистрацию private WS доказательством реального исполнения у провайдера.
