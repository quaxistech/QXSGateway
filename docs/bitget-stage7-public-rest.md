# Этап 7 — Bitget UTA V3 public REST, кандидат r7

> r9 candidate: r8 106/106 offline; 54/65 HTTP, 5/5 WS, 1/1 RPC. 10 public schema conflicts corrected from exact RAW; collateral remains disabled, 1d rejected. Added 17 signed GET (95/338 REST), not stage acceptance. See `docs/bitget-stage7-r9.md`.

> r8 candidate: r7 100/100 offline; 50/53 HTTP, 5/5 WS, 1/1 RPC. Три upstream-конфликта остаются открыты. 12 Reality GET и 25 подписанных GET добавлены в кандидат; 78/338 REST. См. `docs/bitget-stage7-private-reads.md`.

Дата: 2026-12-13. SPEC v1.5, ROADMAP не сокращён. QXSLib v0.2.0 без изменений.

## Исходное состояние и фактический отказ r6

Коммит origin/main `078ccf775a26649f6fdac7542ff3029f9f35ae33`.
Владелец установил r6, все 97/97 CTest (30 Debug + 30 Release + 30 ASan/UBSan + 7 TSan) прошли.
Live HTTP: 23/25. Два публичных GET с `symbol=BTCUSDT&period=1d` получили HTTP 400 / Bitget `40034`:
`/api/v3/market/futures-account-long-short`, `/api/v3/market/futures-position-long-short`.
Официальный error reference определяет 40034 как `Parameter {0} does not exist`;
точное поле msg не было зафиксировано. Нет оснований считать причину окончательно установленной.
`1d` по-прежнему присутствует в официальной документации; `5m` — документированный default.
В r7 базовые probes используют `5m`; отдельные два `1d` probes проверяются той же engine,
с отдельными счётчиками и ограниченным полем msg только в публичной диагностике.
Общий strict exit code требует успеха обеих групп. Ошибка не объявляется успехом,
не инициирует автоматический retry, не меняет schema и не пропускает WS/RPC-проверку.
Ревизия r6 не была закоммичена из-за live failure. R7 не сбрасывает рабочие файлы.

## Покрытие

Сохранённый корпус: 342 исходных записи в 19 группах, 338 уникальных REST method/path.
Public IP-контур: 41 уникальный GET с явно указанным per-IP лимитом и без
противоречащего разрешения в описании, 40 из Market и один из Account.
Это инвентарь текущего snapshot, не заявление об отсутствии иных будущих интерфейсов.
В r6 каталог содержит 14; в r7 — 41: 27 новых descriptors (7 Market Data,
6 Derivatives, 5 Public Config, 8 Trading & Risk Rules, 1 public Account).
Осталось 297 уникальных REST операций вне каталога. `interest-rate-history` из
Market — UID + UTA mgt. (read), не anonymous public. Подпись и права должны
реализовываться доверенным private gate. Ни один новый private/write не активирован.

Ревизия `bitget-2026-12-13-r7`. `DOCUMENTED` сохраняется для всех 41:
кандидат не является полной семантической или production acceptance. Файл
`research/contracts/public-rest-review-20261213.json` связывает каждую новую запись
с точным source operation SHA-256, происхождением и рассмотренными нюансами.
Исходные контракты и structural audit r6 не подменяются runtime schemas.

## Источники

- https://www.bitget.com/docs/catalog/market/market-data
- https://www.bitget.com/docs/catalog/market/derivatives
- https://www.bitget.com/docs/catalog/market/public-config
- https://www.bitget.com/docs/catalog/market/trading-risk-rules
- https://www.bitget.com/docs/catalog/market/trading-stats
- https://www.bitget.com/docs/catalog/account/assets-balance
- https://www.bitget.com/docs/uta/quick-start
- https://www.bitget.com/docs/uta/error-code/restapi
- https://www.bitget.com/support/articles/12560603891109 (AAPLUSDT dividend settlement)
- https://www.bitget.com/legacy-docs/uta/public/RPI-OrderBook (действующий V3 reference)

## Wire contract, типы и правила

