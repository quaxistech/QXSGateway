# QXSGateway — единая дорожная карта

**Дата сверки scope:** 2026-12-23. Этапы 1–6 приняты в зафиксированных границах.
Решением владельца выпущен релиз `QXSGateway v0.1.0` на базе `QXSLib v0.2.1`
(`d25e677e8cef78e8b44e9b5658808e13611fd334`) с разделением трёх уровней
готовности: локальная эксплуатация публичного API (достигнута), готовность к
интеграции прикладных сервисов `QXSAdmin`/`QXSList` (достигнута), торговая
эксплуатация (отложена). Требование двух последовательных чистых независимых
ревью снято только для ограниченного локального релиза `v0.1.0`; требования
безопасности будущего торгового релиза сохраняются. Bybit signed read-only
принимает строго `readOnly=1`; `Bybit SBE/MMWS` и `FIX` исключены из
обязательного scope `v0.1.0` (остаются в отложенном backlog). Отсутствие
приватных ключей, OAuth consent и `Bitget VIP/Lo-La` не блокируют локальную
публичную эксплуатацию. Локальная совместимость с
[QXSAdmin](docs/secure-execution.md#qxsadmin) входит в общий API v1.
[SPEC v1.6](SPEC.md) задаёт технические требования; исполнение фиксируется в
[матрице production-приёмки](docs/production-acceptance.md).

## 1. Назначение и границы

Один фоновый демон `gatewayd`, клиентская библиотека C++23, административная CLI `gatewayctl`. Gateway выполняет официальные биржевые операции, передаёт исходные данные, централизует транспорт, сессии, подписи, ограничения, изоляцию доступа, обработку отказов и совместное использование публичных подписок. Локальный Unix socket по умолчанию, удалённое соединение с TLS/mTLS при явной конфигурации. QXSLib — общая библиотека; не содержит биржевой логики. Общие компоненты Gateway — C++23 libraries, daemon — их потребитель. Build-tree offline catalog доступен через QXSGateway::catalog; SDK для shared service — этап 6. Встроенный сетевой runtime не объявляется готовым и не должен обходить общий execution policy.

Не входят: торговые стратегии, аналитика, подбор трейдеров, собственная LLM, управление портфелем, историческое хранилище рынка, сайт, админпанель, пользовательские депозиты, распределённый кластер, собственные протоколы TCP/TLS/HTTP/WS, отдельный сервис на каждую биржу, непрерывный сбор документации. Технический журнал команд не является торговой базой данных. Никаких произвольных URL, недокументированных web/app API и обхода ограничений доступа.

## 2. Обязательное покрытие

Текущий production-срез: утверждённый Bitget UTA и Bybit V5 (§9.9 SPEC):
публичные рыночные REST/WS и подписанные REST-чтения собственного UTA.

Для Bitget сохраняются все актуальные официальные операции утверждённых CEX-семейств REST, public/private WebSocket, WS RPC, SBE, hosted Agent Hub MCP/OAuth, Demo, VIP Line, Lo-La и institutional. Версия определяется официальным статусом семейства. Bitget Classic, выведенные из эксплуатации API, старые локальные MCP и устаревшие SBE-схемы не поддерживаются. Недоступность профиля требует подтверждения и не заменяет контрактную реализацию.

Действующие контракты BingX, Binance и Gate.io сохраняются и тестируются.
Дальнейшие задачи BingX Bot Copy Service остаются в §9.8 SPEC и
[карте BingX](docs/bingx-bot-copy-feasibility.md). Bybit SBE/MMWS и FIX
неактивны до решения владельца о scope и подтверждения доступа и wire-контрактов.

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
| 1. QXSLib | Принятая библиотека v0.2.1 (`d25e677`) | Принято; добавлен опциональный `Failure::http_status` при `response_body_limit` / `response_header_limit` |
| 2. Foundation | Ядро, config, lifecycle, ресурсы | Принято; регрессия принятой ревизии 30/30 на целевой Ubuntu |
| 3. Multi-exchange contracts | SPEC с пятью биржами, реестр, совместимый формат каталога, карты протоколов и источники всех пяти | Принято: 51/51 на целевой Ubuntu, общий quota contract, advanced contracts, build-tree library API; 18 REST, 5 WS, 1 RPC, 39 профилей. |
| 4. HTTP execution | Общий dispatcher, QXS HTTP connection pool, public auth gate/time hooks, атомарные квоты, retries, RAW, public REST | Принято: 61/61 offline (включая loopback TLS reuse), 15/15 live public probes пяти бирж, 9 новых соединений на 15 запросов. Private signer/ACL и selective session lifecycle остаются в соответствующих этапах. |
| 5. WS execution | Общий manager, subscriptions, heartbeat, reconnect, fan-out, integrity, gzip и session-bound/multi-account identity | Принято на целевой Ubuntu: 73/73 offline, 5/5 public snapshots с двумя потребителями, 1 public WS RPC, все subscribe/unsubscribe ACK, shared payload, 6 connections, 0 reconnects, 0 overflow, natural drain. Специфические механизмы проверяются на этапах соответствующих адаптеров. |
| 6. Secure execution + client access | Входящий Unix HTTP/WS, remote TLS/mTLS, AccountRegistry/CredentialStore/rotation, ACL, secrets, SQLite command journal, reconciliation, SDK/CLI основной API | Входящий сервис, ACL, journal-компонент и SDK/CLI подтверждены 82/82 на 84687a8. Private gate, durable intent, refresh времени и read-only recovery подтверждены 82/82 и live public probes на 397631c. Общий lifecycle provider, durable credential command, signing time refresh, fair worker/control admission и IPC conformance; итоговая приёмка фиксируется по матрице. Нет доступа по умолчанию; journal и ACL готовы до разрешения private writes. Fake exchange crash/restart и отказные сценарии, изоляция demo/live. Клиенту доступны работающие вызов/подписка/отписка |
| 7. Bitget | Полный современный UTA REST/WS/RPC + SBE + Agent Hub MCP/OAuth, профили | Все целевые контракты описаны и проверены; live safe reads, demo/fake writes; coverage. На этом этапе уже используется общее ядро |
| 8. Bybit | V5: review-ledger и детерминированная компиляция REST; безопасные публичные и подписанные чтения; публичные JSON WS | Endpoint-level coverage, exact signing и окружения, ACK/NACK, heartbeat, snapshot/delta/recovery, квоты и live safe evidence |
| 9. Production Acceptance | Bitget и Bybit одновременно, SDK/CLI, systemd, эксплуатация, восстановление, аудит | Применимая матрица T01–T25, регрессии действующих контрактов и проверка многоключевой и multi-account изоляции на целевой Ubuntu |
| 10. Дальнейшее расширение бирж | Дальнейший BingX Bot Copy Service, Binance, Gate.io и дополнительные продукты Bybit | Объём и приоритет определяются отдельно |

Этапы 4–5 — вертикальная проверка общей архитектуры на пяти реальных интерфейсах, не объявление адаптеров полностью готовыми. Общие транспортные механизмы SBE, MCP, FIX вводятся при реализации первого документированного потребителя, затем переиспользуются; отдельный движок только при реальном отличии wire protocol. Операции с побочным эффектом до этапа 6 не разрешены. Обзор официальных интерфейсов всех пяти необходим до фиксации общего контракта; детальная endpoint-level проверка выполняется до реализации соответствующего семейства. Не ждать ручного разбора всех endpoint пяти бирж перед первым рабочим public engine.

Исходная опора: [Bitget r26](docs/bitget-contracts.md) — 358 REST,
live/demo WS, SBE и публичный Agent Hub; [Bybit r7 и корпус V5](docs/bybit-api-corpus.md).
Внешние проверки для существующего доступа описаны в [runbook](docs/owner-acceptance.md).

## 5. Приёмка адаптера

Единый conformance suite: каждый адаптер проходит одни и те же общие тесты и свои официальные fixtures. Coverage учитывает каждую официальную операцию/channel/tool целевого baseline: источник, метод, профиль, права, запрос, варианты ответа и ошибки, ограничения, пагинацию, обработку неопределённого исхода, тесты. Статусы DOCUMENTED, READY, LIVE_VERIFIED, ACCESS_REQUIRED, NO_DOCUMENTED_API, DEPRECATED по SPEC; READY не означает фактический доступ. Никаких DOCUMENTED в финальном обязательном scope. ACCESS_REQUIRED только для реализованного и протестированного контракта с подтверждённой причиной отсутствия доступа. Неподтверждённое — не исполняется. Новые поля RAW не ломают совместимость транспорта. Изменения baseline — явный diff по changelog.

Проверки: Debug, Release, ASan/UBSan, TSan в поддерживаемом контуре; исключения санитайзеров явно перечислять. Fake upstream, точные signed bytes, throttling/429/time drift, TLS/DNS, stale/delta/gap, parser bounds, replay/duplicate command, restart/crash, ACL/secret leakage, per-exchange isolation. Live public read и потоки; private read при наличии ключей, demo/fake writes, production writes только по отдельному разрешению. Не ждать накопления недель истории. Не считать запрет торговой операции на конкретном аккаунте дефектом доступности всего Gateway.

Финальная приёмка: Bitget и Bybit одновременно в одном gatewayd, не менее десяти локальных клиентов по T22 и сценарии одновременного fan-out, нагрузка и ограничение CPU/RSS/очередей с фактическими измерениями. Недоступность одной биржи не останавливает остальные. Отдельный тест добавления синтетического адаптера через публичные точки расширения без изменения SDK/transport. Не обещать zero loss при внешнем обрыве, exactly-once на бирже или фиксированную задержку без измерений.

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
приёмки обязательна в утверждённом scope Bitget и Bybit. Технические
решения и результаты промежуточных ревизий доступны в истории Git.
