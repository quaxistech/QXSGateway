# Secure Execution + Client Access (этап 6)

## Статус и границы

Подтверждённая исходная точка: `858d5fb4c46c4afcc659c77b9e30126e7bffadb4`,
ветка `stage6/qxslib-v0.2.0-migration`. На Ubuntu/GCC 15.2.0 пройдены 27 Debug,
27 Release, 27 ASan/UBSan, 4 TSan; 15 public HTTP, 5 public WS, 1 public RPC,
5 каталогов, отдельный настоящий group IPC с разными непривилегированными UID.
Private REST/WS/RPC, native SDK и RAW binary проверены синтетическим upstream.
QXSLib v0.2.0 закреплена на `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`.

Предыдущая поставка прошла Debug 28/28, Release 28/28 и distinct-UID group
IPC. ASan/UBSan остановился на проверке unsubscribe (27/28), без сообщения
санитайзера; новая поставка требует 29+29+29+7 = 94 offline тестов и live probes.

**Приёмка этапа 6:** подтверждены 94/94 offline (29 Debug, 29 Release, 29 ASan/UBSan, 7 TSan), 5 каталогов, 15/15 live public HTTP, 5/5 live WS + 1/1 RPC, distinct-UID group IPC. Подробности и границы — `docs/stage6-acceptance.md`.

Production daemon регистрирует только принятые публичные операции; реальные
private API не активированы. Конкретные официальные signer, entitlement,
login, OAuth/token, listen-key, schema, error/evidence и reconciliation rules
пяти бирж относятся к реализации соответствующих адаптеров по SPEC.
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

## IPC, SDK и CLI

По умолчанию `$XDG_RUNTIME_DIR/quaxis-gateway/gateway.sock`, directory 0700,
socket 0600. Group mode требует явный trusted group, allowlist UID и защищённый
каталог 0750/0710, socket 0660; QXS выполняет SO_PEERCRED и stale recovery.
Клиент задаёт ожидаемый UID/GID сервера. Не ослаблять проверку chmod 0777,
proxy или доверять только владельцу pathname. Remote по умолчанию выключен;
явный TLS/mTLS, CA, hostname/SAN и client certificates. Прямой libcurl из SDK
удалён: HTTP и WS используют нативные QXSLib v0.2.0 transport profiles.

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

Матрица 94 tests (29+29+29+7), без skipped. TSan: domain, ResourceBudget,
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

`deploy/systemd/quaxis-gateway.service` — user unit template, не включается
автоматически. Установка только после целевой приёмки и решения оператора.
Старые сведения о v0.1.0, libcurl IPC и ручной миграции SQLite не применимы.
Все нормативные требования SPEC и T01–T25 остаются обязательными.
