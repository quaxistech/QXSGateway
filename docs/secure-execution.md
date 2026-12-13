# Secure Execution + Client Access — кандидат завершения этапа 6

## Подтверждённая основа

Коммит `198c95bffc0c2eb1fbe7de545a358d18132dc438`: QXSLib v0.2.0
(`6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`), 85/85 offline
(27 Debug, 27 Release, 27 ASan/UBSan, 4 TSan), 15/15 live HTTP,
5/5 public WS, 1/1 public RPC. Этот результат относится только к коммиту,
а не к новому коду.

## Новый кандидат: общий private WebSocket/RPC

- Статический реестр доверенных C++ wire-контрактов: точный exchange/profile/
  revision/environment/effect, проверка unsigned parameters, корреляция,
  terminal evidence. Не DSL, не разрешение произвольного URL.
- Session auth до subscribe/RPC: bounded login deadline, ACK/NACK, срок жизни
  авторизации, смена generation через новый transport, время через общий
  HttpEngine/SigningClock. При revoke закрытие соответствующего контекста.
- Account допускает явный `additional_profiles` (до 32, без дубликатов).
  Не создаёт новые accounts/UID, не расширяет ACL или credential effects.
  Shared rate limiter использует тот же account/master/UID/key scope.
- Private RPC через `/v1/call`, `account_ref` обязателен, `command_id` для
  write; native QXS journal begin до engine admission. One-shot разрешение,
  no replay, независимая REST reconciliation по точному trusted contract.
  До доказательства исхода ambiguous остаётся UNKNOWN_OUTCOME.
- Private subscription: `account_ref` в subscribe и SDK
  `AsyncStream::subscribe_private(operation, account_ref, params, timeout)`.
  Неподтверждённые подписки не replay; подтверждённые восстанавливаются
  после IPC disconnect только с повторной ACL. При rotation закрывается IPC
  соединение, содержащее отозванную подписку (другие подключения не затронуты).
- RAW binary: BE u32 длина UTF-8 JSON metadata (1..65536 bytes), затем bytes
  payload. Metadata: type=data, subscription_id, epoch, sequence,
  received_at_ms, catalog_revision, format=binary. SDK возвращает metadata
  и exact raw bytes отдельно. CLI subscribe-frames: type byte 0 (JSON) или
  1 (binary), BE u32 длина записи, затем неизменённый IPC frame.
- Unix group: `local_group: {gid, allowed_uids}`. Подготовить каталог 0750
  или 0710, владелец daemon UID, группа GID. Socket 0660; UID allowlist и
  principal ACL проверяются независимо. Для SDK задаются ожидаемые
  server UID/GID, не выводятся из pathname. По умолчанию остаётся 0700/0600.
- Synthetic fixture: private signed login, two subaccounts/keys, binary
  payload, RPC ACK/evidence, duplicate/conflict, reconnect/revoke/rotation,
  journal recovery, actual Unix/WSS SDK. `group_ipc.py` — отдельный fixture
  с разными непривилегированными UID, запускается привилегированным runner.

## Ограничения текущего кандидата

Нет подтверждённой целевой сборки нового кода. Нельзя объявлять этап 6
принятым или активировать реальные private endpoints. Регистрации в
production остаются пустыми; synthetic fixture не является Binance API.
Полноценные request/upgrade auth, provisioning/renewal listen keys и OAuth
provider flow, расширение TSan на весь secure runtime, exhaustive fault
injection, доказательство fairness/control reserve и тесты lifecycle
нового private контура не закрыты. Никаких обещаний exactly-once внешнего
исполнения. Существующий TSan scope сохраняется, не расширен фиктивно.

Ниже — исторический отчёт по разработке предыдущих кандидатов. Утверждения
о старой версии библиотеки и непройденных проверках в нём относятся к тем
ревизиям, а не к принятому коммиту 198c95b.

---

# Secure Execution + Client Access — кандидат этапа 6

Нормативные требования SPEC v1.5 и ROADMAP.md остаются неизменными. Baseline
принятых этапов 1–5: `4f1d0c0892c25736b81b56dce45472c8a9b85b8c`.
Предыдущий кандидат этапа 6 (`84687a8982adc77fde45d44a6fcc841f23efc3f7`) прошёл 82/82 offline, 15/15 live HTTP, 5/5 live WS + RPC, natural drain. Первая поставка private REST gate собрана в Debug, но не принята: 23/26, отказали gateway.http_pool, gateway.command_journal и gateway.secure_service. Исправление принято на `397631c4d97c9d42686fed88ed9e38a79d5bdca4`: 82/82 offline, 15/15 live HTTP, 5/5 live WS + RPC, all ACK, natural drain. Текущий расширенный кандидат ещё не прошёл полную целевую матрицу; не production release.