Общий HTTP engine, QXSLib Multi pool, per-operation + aggregate quota, ACL,
resource admission, RAW и lifecycle не дублируются. Локальная allowlist явно
расширена только на проверяемые public GET. RPI symbols ранее был в каталоге,
но не в live/daemon allowlist; теперь он включён. Отсутствие `security` в OpenAPI
само по себе не является доказательством публичности; UID permission исключены.
Параметры передаются в исходном порядке descriptor, типы строк и регистр
значений сохранены. Default не подставляется локально. Unknown fields входа
отклоняются, неизвестные дополнительные поля ответа и исходные RAW остаются.
Для `current-fund-rate` требуется хотя бы category или symbol. `COIN-FUTURES`
в risk reserve требует marginCoin. `GROUP_C` не поддерживается для SPOT fee-group.
`annoucements` сохраняет написание официального REST path; language не сужается
до двух значений, потому что reference явно описывает fallback на английский.
Числовые строки проверяются точным uint64 parsing (`from_chars`), включая overflow.
Локально блокируется limit=0/cursor=0; максимумы 10/100/1000 по соответствующему
reference, numbered cursor <=100. Если одновременно переданы startTime/endTime,
их порядок проверяется; history candles не более 90 суток. Динамические правила
RWA инструментов не угадываются по суффиксу symbol; документированные fallback
и интервал для Reality сохранены как evidence, upstream остаётся авторитетом.

В исходной current funding rate schema два dividend поля объявлены string,
но официальный пример содержит null. Runtime принимает string/null только для
этих двух полей; исходный source contradiction сохранён, audit не ослаблен.
Candles: семь string lexemes. Orderbook: две numeric positions; RPI: три.
Валидация проверяет тип/ширину, никакой финансовой арифметики по double DOM;
потребитель получает точный RAW. Объектные поля, обязательность которых не
подтверждена, не становятся required по одному example. Для стакана `a`, `b`,
`ts` требуются для корректного depth envelope; пустые массивы допустимы.
`AAPLXRPUSDT` сохраняется в исходном success fixture cash-dividend-records;
request/probe использует `AAPLUSDT` из официального dividend notice.
Live доступность конкретного инструмента проверяется фактическим запросом.

## Точки расширения и пагинация

`Trust::request_check` — неизменяемый статический veto-hook после JSON Schema
validation, не callback из JSON/клиента. `Revision` удерживает его в snapshot,
смена callback при reload несовместима. Bitget hook проверяет только известные
UTA V3 GET paths. Никакого изменения credentials, side effects или HTTP transport.
`PaginationMode` сохраняется в Operation/PreparedHttp; page и time_range —
классификация документированной ручной модели (SDK/клиент определяет цикл).
`cursor` извлекается из `data.cursor`; отсутствие/неверный тип — malformed,
пустая строка — терминальный cursor. `last_item_cursor` извлекает `annId`
последнего элемента `data`; пустой массив — терминальный, непустой массив
без корректного ID — malformed. Токен не изменяется и ограничен существующим
размером. Не выполняется скрытая автоматическая пагинация, дедупликация или
обход ограничения истории. Для numbered pages API не документирует next token;
клиент явно задаёт номер в пределах 100. Для свечей клиент задаёт временные границы;
сохранены documented округление границы и ограничения без локального переписывания.

## Приёмка

Ожидаемая матрица: 31 Debug + 31 Release + 31 ASan/UBSan + 7 TSan = 100.
Добавлен `gateway.bitget_public` (покрытие, source hashes, fixtures, pagination).
Расширены `gateway.http_contract` и `gateway.http_engine`: точные wire targets,
все 27 fixtures, 152 структурных отрицательных запроса, numeric edge cases,
условные поля, режимы пагинации и token extraction, RAW fake upstream,
40034 без retry. `--probe-http`: 53 базовых (41 Bitget и 12 остальных бирж),
2 `1d` diagnostics. `--probe-ws`: прежние 5 streams + 1 RPC, natural drain.
Сценарии live HTTP и WS/RPC выполняются независимо после успешной офлайн матрицы.
Никакая production сделка, перевод, withdrawal или изменение ключа не выполняется.
Офлайн среда подготовки не содержит полный checkout/QXSLib целевого Linux;
результаты CTest/live r7 не заявляются до запуска. Точный scope TSan неизменен.
Остаются private REST, private/public WS beyond current ticker, RPC, SBE,
MCP/OAuth, demo/VIP/institutional profiles и дальнейшая обязательная приёмка.
Этап 7 не принят; следующие биржи не начинаются до полного выполнения scope.
