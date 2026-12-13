# Bitget UTA V3 — r11: подписанные чтения и команды с durable journal

База: `4ddb2076cf2b71c544f61ac4f79b8b84fa1833a5`. Приёмка r10: 112/112 CTest, 64/64 public HTTP, 5/5 WS, 1/1 RPC. QXSLib v0.2.0 остаётся неизменной. Этап 7 не принят.

## Объём

32 дополнительных REST-дескриптора: 30 GET и 2 POST. Всего 183/338 уникальных method/path: 53 public, 128 private GET, 2 private POST. Точные схемы, fixtures, SHA-256 исходных записей, документированные и локальные квоты находятся в `exchanges/bitget/research/contracts/rest-r11-review.json` и соответствующих файлах `rest/uta-v3`, `schemas`, `examples`. Все новые записи сохраняют статус DOCUMENTED, а не READY/LIVE_VERIFIED.

GET: Account (2), CFD Account (3), Copy Trading Lead (9), Earn Savings/Sharkfin (13), Institutional Loan (3). Copy Trading Lead требует соответствующих `copy_futures_order`/`copy_futures_position`; для ряда других операций разрешение является консервативной локальной политикой, а не доказательством upstream entitlement. Межаккаунтные чтения ограничены master там, где это указано в review. CFD financial-records: входной cursor без документированного способа получения следующего токена; автоматическая пагинация не заявлена.

## Исполнение торговых команд

- POST `/api/v3/trade/place-order` и `/api/v3/trade/cancel-order` используют существующий PrivateExecutor, статический registry, общий транспорт и rate limiter. Дополнительные HTTP-пулы не создаются. Локальная квота каждого endpoint — 5/с/UID. Не включать реальные ключи и не отправлять финансовые команды в acceptance.
- Обязательны конкретный локальный ACL `trade`, `command_id`, доступ к `account.info` и `order-info` тем же credential. Нужен свежий подтверждённый Account Proof: UID, parentId, разрешение `uta_trade` и `permType=read-and-write`. При отсутствии обязательных прав, журнала или корректной схемы POST запрещён. Никакой подмены ключа субаккаунта ключом master.
- Place: `clientOid` — 32 hex-символа из SHA-256 length-prefixed scope (principal, exchange, profile, account, environment, подтверждённый UID, command_id). Не зависит от поколения credential или ревизии. Если клиент указывает `clientOid`, он обязан совпасть с вычисленным. Привязка выполняется до durable fingerprint и подписи. Cancel: ровно один идентификатор `orderId` или `clientOid`; категория обязательна. Подписываются именно передаваемые bytes JSON.
- Durable journal разрешает максимум одну отправку в рамках сохранённого command scope; совпадающий intent не отправляется повторно, отличающийся payload возвращает COMMAND_CONFLICT. Существующая политика удерживает terminal записи 31 день; неизвестные результаты не удаляются этой политикой. `command_id` нельзя переиспользовать, даже после pruning; одна база журнала на экземпляр gateway, нельзя запускать независимые экземпляры с одинаковыми аккаунтом/namespace и пустыми журналами.
- ACK `00000` не доказывает размещение/отмену. После передачи POST результат до доказательства остаётся UNKNOWN_OUTCOME, также при ambiguous transport, malformed payload или ошибке upstream. Автоматический повтор POST запрещён. Проверка выполняется существующей bounded maintenance или `/v1/admin/reconcile` через signed GET order-info. Совпадение ID и категории обязательно. Place подтверждает существование ордера, не факт полного исполнения; cancel подтверждается только `cancelled`. Отсутствие ордера не считается доказательством отказа. Новая ревизия может восстанавливать старую запись только при явной совместимости в доверенном правиле.
- Валидация торговых параметров консервативная: положительные десятичные цены/qty, ограничения market/limit, category-specific flags, TPSL, requestTime/receiveWindow, slippage. Не заменяет серверную проверку доступного баланса, precision, product status и order mode. Дополнительные операции записи и межаккаунтные переводы пока не активированы.

## Приёмка и ограничения

Локальная матрица ожидает 36 Debug + 36 Release + 36 ASan/UBSan + 7 TSan = 115 CTest; TSan сохраняет прежний ограниченный scope. Public live — 64 HTTP, 5 WS, 1 RPC, 16 успешных RAW и три известные upstream-ошибки. Новые нативные тесты используют synthetic credentials, fake upstream и временный реальный SQLite journal: ACK, timeout, повтор, конфликт, отсутствие разрешений и recovery read, подтверждение и отказ при несовпадении evidence. Они не выполняют live приватные запросы. Полная сборка r11 на GCC 15.2 до локального запуска пользователя не подтверждена.

Осталось 155 REST-дескрипторов, включая существенные POST/DELETE и специализированные права, live private, расширенные WS/RPC/SBE/MCP, demo/VIP/institutional и закрытие противоречия collateral. Этап 7 остаётся OPEN.

## Исправление r11-fix1

Debug-сборка исходного r11 на GCC 15.2 завершилась успешно, но `gateway.bitget_private` выявил различие fingerprint между автоматически созданным и явно переданным `clientOid` (35/36 тестов). Причина — `boost::json::object::erase` меняет порядок остальных полей. Используется `stable_erase`, сохраняющий порядок отображения параметров каталога. Добавлены проверки переупорядоченного входа, повторной привязки и replay после timeout с явным `clientOid`. Контракты, quota, ACL, алгоритм clientOid, формат журнала и правила reconciliation не меняются. Полная матрица исправления требует локального запуска.
