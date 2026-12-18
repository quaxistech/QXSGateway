# QXSGateway — единая дорожная карта

**Дата сверки:** 2026-12-18. Этапы 1–6 приняты в зафиксированных границах.
На исходной ревизии r27 `5809073` подтверждены 166/166 offline, 64/64 live HTTP,
15/15 live WS с subscribe/unsubscribe ACK и Binance public RPC. Работы
по этапу 7 продолжаются; [контракты и открытые проверки Bitget](docs/bitget-contracts.md).
После Bitget следует целевая интеграция BingX, затем production-приёмка.
[SPEC v1.5](SPEC.md) задаёт технические требования.

## 1. Назначение и границы

Один фоновый демон `gatewayd`, клиентская библиотека C++23, административная CLI `gatewayctl`. Gateway выполняет официальные биржевые операции, передаёт исходные данные, централизует транспорт, сессии, подписи, ограничения, изоляцию доступа, обработку отказов и совместное использование публичных подписок. Локальный Unix socket по умолчанию, удалённое соединение с TLS/mTLS при явной конфигурации. QXSLib — общая библиотека; не содержит биржевой логики. Общие компоненты Gateway — C++23 libraries, daemon — их потребитель. Build-tree offline catalog доступен через QXSGateway::catalog; SDK для shared service — этап 6. Встроенный сетевой runtime не объявляется готовым и не должен обходить общий execution policy.

Не входят: торговые стратегии, аналитика, подбор трейдеров, собственная LLM, управление портфелем, историческое хранилище рынка, сайт, админпанель, пользовательские депозиты, распределённый кластер, собственные протоколы TCP/TLS/HTTP/WS, отдельный сервис на каждую биржу, непрерывный сбор документации. Технический журнал команд не является торговой базой данных. Никаких произвольных URL, недокументированных web/app API и обхода ограничений доступа.

## 2. Обязательное покрытие

Текущий релиз: полный утверждённый Bitget UTA V3 и целевой BingX для будущего BingX Bot Copy Service (ТЗ v4.0). Для BingX исследуются официальные интерфейсы целиком; реализуются документированные возможности, необходимые сервису, и их технические зависимости. Отдельно проверяются боты и стратегии, классический копитрейдинг и возможности, доступные только через UI или партнёрский доступ.

Для Bitget сохраняются все актуальные официальные операции утверждённых CEX-семейств REST, public/private WebSocket, WS RPC, SBE, hosted Agent Hub MCP/OAuth, Demo, VIP Line, Lo-La и institutional. Версия определяется официальным статусом семейства. Bitget Classic, выведенные из эксплуатации API, старые локальные MCP и устаревшие SBE-схемы не поддерживаются. Недоступность профиля требует подтверждения и не заменяет контрактную реализацию.

Полные адаптеры Binance, Bybit и Gate.io отложены до требований прикладных сервисов. Их существующие контракты и регрессии сохраняются. FIX Binance/Bybit остаётся в технической карте отложенной интеграции. Финансовая логика и PostgreSQL-хранилище будущего сервиса находятся вне Gateway; биржевой доступ сервиса — через общий SDK и IPC.

## 3. Архитектурные правила

