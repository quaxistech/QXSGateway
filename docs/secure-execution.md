# Secure Execution + Client Access (этап 6)

## Статус и границы

Подтверждённая исходная точка: `858d5fb4c46c4afcc659c77b9e30126e7bffadb4`,
ветка `stage6/qxslib-v0.2.0-migration`. На Ubuntu/GCC 15.2.0 пройдены 27 Debug,
27 Release, 27 ASan/UBSan, 4 TSan; 15 public HTTP, 5 public WS, 1 public RPC,
5 каталогов, отдельный настоящий group IPC с разными непривилегированными UID.
Private REST/WS/RPC, native SDK и RAW binary проверены синтетическим upstream.
QXSLib v0.2.1 закреплена на `d25e677e8cef78e8b44e9b5658808e13611fd334`.

**Приёмка этапа 6:** подтверждены 94/94 offline (29 Debug, 29 Release, 29 ASan/UBSan, 7 TSan), 5 каталогов, 15/15 live public HTTP, 5/5 live WS + 1/1 RPC, distinct-UID group IPC. Подробности и границы — `docs/stage6-acceptance.md`.

`gatewayd` регистрирует публичные операции, private REST Bitget, BingX и Bybit,
private WS и торговые RPC Bitget с правилами reconciliation. Регистрация сама
по себе не даёт прав: требуются policy, соответствующий credential, допуск
связанных проверок и для записей доступный журнал. Подтверждение подписки
на тихий канал не доказывает получение события. Для `account` и `position`
после потери базы и при позднем присоединении требуется новый snapshot.
Синтетические fixture endpoints не являются официальными биржевыми API.

## Доверенная граница и конфигурация

Один daemon, общий RateLimiter, единый HTTP connection cache QXS::http,
единый WS engine поверх QXS::websocket, входящий QXS::server и один bounded
worker pool Foundation. Нет соединения/пула на каждый account или API key.
Файлы policy и registry immutable между reload. Клиент передаёт operation ID,
account_ref, параметры, command_id; не передаёт upstream URL, signer, secret,
quota, certificate или arbitrary wire data.

ACL deny-by-default. AccountRegistry фиксирует exchange, UID, master,
subaccount, environment, primary/additional profiles. CredentialStore хранит
immutable material по credential ID/generation; explicit grant связывает
principal, operation, account_ref, effect, credential. Один UID может
представлять несколько приложений с отдельными bearer tokens (64 lowercase
hex, в policy хранится SHA-256 ASCII-представления). Это не защита от
злонамеренного процесса того же Linux UID. Remote mTLS — отдельный fingerprint
клиентского сертификата; Browser Origin отклоняется.

Reload валидирует весь новый snapshot перед публикацией. Не допускает
расширение прав, смену stable identity или возврат удалённой generation;
расширение registry — контролируемый restart. Отозванная generation больше
не допускает send/delivery; исход уже отправленного write всё равно фиксируется.
ACL-only reload сохраняет engines и общий quota history. Замена каталога
требует отсутствия активных операций и WS-сессий; иначе отказ без частичного
commit. Credentials не входят в лог/диагностические IDs.
До остановки процесса hash локального bearer закреплён за исходным principal,
в том числе после удаления principal. При 4096 разных привязках reload с новым
hash отклоняется без вытеснения предыдущих привязок.

## IPC, SDK и CLI

По умолчанию `$XDG_RUNTIME_DIR/quaxis-gateway/gateway.sock`, directory 0700,
socket 0600. Group mode требует явный trusted group, allowlist UID и защищённый
каталог 0750/0710, socket 0660; QXS выполняет SO_PEERCRED и stale recovery.
Клиент задаёт ожидаемый UID/GID сервера. Не ослаблять проверку chmod 0777,
proxy или доверять только владельцу pathname. Remote по умолчанию выключен;
явный TLS/mTLS, CA, hostname/SAN и client certificates. Прямой libcurl из SDK
удалён: HTTP и WS используют нативные QXSLib v0.2.1 transport profiles.

`/v1/capabilities` сохраняет `operations` и возвращает `details` для разрешённых
привязок: профиль, `effect`, собственный `account_ref` при наличии и `available`
на уровне допуска сервиса. `schemas` указывает ревизию и операцию, для REST также
идентификаторы схем запроса и вариантов ответа. Для разрешённого MCP `request`
и `responses.success` содержат проверенные схемы аргументов и результата.
Доступность не гарантирует
квоту или доступ на бирже. `exchange_message` в HTTP-результате передаёт строку
сообщения биржи до 4096 байт отдельно от кода и RAW.

