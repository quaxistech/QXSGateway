# Secure Execution + Client Access — кандидат этапа 6

Нормативные требования SPEC v1.5 и ROADMAP.md остаются неизменными. Baseline
принятых этапов 1–5: `4f1d0c0892c25736b81b56dce45472c8a9b85b8c`.
Предыдущий кандидат этапа 6 (`84687a8982adc77fde45d44a6fcc841f23efc3f7`) прошёл 82/82 offline, 15/15 live HTTP, 5/5 live WS + RPC, natural drain. Первая поставка private REST gate собрана в Debug, но не принята: 23/26, отказали gateway.http_pool, gateway.command_journal и gateway.secure_service. Исправленная поставка ниже ещё не прошла полную целевую матрицу; не production release.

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
  stop_token; WS Stream с bounded send/next и явным владением. Для IPC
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
тот же service. Предыдущая поставка прошла 82 теста (26+26+26+4). Текущая расширяет существующие группы; ожидается та же численность, новые сценарии ещё не подтверждены на Ubuntu.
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
  что public engine. Отдельная bounded очередь QXS::concurrency (4 workers,
  32 queued) обслуживает blocking journal/send completion вне server strand.
  Квота опирается на stable account/UID/master, credential ID и environment;
  scope конкретного окна задаётся каталогом. Поколение ключа не сбрасывает
  account quota. При отсутствии свежего sample выполняется проверенный public
  time operation через общий HTTP Engine, вне server strand. Отсутствие
  пригодного sample после refresh блокирует signed send; оценка времени
  монотонная, учитывает неопределённость. Private retry отключён, в том числе для read.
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

## Незакрытые обязательства этапа 6

Новый кандидат не завершает нормативный этап:

- Реальные биржевые signer/response evidence/reconciliation contracts не
  зарегистрированы; безопасные private read retry, private WS/RPC и другие
  private transport hooks не завершены. Новые time refresh, recovery worker,
  миграция и IPC проверки ещё не прошли целевую приёмку; legacy reserved без
  metadata остаётся unknown. Fault injection DB/квот требует расширения.
- Полный CredentialStore для всех форматов ключей/OAuth, group mode 0660 и
  меж-UID доступ (QXS::server сейчас same UID only), Foundation Runtime и
  общий resource budget, полноценный reload и асинхронный streaming SDK
  (reconnect, binary framing, все типы сообщений) не завершены.
- Целевые CMake/CTest, новые IPC сценарии, ASan/UBSan и расширение области
  TSan, cancellation/overload/fault injection требуют подтверждения.

До закрытия требований не объявлять этап 6 завершённым и не открывать
production private execution. Этап 7 не начинается. Все T01–T25 сохраняются.