- Один общий HTTP engine, один общий WS engine, общие очереди, admission, deadlines, cancellation, лимиты, журнал, ACL, метрики, lifecycle. Специфические механизмы в адаптерах.
- Реестр статически подключаемых адаптеров, независимых от SDK и входящего транспорта. Не проектировать универсальный плагин ABI, динамическую загрузку и скриптовый DSL. Новая биржа требует собственный каталог и регистрацию адаптера; C++ hooks только для реально различающихся механизмов.
- Идентичность запроса и подписки включает биржу, профиль/продукт, окружение, операцию, канонические параметры; приватное — дополнительно подтверждённый аккаунт и необходимые границы доступа. Никогда не разделять приватные потоки между аккаунтами. Не переключать профиль, регион, demo/live или ключ автоматически при ошибке.
- Дескриптор REST: ID, profile, method, path, параметризация (path/query/header/body и media type), encoding, auth/permissions, effect, quota costs/scopes, retry/cache rules, envelope classifier, pagination semantics, source и revision. Параметры query могут быть массивами/повторяющимися ключами, тело — не только JSON; реализовывать форматы по документации. Для path placeholders только проверенная подстановка сегментов. URL/host/протокол и служебные заголовки не задаются клиентом.
- WS: endpoint, handshake/auth, subscribe/unsubscribe, ACK/NACK, event matching, heartbeat, token renewal, reconnect/resubscribe, snapshot/delta/sequence/CRC, RPC correlation. Уникальность operation ID и адресов по фактической семантике; несколько официальных вариантов одной операции должны быть явными, а не случайными дублями.
- Общий limiter учитывает scope, несколько окон, вес запроса (в том числе вычисляемый из параметров), shared budgets REST/WS, upstream headers/reset, очереди, deadline. Не предполагать 1 запрос = 1 единица.
- Подпись формируется из точных отправляемых байтов; ключи остаются в Gateway, не в SDK или логах. Время внешнее и monotonic deadlines раздельны. Не повторять операции с возможным побочным эффектом при неопределённом исходе. Журнал фиксирует intent до отправки, состояние и reconciliation. ACL deny by default, явное разрешение account/profile/effect/operation; transfer, withdraw и управление ключами отдельно. Отзыв прав немедленно.
- RAW сохраняется без потери чисел/строк/неизвестных полей. Строгий контроль входящих параметров и wire envelope; несовпадение дополнительной response schema не скрывает и не переписывает ответ (при разрешении на его получение и в рамках лимитов); повреждённый/неполный поток не маркируется LIVE. Ошибки, delivery state и raw upstream payload отдельно. Декомпрессия с лимитом; при необходимости отдельно исходный wire payload и декодированное представление.
- Точные финансовые лексемы, integer/decimal, использование QXSLib Decimal там, где действительно нужно считать. Не округлять команды и не дублировать риск-движок биржи. Статические ограничения API — по документации; динамические данные инструмента и бизнес-валидация не превращаются в обязательную локальную торговую модель. Не угадывать отсутствующие правила.
- Каталоги неизменяемые, reload атомарный; не расширять разрешения автоматически, не применять частичный каталог. Для активных вызовов сохраняется принятая ревизия. Общий ресурсный бюджет, fairness, bounded queues, backpressure, отсутствие блокировки общего I/O из-за одного клиента.

## 4. Порядок разработки

Каждый этап закрывается работающим результатом и тестами; внутренние проверки — не самостоятельные этапы для пользователя. Не объявлять весь проект готовым по одному адаптеру.