## Реализация

- Один процесс `gatewayd --serve`, один общий RateLimiter, один HTTP engine и
  один WS engine для всех principals и двух возможных listeners. QXS::server
  обеспечивает HTTP/WS, SO_PEERCRED, TLS/mTLS; биржевые транспорты прежние.
- Локальный endpoint `$XDG_RUNTIME_DIR/quaxis-gateway/gateway.sock`: каталог
  0700, socket 0600, тот же UID. Lock, проверка inode и stale socket.
  Remote выключен по умолчанию. При включении проверяются CA и fingerprint
  клиентского сертификата, затем ACL. Browser Origin не принимается.
- ACL deny-by-default; точные grants operation/account_ref/effect/credential.
  Registry учитывает exchange UID, master/subaccount, profile, environment,
  credential id и generation. Несколько principals на одном UID требуют
  отдельных bearer tokens (64 lowercase hex; в конфигурации только SHA-256
  от ASCII-представления). Секреты читаются из защищённых файлов QXS и не
  выводятся в status. Это изоляция доверенных приложений; один системный UID
  не является границей защиты от злонамеренного процесса того же UID.
- HTTP GET /v1/health, /v1/status, /v1/capabilities; POST /v1/call,
  /v1/admin/reload, /v1/admin/recovery, /v1/admin/reconcile (local admin only). WS /v1/stream: JSON subscribe/unsubscribe/ping,
  scoped subscription_id, state, epoch, sequence, raw payload. Подписки и
  соединения upstream общие. Извлечение исходной params лексемы сохраняет
  точные байты, результат RAW не проходит числовую нормализацию.
- Разрешить можно только 15 принятых public REST, пять public stream и
  Binance public RPC в production. Каталог `DOCUMENTED` сам по себе не активирует вызов. Private REST требует дополнительно статически зарегистрированного доверенного контракта; такой контракт имеется только в тестовом runner.
- Reload валидирует полный новый snapshot; ACL не расширяются в процессе,
  для расширения нужен restart. Отозванные запросы и подписки отменяются;
  policy-only reload сохраняет upstream engines. Смена каталога требует
  отсутствия активных операций и WS-сессий, иначе отказ без частичного commit.
- SDK C++23 `QXSGateway::client` и `gatewayctl` не содержат биржевых секретов
  и не подключаются к биржам. HTTP асинхронный, bounded queue, deadline,
  stop_token; WS Stream с bounded send/next и явным владением; AsyncStream — один worker на все подтверждённые подписки одного IPC socket. Для IPC
  применён существующий libcurl, так как клиентские интерфейсы QXSLib v0.1.0
  не предоставляют Unix socket и mTLS. Redirects/proxies отключены; TLS
  server hostname/CA проверяются. POST не переиспользует IPC connection;
  это не создаёт отдельные биржевые connection pools.
- CommandJournal: QXS::journal на SQLite, namespace account/environment и
  principal, fingerprint точных canonical bytes, атомарный INSERT intent со state uncertain и metadata
  перед разрешением dispatch. Успешный COMMIT обязателен. Повторный command_id не даёт нового dispatch;
  конфликт fingerprint отклоняется. Crash с reserved/uncertain трактуется
  консервативно как unknown. Нет автоматического повторения команды.

## Проверка и запуск

Выполнить `python3 scripts/check_gateway.py --phase all --jobs 1`.
Новые тесты: `gateway.access`, `gateway.command_journal`,
`gateway.secure_service`. Последний проверяет реальный Unix IPC, сертификаты,
отказ неизвестным principals, reload, два клиента и fake upstream через
тот же service. Предыдущая поставка прошла 82 теста (26+26+26+4). Добавлен gateway.stream_sdk, ожидается 85 (27+27+27+4); новые целевые сценарии ещё не подтверждены на Ubuntu.
TSan покрытие остаётся прежним и не включает новый access/server/SDK.

`config/access.example.json` умышленно не даёт никаких прав. Для локальной
диагностики без биржевых ключей можно создать конфигурацию с одним principal:

```bash
mkdir -p "$HOME/.config/quaxis-gateway"
chmod 700 "$HOME/.config/quaxis-gateway"
(umask 077; python3 -c 'import json,os; print(json.dumps({"accounts":[],"account_refs":[],"credentials":[],"principals":[{"id":"owner","uid":os.geteuid(),"admin":True,"grants":[{"operation":"bitget.uta.market.time","effect":"read"}]}],"remote":None},indent=2))' > "$HOME/.config/quaxis-gateway/access.json")
./build/debug/gatewayd --check-access "$HOME/.config/quaxis-gateway/access.json"
./build/debug/gatewayd --serve "$HOME/.config/quaxis-gateway/access.json" --catalog-root "$PWD/exchanges"
```

