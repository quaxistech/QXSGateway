# Secure Execution + Client Access — кандидат этапа 6

Нормативные требования SPEC v1.5 и ROADMAP.md остаются неизменными. Baseline
принятых этапов 1–5: `4f1d0c0892c25736b81b56dce45472c8a9b85b8c`.
Данный код ещё не прошёл полную целевую сборку и приёмку; не production release.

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
  /v1/admin/reload. WS /v1/stream: JSON subscribe/unsubscribe/ping,
  scoped subscription_id, state, epoch, sequence, raw payload. Подписки и
  соединения upstream общие. Извлечение исходной params лексемы сохраняет
  точные байты, результат RAW не проходит числовую нормализацию.
- Разрешить можно только 15 принятых public REST, пять public stream и
  Binance public RPC. Каталог `DOCUMENTED` сам по себе не активирует вызов.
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
  principal, fingerprint точных canonical bytes, atomic reservation и CAS
  перед разрешением dispatch. Повторный command_id не даёт нового dispatch;
  конфликт fingerprint отклоняется. Crash с reserved/uncertain трактуется
  консервативно как unknown. Нет автоматического повторения команды.

## Проверка и запуск

Выполнить `python3 scripts/check_gateway.py --phase all --jobs 1`.
Новые тесты: `gateway.access`, `gateway.command_journal`,
`gateway.secure_service`. Последний проверяет реальный Unix IPC, сертификаты,
отказ неизвестным principals, reload, два клиента и fake upstream через
тот же service. Ожидается 82 теста (26+26+26+4), ещё не подтверждено.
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

## Незакрытые обязательства этапа 6

Данный кандидат не является полной реализацией этапа. До его приёмки остаются:

- Встроить private hooks, signed-request pipeline, clock/account quota binding,
  проверку ACL непосредственно перед send, credential lifecycle/revocation и
  durable journal gate в реальный private dispatch. Пока private/write
  всегда отклоняются; отдельный journal-компонент не является таким gate.
- Реализовать все нормативные состояния команды (включая durable NOT_SENT),
  retention/pruning, reconciliation через подтверждённые операции бирж.
  Четыре состояния принятого QXS::journal не покрывают этот контракт полностью.
- Согласовать group mode 0660 и меж-UID доступ с QXS::server (сейчас same UID
  only), полностью интегрировать resource config/lifecycle с Foundation Runtime,
  расширить безопасный каталог reload и SDK (асинхронные потоки, reconnect,
  binary framing, все требуемые типы сообщений).
- Пройти полный CMake/CTest и реальную IPC/mTLS/WS проверку с закреплённой
  библиотекой на Ubuntu; отдельно проверить отмену, overload и bounded queues
  при конкурентных клиентах. Новые тесты ещё не являются пройденными.

До закрытия этих требований не объявлять этап 6 завершённым и не открывать
private execution. Этап 7 не начинается. Все T01–T25 сохраняются.