| Этап | Результат | Условие перехода |
|---|---|---|
| 1. QXSLib | Принятая библиотека v0.2.0 | Принято; не переписывать без доказанного пробела |
| 2. Foundation | Ядро, config, lifecycle, ресурсы | Принято; регрессия принятой ревизии 30/30 на целевой Ubuntu |
| 3. Multi-exchange contracts | SPEC с пятью биржами, реестр, совместимый формат каталога, карты протоколов и источники всех пяти | Принято: 51/51 на целевой Ubuntu, общий quota contract, advanced contracts, build-tree library API; 18 REST, 5 WS, 1 RPC, 39 профилей. |
| 4. HTTP execution | Общий dispatcher, QXS HTTP connection pool, public auth gate/time hooks, атомарные квоты, retries, RAW, public REST | Принято: 61/61 offline (включая loopback TLS reuse), 15/15 live public probes пяти бирж, 9 новых соединений на 15 запросов. Private signer/ACL и selective session lifecycle остаются в соответствующих этапах. |
| 5. WS execution | Общий manager, subscriptions, heartbeat, reconnect, fan-out, integrity, gzip и session-bound/multi-account identity | Принято на целевой Ubuntu: 73/73 offline, 5/5 public snapshots с двумя потребителями, 1 public WS RPC, все subscribe/unsubscribe ACK, shared payload, 6 connections, 0 reconnects, 0 overflow, natural drain. Специфические механизмы проверяются на этапах соответствующих адаптеров. |
| 6. Secure execution + client access | Входящий Unix HTTP/WS, remote TLS/mTLS, AccountRegistry/CredentialStore/rotation, ACL, secrets, SQLite command journal, reconciliation, SDK/CLI основной API | Входящий сервис, ACL, journal-компонент и SDK/CLI подтверждены 82/82 на 84687a8. Private gate, durable intent, refresh времени и read-only recovery подтверждены 82/82 и live public probes на 397631c. Общий lifecycle provider, durable credential command, signing time refresh, fair worker/control admission и IPC conformance; итоговая приёмка фиксируется по матрице. Нет доступа по умолчанию; journal и ACL готовы до разрешения private writes. Fake exchange crash/restart и отказные сценарии, изоляция demo/live. Клиенту доступны работающие вызов/подписка/отписка |
| 7. Bitget | Полный современный UTA REST/WS/RPC + SBE + Agent Hub MCP/OAuth, профили | Все целевые контракты описаны и проверены; live safe reads, demo/fake writes; coverage. На этом этапе уже используется общее ядро |
| 8. BingX | Полное исследование API и реализация целевого scope для BingX Bot Copy Service | Трассировка ТЗ до официальных контрактов, реализации и тестов; заключение о данных стратегий, управлении копированием и границах автоматизации |
| 9. Production Acceptance | Bitget и целевой BingX одновременно, SDK/CLI, systemd, эксплуатация, восстановление, аудит | Применимая матрица T01–T25, регрессии действующих контрактов и проверка многоключевой и multi-account изоляции на целевой Ubuntu |
| 10. Дальнейшее расширение бирж | Binance, Bybit, Gate.io и другие расширения по требованиям прикладных сервисов | Объём и приоритет определяются отдельно; этап вне текущего релиза |

Этапы 4–5 — вертикальная проверка общей архитектуры на пяти реальных интерфейсах, не объявление адаптеров полностью готовыми. Общие транспортные механизмы SBE, MCP, FIX вводятся при реализации первого документированного потребителя, затем переиспользуются; отдельный движок только при реальном отличии wire protocol. Операции с побочным эффектом до этапа 6 не разрешены. Обзор официальных интерфейсов всех пяти необходим до фиксации общего контракта; детальная endpoint-level проверка выполняется до реализации соответствующего семейства. Не ждать ручного разбора всех endpoint пяти бирж перед первым рабочим public engine.

Текущие проверяемые срезы: [Bitget r26](docs/bitget-contracts.md) — 358 REST,
live/demo WS, SBE и публичный Agent Hub; [BingX r8](docs/bingx-bot-copy-feasibility.md) —
24 REST и public depth5, в том числе signed read-only собственных
perpetual-аккаунтов. Остаток этапов 7–9 включает private MCP, VIP/Lo-La,
продуктовые проверки Bitget, private WS и live-проверки BingX, а также
совместную production-приёмку. Действия при уже доступных продуктах
описаны в [runbook](docs/owner-acceptance.md).

## 5. Приёмка адаптера

Единый conformance suite: каждый адаптер проходит одни и те же общие тесты и свои официальные fixtures. Coverage учитывает каждую официальную операцию/channel/tool целевого baseline: источник, метод, профиль, права, запрос, варианты ответа и ошибки, ограничения, пагинацию, обработку неопределённого исхода, тесты. Статусы DOCUMENTED, READY, LIVE_VERIFIED, ACCESS_REQUIRED, NO_DOCUMENTED_API, DEPRECATED по SPEC; READY не означает фактический доступ. Никаких DOCUMENTED в финальном обязательном scope. ACCESS_REQUIRED только для реализованного и протестированного контракта с подтверждённой причиной отсутствия доступа. Неподтверждённое — не исполняется. Новые поля RAW не ломают совместимость транспорта. Изменения baseline — явный diff по changelog.