Не заменяйте существующую access policy этой диагностической конфигурацией.
Во втором терминале (тот же UID):

```bash
./build/debug/gatewayctl health
./build/debug/gatewayctl capabilities
printf '%s\n' '{"request_id":"time-1","operation":"bitget.uta.market.time","params":{}}' | ./build/debug/gatewayctl call
./build/debug/gatewayctl status
```

`deploy/systemd/quaxis-gateway.service` — шаблон user unit, не активируется
автоматически. Установку выполнять только после приёмки этапа и явного
решения оператора. При отсутствии WS/WSS в libcurl потоковый SDK вернёт
ошибку, а не перейдёт к другому транспорту или прямому запросу биржи.

## Общий private REST gate (новый кандидат)

- PrivateContract связывает статический signer и classifier terminal evidence с
  конкретным operation ID, exchange, profile, environment, revision, auth,
  method, path, effect. JSON клиента не выбирает signer, секрет или origin.
  Проверка schema и канонизация wire выполняются до подписания. В production
  не зарегистрировано ни одного private контракта; синтетический fixture-hmac
  не является протоколом какой-либо биржи.
- PrivateExecutor использует тот же физический HTTP transport и RateLimiter,
  что public engine. Общий bounded worker pool Foundation QXS::Runtime обслуживает blocking journal/send completion вне server strand (по Settings, default 4 workers/256 queued).
  Квота опирается на stable account/UID/master, credential ID и environment;
  scope конкретного окна задаётся каталогом. Поколение ключа не сбрасывает
  account quota. При отсутствии свежего sample выполняется проверенный public
  time operation через общий HTTP Engine, вне server strand. Отсутствие
  пригодного sample после refresh блокирует signed send; оценка времени
  монотонная, учитывает неопределённость. Повторы разрешены исключительно для reviewed safe_read GET/HEAD: bounded jitter, deadline, повторная ACL/clock/sign/quota проверка, без reuse подписанных байтов; write никогда не повторяется.
- Для write повтор проверяется до квоты; новый intent резервируется до
  отправки. Отпечаток включает unsigned wire, revision и reconciliation ref,
  но не timestamp подписи и не credential generation. Повтор с изменённым
  fingerprint отвергается, а старый результат не заменяется новым вызовом.
  Повторная ACL-проверка и signer/send admission сериализованы с публикацией
  policy; уже допущенную отправку нельзя отменить задним числом. Отзыв и
  ротация подавляют выдачу результата после сохранения journal outcome.
- QXS::journal сохранён на закреплённой версии v0.1.0. Миграция Gateway
  атомарно пересоздаёт ту же таблицу с копированием прежних пяти полей и
  восстановлением индексов. Не использует ALTER TABLE, поскольку внутренний
  PRAGMA quick_check запрещён authorizer QXS::sqlite. Отдельного журнала нет.
  NOT_SENT представлен атомарным флагом terminal rejected; отличим от
  REJECTED и переживает restart. Один владелец DB через flock. Новые intent
  и recovery metadata фиксируются одним COMMIT; dispatch при неизвестном
  результате COMMIT запрещён. Legacy reserved включён в recovery page как
  unknown, автоматически не повторяется и без достаточных metadata не
  разрешается. Активный ticket менять нельзя.
- Recovery page использует bounded keyset pagination. Reconciliation только
  по статическому read contract, с точным account/UID/master/environment,
  revision, актуальным ACL исходного principal и проверенным terminal evidence.
  Результат неопределённой операции не считается отказом по пустому ответу.
  Local admin может запросить recovery/reconcile через gatewayctl; внешний
  клиент не задаёт outcome. Встроенный bounded worker выполняет автоматическую
  сверку (страница 8, deadline на read 3s, общий 30s) и prune terminal старше
  31 суток. При отсутствии read contract либо достаточного evidence состояние
  остаётся unknown. Ни один recovery не повторяет исходную запись.
- Расширенные тесты: fake upstream проверяет подпись точных байтов, ACL,
  decimal string, два credentials одного субаккаунта, другой субаккаунт,
  ротацию, дедупликацию, conflict, NOT_SENT/UNKNOWN_OUTCOME, restart и revoke.
  Все реальные запросы с побочным эффектом исключены.

## Исправление трёх регрессий Debug

- TLS pool fixture явно задаёт public/read/rest OperationIdentity. Защитная
  проверка транспорта не ослаблена; диагностика первого запроса дополнена.