HTTP GET `/v1/health`, `/v1/status`, `/v1/capabilities`; POST `/v1/call`,
`/v1/admin/reload`, `/v1/admin/recovery`, `/v1/admin/reconcile` (local admin).
WS `/v1/stream`: subscribe/unsubscribe/ping, scoped subscription_id, state,
epoch, sequence, catalog revision, received timestamp, format. AsyncStream
возвращает futures, stable logical ID, explicit reconnect gap, connection_epoch.
Восстанавливаются только подтверждённые подписки; отменённые/неподтверждённые
не воспроизводятся. Bounded queue, deadline, cancellation, drain. Медленный
consumer не блокирует другие приложения. Sync wrappers вызываются вне event loop.

RAW JSON не сериализуется повторно. Non-UTF8 HTTP и binary RPC передаются
`raw_base64`/content_type. Binary WS: 4-byte big-endian metadata length,
JSON UTF-8 metadata <= 64 KiB, точные payload bytes, общий limit. CLI
`subscribe-frames` выводит type byte (0 JSON, 1 binary), BE u32 длину записи,
затем исходный IPC frame. Обычный `subscribe` явно отклоняет binary вместо
молчаливой потери. Native SDK проверяется на реальном Unix и WSS/mTLS.

`gatewayctl config validate [--settings PATH] [--access PATH] [--catalog PATH]`
использует те же offline parsers, что daemon; не открывает listeners, DB и
upstream. `gatewayctl diagnostics` — alias SDK status, без секретов.

### QXSAdmin

Локальный `Client::request(Route::snapshot)` и `gatewayctl snapshot` используют
`GET /v1/status?snapshot=1`. В корне policy задайте стабильный уникальный
`"instance_id":"gateway-eu-1"`; смена требует restart. Наблюдателю укажите
`"observe":true` в его principal, без `admin`; расширить права reload не может.
Для SSH проверяется UID локального агента и его собственный bearer при наличии.
Используйте отдельный `Client` и историю на каждое подключение. Проверяйте UID
сервера и ожидаемую метку. При смене `boot_id` сбросьте предыдущие поколения.

Снимок ограничен одним запросом за 500 мс на principal (429), 64 профилями
(`profiles_truncated`) и фиксированным набором счётчиков. `AUTHORIZED` означает
совпадение ACL, список исполнимых ID проверяйте через `capabilities`. Ревизии
показывают загруженные адаптеры. HTTP и WS счётчики общие для процесса,
собраны последовательно в одном поколении; они не доказывают доступность
конкретного upstream. Байты обозначены `_bytes`, время — `_ms`, счётчики
сбрасываются при замене engine. `live` и `ready` относятся к приложению,
`degraded` указывает на недоступность требуемого журнала или неготовые
публичные каналы разрешённых профилей. Для активных public WS `open` —
число открытых соединений, `live_channels` — готовых каналов,
`last_data_age_ms` — возраст последних данных профиля. `OPEN` означает
успешное открытие, `BUSY` — работу обслуживания, а не число спорных команд.
При ошибке IPC, `fresh:false` или истечении срока из [§6](../SPEC.md)
отобразите отсутствие актуальных данных. Опрос не открывает соединений с биржей.

В `status` и `diagnostics` для `observe`/`admin`: `calls_per_second` за последнюю
полную секунду монотонных часов, `calls_completed`, `call_errors` и
`last_call_latency_us` по завершённым вызовам IPC. `http_429_responses` считает
upstream HTTP `429` по вызовам `/v1/call` (включая случаи последующего отказа
`403` при отзыве ACL после отправки; локальные ответы IPC `429` на throttle
`GET /v1/status?snapshot=1` и admission `rate_limited` в него не входят).
`pending_writes` — занятые позиции очереди записи, `unknown_outcome_replies` —
счётчик ответов с неопределённым исходом. Актуальный список незакрытых команд
читайте через локальную административную `recovery`, с учётом пагинации.
`quota_remaining_min` показывает наименьший остаток активных квот группы за
указанное окно без идентификаторов субъектов, до 64 групп (`quota_truncated`).
Блокировки доменов учитываются отдельно в `blocked_domains`. `connection_leases`
считает соединения, удерживающие capacity. Кэш агрегатов лимитера действует до 500 мс.

`Route::reload_checked` / `gatewayctl reload-checked` принимают JSON
`{"if_match":"<из snapshot>"}`, `Route::reconcile_checked` /
`gatewayctl reconcile-checked` — также `id` из `recovery`. CLI читает stdin.
SDK возвращает future; проверяйте admission, `Failure::possibly_sent`,
HTTP и `status` по отдельности. При `IPC_POSSIBLY_SENT`, таймауте или отмене
сверьте запуск, поколение, `reloading` и recovery до нового решения.
Действует только последний снимок principal в пределах двух секунд; во время
reload `if_match` отсутствует. Условие защищает от повторного использования снимка, не является правом
доступа. Локальный admin может использовать legacy-маршруты без условия.

