# Bitget UTA — r23

База: принятый r20 (`0a4b9144b41a9e3f7e6dd0f5a19102946977c3c9`). r22: 154 offline, 64 HTTP, 15 WS и 15 unsubscribe ACK, 1 Binance RPC, 19 RAW diagnostics прошли на целевой машине. Commit остановлен из-за trailing whitespace в этом комплекте документации. Исправление включает точное восстановление staged r22 и prospective staged diff до запуска матрицы.

## REST

- 337/337 in-scope уникальных маршрутов из сохранённого официального корпуса; `/api/v3/account/switch` — исключённый Classic. Это покрытие описаний и зарегистрированных обработчиков, а не live acceptance. 15 новых контрактов — `rest-r23-review.json` и `private-rest-r23.json`; исходные 322 записи не изменены семантически.
- 9 credential операций: локальный principal с `admin=true`, точный grant `effect=credential`, master UID, разрешённые дочерние UID (`target_uids`) и SHA-256 разрешённых target API keys (`target_key_hashes`). Для создания нового Agent аккаунта отдельный operation grant. Нельзя использовать общий admin/trade вместо credential. Keyed fingerprint в durable journal; отсутствие секретов в journal проверяется fixture. Ошибочные и несвязанные с запросом ответы не выдаются. Валидный ACK выдаётся только первоначальному авторизованному локальному клиенту по существующему IPC; повтор не возвращает секрет. Gateway не добавляет полученный ключ автоматически в registry; оператор размещает его в защищённом файле по существующим правилам. Не обещается полное стирание всех временных копий JSON из памяти процесса.
- 5 P2P команд: документированный query POST без JSON body, точное подписание query. Локальный grant и proof read-and-write; точный provider P2P entitlement проверяется сервером, не выдумывается имя permission. Release — отдельный effect withdraw, требует соответствующего provider claim; бизнес-проверка фактического получения платежа остаётся у вызывающего приложения. Не подтверждать оплату автоматически. Нет финансовых live probes. Кодирование массива payMethodIds JSON в query требует отдельного live подтверждения.
- Tax: отдельный `tax_only=true` credential с единственным effect read; доступ только к account.info и tax.records. Диапазон до 7 суток, limit до 500. Сохранена обязательная same-key UID proof; если специальный tax key не может вызвать account.info, доступ отклоняется. Пагинация ручная (cursor). Не подтверждено на реальном tax key.
- Все новые side effects используют external reconciliation (без повторной отправки), успех ACK не является подтверждением исполнения. Сохранён старый fingerprint для неизменённых операций r21.

## Reality WebSocket

Три дополнительных публичных канала Reality: сделки, обычный и сегментированный стакан. Официальные примеры проверяются тем же движком, включая маршрутизацию symbol/venue, snapshot, ACK и отписку. Всего 21 публичный JSON-канал, три SBE и семь доверенных приватных потоков Bitget. Reality проверен offline, новые live probes не выполнены.

## Ограничения

Все 15 новых REST записей DOCUMENTED: offline тесты не подменяют проверку реального entitlement. Полный этап 7 остаётся OPEN: торговый WS RPC, demo, MCP/OAuth и полная статическая/фактическая матрица READY / ACCESS_REQUIRED / LIVE_VERIFIED ещё не завершены. Не изменены SPEC.md, QXSLib, требования к приёмке или scope.
