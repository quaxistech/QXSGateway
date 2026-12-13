# Bitget UTA V3 — r14: полный Stock+ REST read contour

База: `aa0a2145a1defae4193ae018db0b9502493683c3` (r13, 121 офлайн-тест, 64 live HTTP, 5 WS, 1 RPC).
QXSLib v0.2.0: `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3` без изменений.

## Объём и источники

21 GET: asset (account, cash-flow, stock-position, transfer-records); stock quotes (candlestick, depth, history-candlestick, intraday, quote, static, trade); options quotes (option-chain-info, option-expiry-date, option-quote, option-volume); trade (max-purchase, history-executions, history-orders, order-detail, today-executions, today-orders). Все операции подписанные, read effect, явный ACL, общий HTTP engine. Всего 239/338 уникальных REST, из них 53 public (52 callable), 182 signed read, 4 signed write. Пять бирж: 253 REST. 99 REST ещё не реализовано, Stage 7 open.

Источники: https://www.bitget.com/docs/catalog/stock-plus/assets ; https://www.bitget.com/docs/catalog/stock-plus/orders ; https://www.bitget.com/docs/catalog/stock-plus/options-quotes ; https://www.bitget.com/docs/catalog/stock-plus/stock-quotes . 21 source hash и исходные официальные response examples привязаны к frozen corpus. 42 runtime schema. Допустимые различия response type ограничены конкретными полями, где официальный пример противоречит schema (81 отдельный путь): number вместо string, null вместо описанного типа. Денежные числовые лексемы сохраняются в RAW; проверка типа не является расчётом денежных значений. Не вводим преобразование цен/сумм в gateway DTO. Запросы с дробными JSON number не компилируются; документированные целочисленные параметры передаются без округления. Request fixtures синтетические по документированным параметрам, response fixtures официальные, не live.

## Доступ и лимиты

Права Stock+ (trade, trade management, market data/OPRA card) не перечислены как точные строки account/info. Не создаём вымышленные permission claims. Local signed-key claim требует подтверждения UID, parentId, permType и отдельного account.info grant для того же credential; каждый endpoint требует отдельный read grant. Специализированное право и наличие карты проверяет Bitget. Если специализированный ключ не может подтвердить account.info, доступ отклоняется. Учетные данные не запрашиваются в acceptance. OPRA option quotes могут требовать whitelist/card; не выдаём реализацию за live-verified access.

Для всех market/option запросов общий консервативный бюджет 10 запросов/сек/UID, плюс локальная квота 5/1ms: действующий RateLimiter reserve сохраняет ticket до completion, после completion ещё 1ms. Поэтому число одновременно активных запросов не превышает 5, даже при смене credential и при вызовах разных market endpoints одного UID. Не вводим дополнительный pool или отдельный scheduler. Для trade reads общий 30/30s/UID и локальная 1/20ms/UID квота; поскольку reserve удерживается до completion, фактическое ограничение строже минимального интервала отправки. Отдельная asset transfer-records квота 10/s/UID документирована. Для трёх asset endpoints официальная страница не указывает endpoint limit: используем явно локальную общую 1/s/UID квоту, не выдавая её за официальную. Общий IP budget сохраняется. Все GET r14 имеют retry none до private live verification.

## Wire contract

Stock+ status — повторяющийся query parameter в today-orders/history-orders, локальный IPC принимает массив enum, compiler сериализует `status=Filled&status=New`. Signer сортирует ключи stable sort, сохраняет порядок значений status, подписывает те же bytes; повтор других ключей по-прежнему запрещён. Лимит 17 известных статусов и запрет дубликатов. В symbol list допускается 1..500 ticker.region (локальное ограничение 64 ASCII bytes на символ и 500 также для stock-position, где число не документировано), для single endpoints только один символ. expiryDate проверяется календарно YYYYMMDD по документации запроса; не интерпретируем противоречивое описание формата в ответе. count 1..1000, cash-flow size 1..10000, page >=1, секунды в cash-flow/history, миллисекунды в transfer records. Максимум limit 1000 для transfer-records является локальной защитной границей, не официальным максимумом. Для прочих целочисленных параметров ограничение до 2^53-1. Price — положительная точная десятичная строка. Никакой автоподстановки или сдвига временного окна.

Пагинация: transfer-records documented data.cursor; cash-flow page; history-orders/history-executions/time-based candle history обозначены time_range, автоматический переход по hasMore не выдумывается (нет описанного токена продолжения); передача startAt/endAt или time/forward остаётся явным решением приложения. По умолчанию gateway исполняет ровно один запрос.

## Регрессия предыдущих команд

Для четырёх существующих write contracts добавлена совместимость с неизменёнными canonical bytes и recovery references r13: single place/cancel принимают только r11/r12/r13, batch place/cancel — только r13. Повтор с изменённым payload не допускает повторную отправку. Журнал и его QXG1/QXG2 не меняются.

## Приёмка и открытые границы

Полный stock-plus GET scope реализован как candidate, четыре Stock+ POST (transfer/place/modify/cancel) не активированы. Другие 95 REST из оставшегося scope, private live, collateral conflict, расширенные WS/RPC/SBE/MCP остаются открыты. Tax records требуют специального tax API key: не подключены через недоказанный account.info binding. Никаких финансовых запросов при acceptance. Coverage по-прежнему DOCUMENTED, без production activation. Нативный harness использует реальные исходники, GCC 14.2/Boost 1.83/OpenSSL 3.5.7/SQLite 3.46.1; не заменяет штатную target matrix GCC 15.2/Boost 1.90. Ожидается 39 Debug + 39 Release + 39 ASan/UBSan + 7 TSan = 124; live 64 HTTP, 5 WS, 1 RPC, 16 RAW success, 3 known rejects.