## Durable command gate

Private REST и WS RPC используют один native QXS::journal на SQLite и один
owner lock (flock). Native `begin` сохраняет intent+metadata, COMMIT до send,
fingerprint точных canonical bytes + revision + reconciliation ref. Stable
scope principal/exchange/profile/account/environment/command_id исключает
credential generation. Повтор возвращает durable state, другой fingerprint —
conflict, а не новый dispatch. UNKNOWN_OUTCOME не replay. NOT_SENT разрешён
только при доказанном отсутствии business send. Legacy reserved/uncertain
без достаточных metadata остаются unknown. Никакого автоматического DROP,
ALTER, destructive migration или второго журнала. Ошибка открытия/COMMIT
блокирует writes, но не health и допустимые reads.

Terminal evidence задаёт точный доверенный adapter, а не HTTP 200/RPC ACK
сам по себе. REST reconciliation выполняется по исходному principal и
актуальному ACL, stable account/UID/master/environment, revision, documented
read operation и ref. Local admin не может указать желаемый outcome.
Bounded keyset recovery page, автоматическая сверка ограничена deadline,
prune только terminal >31 суток, unresolved сохраняется. Подпись формируется
после проверки clock/ACL/quota, перед send; только documented safe reads
могут повторяться, с новой подписью и проверками, никогда write.

## Authenticated upstream WebSocket

`PrivateWsSessionContract` — статически зарегистрированный immutable контракт.
`WsBinding` фиксирует credential generation, account, principal, profile,
environment, quota, auth identity. Session sharing только при совпадении
совместимых auth contexts, никакого cross-account payload reuse.

Поддерживаемые общие механизмы текущей поставки:

- signed login: nonblocking clock refresh через тот же HTTP engine,
  точная подпись и correlation, ACK/NACK, timeout, запрет data/send до ACK;
- preconnect `WsUpgradePoll`: отдельный provider state на binding,
  deadline/stop конкретной попытки, poll возвращает pending/ready/error;
- `SessionHttp`: явно зарегистрированные read lifecycle operations,
  отдельный ACL grant и тот же immutable credential, точные signed fields,
  общий transport, RateLimiter и ResourceBudget. Не предоставляет arbitrary
  URL и не допускает business/credential writes в обход durable journal.
  До одного outstanding запроса на binding, request/response <=64 KiB,
  ответ владеет resource lease до consumption; transport callback завершает
  rate ticket. Нет автоматического повторения lifecycle HTTP после send;
- `SessionProviderServices::command`: clock-signed read и lifecycle side effects
  `credential` только через существующий PrivateExecutor и CommandJournal.
  Статическая регистрация `session_only`, для write обязательны durable
  command_id, terminal evidence и independent read reconciliation. Список
  операций ограничен; trade/transfer/withdraw/admin не проходят этот broker.
  Основной, lifecycle и reconciliation grants проверяются атомарно под той же
  PolicySlot lock, с той же immutable credential generation. Один общий
  управляющий worker permit, тот же transport и rate limiter. Результат с
  lease и durable state; duplicate без нового dispatch, UNKNOWN_OUTCOME не
  порождает новый token request. Внешний /v1/call не активирует session_only;
- Upgrade grant: доверенный base WSS origin, только безопасный дополнительный
  сегмент или query key/value и валидированные headers, без host/authority,
  traversal, fragment, CRLF, duplicate/transport-owned headers. Provisioned
  base endpoint задан статическим адаптером и совпадает с catalog path.
  QXS повторно проверяет URL, TLS, DNS/IP policy;
- upgrade-only authentication только после успешного verified WSS Upgrade;
  комбинированная авторизация ждёт также login ACK. TTL начинается с
  issuance/admission, не с позднего ACK. Renewal закрывает старое физическое
  поколение заранее, pending poll отменяется, старый epoch не выдаётся.
  Confirmed subscriptions восстанавливаются, RPC не повторяется;
- per-message signing: перед подписываемым subscribe/unsubscribe/RPC
  scheduler nonblocking ожидает свежий sample через общий HTTP control lane,
  deadline ограничен сроком операции/renewal, отмена связана с физической
  session generation. После ready signer повторно проверяет time; при
  недоступном sample нет отправки и wall-clock fallback. Terminal evidence
  остаётся точным reviewed contract.

Synthetic test выдаёт краткоживущий token через durable credential POST и
read lifecycle broker, проверяет подпись и ACL, использует grant при Upgrade,
подписывает subscription commands, обновляет clock, проверяет binary payload
двух accounts, renewal, rotation и native SDK. Signed login NACK/lost ACK
не допускают business send (durable NOT_SENT); потерянный ответ credential
command оставляет ровно один UNKNOWN_OUTCOME, без Upgrade/replay.