Проверки: Debug, Release, ASan/UBSan, TSan в поддерживаемом контуре; исключения санитайзеров явно перечислять. Fake upstream, точные signed bytes, throttling/429/time drift, TLS/DNS, stale/delta/gap, parser bounds, replay/duplicate command, restart/crash, ACL/secret leakage, per-exchange isolation. Live public read и потоки; private read при наличии ключей, demo/fake writes, production writes только по отдельному разрешению. Не ждать накопления недель истории. Не считать запрет торговой операции на конкретном аккаунте дефектом доступности всего Gateway.

Финальная приёмка: Bitget и BingX одновременно в одном gatewayd, не менее десяти локальных клиентов по T22 и сценарии одновременного fan-out, нагрузка и ограничение CPU/RSS/очередей с фактическими измерениями. Недоступность одной биржи не останавливает остальные. Отдельный тест добавления синтетического адаптера через публичные точки расширения без изменения SDK/transport. Не обещать zero loss при внешнем обрыве, exactly-once на бирже или фиксированную задержку без измерений.

## 6. Дисциплина разработки

Перед каждым изменением — указать этап, требование SPEC, ожидаемый рабочий результат и критерий приёмки. Если задача не относится к транспортной безопасности, функциональности, покрытию, надёжности или эксплуатации Gateway — исключить. Не добавлять файлы, слои и зависимости без конкретного потребителя. Не писать новый парсер документации, если официальная структура уже извлечена; не переносить в runtime исследовательские отчёты. Не считать количество схем или тестовых файлов показателем полноты API. Не реализовывать JSON Schema шире подтверждённых требований, использовать готовые библиотеки при необходимости. Оригиналы исходных данных только в необходимом объёме для coverage/fixtures; старые сборы не копировать в runtime. Не модифицировать принятую QXSLib без конкретного воспроизводимого дефекта/недостающей функции; если требуется, отдельная проверенная ревизия и обновление pin.

Формат работы: актуальный GitHub HEAD, полные изменённые файлы с путями и комментариями на русском, без патчей и пользовательских контрольных сумм, один блок команд для сборки/проверки. Не выдавать неподтверждённые тесты как пройденные. Чистая сборка только при необходимости (например, конфликт timestamps после переноса). SPEC обновлять согласованно с решением владельца и кодом; все старые противоречащие положения удалить. ROADMAP фиксирует последовательность, SPEC — нормативные технические контракты и приёмку; не поддерживать несколько расходящихся дорожных карт.

## 7. Официальные источники — начальная карта (не полный endpoint-level аудит)

- Bitget: https://www.bitget.com/docs/uta/catalog ; https://www.bitget.com/docs/uta/quick-start ; https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro ; https://www.bitget.com/docs/uta/agent-hub
- Binance: https://developers.binance.com/en/docs/catalog ; https://developers.binance.com/en/docs/introduction ; https://developers.binance.com/en/docs/products/spot/rest-api
- BingX: https://developers.bingx.com/api-docs/?view=docs ; https://developers.bingx.com/openapi.json ; https://bingx.com/en/support/articles/18616918524175 ; [сверка предпосылок ТЗ](docs/bingx-bot-copy-feasibility.md)
- Bybit: https://bybit-exchange.github.io/docs/v5/intro ; https://bybit-exchange.github.io/docs/v5/guide ; https://bybit-exchange.github.io/docs/v5/ws/connect ; https://bybit-exchange.github.io/docs/v5/rate-limit ; https://bybit-exchange.github.io/docs/v5/sbe/sbe-basic-info ; https://bybit-exchange.github.io/docs/fix-api/guide
- Gate: https://www.gate.com/docs/developers/apiv4/en/ ; https://www.gate.com/docs/developers/apiv4/ws/en/ ; https://www.gate.com/docs/developers/futures/ws/en/ ; https://www.gate.com/docs/developers/agent/en/

Источники — начальная карта. Endpoint-level инвентаризация для текущей
приёмки обязательна в полном scope Bitget и целевом scope BingX. Технические
решения и результаты промежуточных ревизий доступны в истории Git.