- Миграция журнала проверена отдельно на SQLite 3.46.1 с эквивалентным
  authorizer QXS::sqlite: старая ALTER отклонена, новая транзакция сохраняет
  все четыре legacy states, rollback, metadata, NOT_SENT и terminal prune
  проверены. Это не заменяет тест на реальном QXS::journal.
- Инициализация недоступного журнала диагностируется; write без journal
  возвращает UNAVAILABLE до dispatch. IPC fixture отдельно проверяет
  недостоверное время и автоматический refresh после восстановления.
- Syntax-only C++23 с промежуточными декларациями и Python syntax check
  выполнены; полноценная сборка с закреплённой QXSLib, CTest, TLS/IPC и
  live probes этой поставки в среде подготовки не выполнялись.

## Runtime, registry и async SDK — текущие изменения

- Сервис использует Application/Foundation Runtime и его общий worker pool,
  без второго pool для private calls. Readiness публикуется после открытия
  listeners и загрузки каталога; остановка прекращает admission, отменяет
  работы, дренирует HTTP, присоединяет workers и закрывает WS.
- `gatewayd --serve ACCESS --catalog-root exchanges --config SETTINGS`
  принимает существующий конфиг Foundation. Ограничения engines не выше
  утверждённых локальных ceilings. ResourceBudget резервирует входящий
  вызов + предел RAW response, WS client и consumer, исходящие IPC frames
  до completion. При timeout/revoke lease сохраняется до завершения
  уже допущенной работы. Это логический бюджет, не точная RSS гарантия;
  буферы libcurl/QXS server ограничены отдельно. `/v1/status` сообщает
  budget_clients, budget_pending, budget_bytes, budget_capacity_bytes.
- AccountRegistry и CredentialStore разделены в immutable policy snapshot;
  opaque key bytes читаются только из проверенных файлов, временный буфер
  очищается по RAII. Reload не допускает повторное введение удалённого ID;
  расширение реестров требует контролируемого restart. Generation/rotation,
  cross-account ACL и отсутствие fallback сохранены.
- AsyncStream::subscribe/unsubscribe/next возвращают futures; локальный
  subscription ID стабилен при reconnect, connection_epoch отличает
  разные IPC соединения. Явное событие disconnected предшествует restore;
  старая очередь очищается, только подтверждённые подписки восстанавливаются.
  Неподтверждённая или снятая подписка не повторяется. Overflow вызывает
  discontinuity и bounded reconnect после наблюдения gap клиентом.
  Stream::next_frame сохраняет binary metadata и неизменённый RAW payload;
  старый Stream::next сохраняет текстовый контракт. Frame decoder проверяет
  4-byte BE length, metadata <=64 KiB и общий limit. Входящий public daemon
  пока публикует JSON; binary upstream production route ещё не активирован.
- Тест gateway.stream_sdk использует реальный код SDK worker и frame decoder
  с контролируемым Wire; проверяет reconnect, stable logical ID, deadlines,
  cancellation, queue pressure, exact bytes, unsubscribe и rejection.
  На GCC14/Boost.JSON в среде подготовки выполнены пять запусков с -O3
  и строгими предупреждениями и отдельный ASan/UBSan запуск без runtime
  ошибок. При инструментированной сборке системный Boost выдал warnings;
  не заявляется чистая target ASan Werror сборка. Контракт private retry и
  resource/health checks добавлены в существующие integration/lifecycle tests.
  Полная сборка с закреплённой QXSLib и настоящим libcurl WS/WSS недоступна
  в среде подготовки: итоговая CTest матрица не выполнена.

## Незакрытые обязательства этапа 6

Новый кандидат не завершает нормативный этап:

- Production private signer/response evidence/reconciliation contracts ещё
  не зарегистрированы; конкретные официальные контракты относятся к
  адаптерным этапам. Private WS/RPC authenticated session/durable gate
  не реализованы в общем engine. Legacy reserved без metadata остаётся
  unknown. Fault injection DB/квот и полная проверка demo/live требуют расширения.
- Group mode 0660 и меж-UID доступ невозможны на принятом QXS::server без
  изменения библиотеки: он требует directory 0700, socket 0600 и peer uid
  равный effective uid. Нельзя обходить эти проверки chmod или proxy.
  QXSLib закреплена без изменений; требуется отдельно согласованное
  расширение. Форматы/OAuth и private session rotation, полный reload,
  end-to-end binary streaming, CLI diagnostics/config validate и
  проверка нового SDK на настоящем IPC не закрыты целиком.
- Полная целевая CMake/CTest, ASan/UBSan и расширение области TSan,
  cancellation/overload/fault injection требуют подтверждения.

До закрытия требований не объявлять этап 6 завершённым и не открывать
production private execution. Этап 7 не начинается. Все T01–T25 сохраняются.