Generic provider получает read/credential command services для документированных
issue/refresh/revoke. Не создаёт OAuth consent URL, не принимает arbitrary
endpoints и не предполагает универсальную биржевую семантику. При локальном
отзыве ACL немедленно закрывается affected physical context, никакой подписи
отозванным ключом после publication; документированный upstream logout/revoke
исполняется только как разрешённый adapter lifecycle contract при действующей
авторизации. Конкретные внешние scope/verbs, logout и форматы для пяти бирж
не активируются без официальной проверки в их адаптерных этапах.

## ResourceBudget и lifecycle

ResourceBudget normal/control lanes резервируют pending и byte capacity.
Control — maintenance/reconciliation, token lifecycle и IPC status/ACK;
нормальная нагрузка не расходует резерв. Общий физический HTTP transport:
3 ordinary slots + 1 control slot; clock refresh и lifecycle запросы используют
этот control slot. Public HTTP scheduler round-robin по principal, WS scheduler
вращает начало обхода каналов, heartbeat/login/unsubscribe имеют запас
message admission. Private requests ожидают в bounded Pending inventory,
не занимая worker до dispatch. Round-robin по principal, FIFO внутри
principal; queued timeout/revoke не доходит до транспорта и освобождает
lease. При нескольких workers последний зарезервирован для общей control
работы (maintenance или lifecycle command), при одном worker control имеет
приоритет между задачами. Один RAII control permit не допускает конкурирующие
control tasks; отказ admission bounded, без обхода квоты. Логический byte
budget не равен строгому RSS, собственные transport buffers ограничены QXS.
Conformance stress удерживает три ordinary worker/transport slots, проверяет
admin recovery, отмену queued запроса с NOT_SENT и последующее завершение
обеих очередей. Fair selection и control permit тестируются также в TSan.

SIGTERM: прекращение admission, stop tokens, drain транспорта, завершение
workers и journal outcomes, закрытие WS и IPC. Уже принятые ресурсы живут до
completion даже после timeout/revoke. `/v1/status` сообщает budget_clients,
budget_pending, budget_bytes, budget_capacity_bytes и control reserve.

## Запуск и проверка

```bash
python3 scripts/check_gateway.py --phase all --jobs 1
./build/debug/gatewayd --check-catalog-set exchanges
./build/debug/gatewayd --probe-http exchanges
./build/debug/gatewayd --probe-ws exchanges
```

Базовая матрица этапа 6: 94 tests (29+29+29+7), без skipped; актуальная полная
матрица через `check_gateway.py` проверяет все зарегистрированные наборы (без skipped). TSan: domain, ResourceBudget,
Foundation Runtime, RateLimiter, реальный CommandJournal/SQLite, Upgrade grant
validation, fair admission/control permit. JSON/Config, catalog, HTTP/WS scheduler/transport, PolicySlot,
daemon/IPC SDK пока не входят в TSan. ASan/UBSan и строгие warnings сохраняются.
Real group IPC — отдельная привилегированная test orchestration, daemon и
clients работают с различными non-root UID, production users не меняются.

Для диагностики создайте собственный защищённый access.json по
`config/access.example.json`; не заменяйте существующую policy. Secret files
абсолютные, принадлежат service UID, без group/other access, symlinks и hardlinks.
При systemd user unit можно использовать `LoadCredential=` для выдачи файла
секрета и указать фактический абсолютный путь из `$CREDENTIALS_DIRECTORY` в
policy. Не передавать секреты через argv/environment; проверять доступность
путей до запуска. Credential files могут быть read-only; для rotation используйте
новую generation и соответствующий безопасный файл либо restart, если manager
не обновляет credential directory на работающем процессе.

```bash
./build/debug/gatewayctl config validate --access "$HOME/.config/quaxis-gateway/access.json" --catalog "$PWD/exchanges"
./build/debug/gatewayd --serve "$HOME/.config/quaxis-gateway/access.json" --catalog-root "$PWD/exchanges"
# Другой терминал, разрешённый principal
./build/debug/gatewayctl health
./build/debug/gatewayctl diagnostics
./build/debug/gatewayctl capabilities
```

`deploy/systemd/quaxis-gateway.service` — user unit template; для локальной
эксплуатации публичного `v0.1.0` устанавливается в
`~/.config/systemd/user/quaxis-gateway.service` и включается через
`systemctl --user enable --now quaxis-gateway.service`.
Старые сведения о libcurl IPC и ручной миграции SQLite не применимы.
Требования безопасности для будущего торгового production-релиза (SPEC и T01–T25)
сохраняются.
