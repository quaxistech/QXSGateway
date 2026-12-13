# Этап 7: доказательная инвентаризация Bitget UTA V3

> Исторический snapshot до REST review от 2026-12-13. Текущий кандидат и границы: [stage7 REST review](bitget-stage7-rest-review.md).

Базовая ревизия Gateway: `eacfb21e4adafc73ab18b6afe5eac90f91159baf`.
Дата сверки: 2026-12-13. Это инструмент разработки, не runtime API.

## Источники и границы

Используется уже сохранённый корпус `exchanges/bitget/research/contracts/`.
Старый сборщик `scripts/research_bitget.py` и импортер
`scripts/import_bitget_contracts.py` были удалены при очистке Classic.
Новый `scripts/bitget_documentation.py` воспроизводит нужную часть
Zudoku-импорта: современная UTA landing page, `window.ZUDOKU_DATA`,
`GetNavigationOperations` и `OperationsForTag`. Старые скрипты не восстанавливаются
вместе с их правилами обхода Classic. В проект не добавляются прежние HTML-сборы,
Classic/V1/V2, прежний локальный MCP и старые SBE-схемы.

Официальные источники:

- https://www.bitget.com/docs/uta/catalog — актуальный REST каталог;
- https://www.bitget.com/docs/uta/quick-start — auth, demo, endpoints и общие правила;
- https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel — вход в WS reference;
- https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro — актуальная SBE schema;
- https://www.bitget.com/docs/uta/agent-hub — только current hosted Agent Hub;
- https://www.bitget.com/docs/catalog/account/deposit-withdrawal — актуальная запись Get Sub Deposit Records.

Путь сайта `/legacy-docs/uta/` не равен устаревшей версии API. Дополнительное
свидетельство текущего V3 применимо лишь при совпадении метода, пути и
семантики с действующим контрактом. Единственное несовпадение метода в
предыдущем evidence (`sub-deposit-records`) не является второй разрешённой
операцией: современный reference указывает GET. Не активировать POST.
Существующие проверенные файлы источников не редактируются автоматически.

## Использование

Из корня репозитория:

```bash
python3 -B tests/unit/bitget_documentation_test.py
python3 -B scripts/bitget_documentation.py --output build/bitget-stage7-baseline
```

Выход `review-ledger.json`: одна запись на уникальный profile/method/path,
все исходные записи и SHA256 их `source_operation`, runtime IDs, статусы
каталога, исходные review flags, отдельные несогласованные свидетельства и
список протокольных документов. Суммы групп и alias-пары сверяются. Файл
не является разрешением на исполнение. Для каждой операции требуется отдельное
семантическое ревью. Текущий corpus содержит 342 записи / 338 уникальных
REST method/path в 19 группах, четыре alias-пары; runtime содержит четыре
REST-описания. Следовательно, 334 REST-операции ещё отсутствуют в runtime
каталоге. Документы WS/SBE/MCP уже хранятся отдельно: 35 документов и
87 WS-примеров не следует считать количеством доступных каналов или tools.

Независимая актуализация REST (не изменяет каталог):

```bash
python3 -B scripts/bitget_documentation.py --refresh \
    --output build/bitget-stage7-refresh
```

Использовать новый каталог при повторном запуске. Сетевой режим выполняет
только GET официальных страниц документации: HTTPS, robots.txt, ограничение
размера, пауза между запросами, запрет внешних redirects и исполнения JS.
Структурированное содержимое сохраняется в `current-rest.json`, различия —
в `rest-diff.json`. JSON number сохраняет исходную числовую лексему, включая
точность, знак и экспоненту. Отсутствие хотя бы одной навигационной операции,
лишняя запись или противоречивый контракт — ошибка, а не молчаливый пропуск.
Код 0 — проверка инвентаря успешна; 2 — найдено изменение исходных REST
контрактов, требуется review; 1 — сбор/проверка не завершены. Никаких
автоматических импортов в runtime, изменений ACL или торговых запросов.
Онлайн режим не проверялся в среде разработки этого инструмента.

## Критерий окончания интеграции

Не количество скачанных страниц, а проверенное покрытие всех актуальных
операций, параметров и профилей. Для каждой: источник, auth, permission,
effect, quota (scope/weight/window), структура запроса, варианты ответа и
ошибок, пагинация и зависимые поля, безопасное исполнение, reconciliation
для side effects, тесты. Отдельно проверяются WS JSON, RPC, текущая SBE XML,
MCP tools/list и OAuth, demo/live, VIP и institutional scope. Не считать
неизвестные permissions публичным доступом. Не присваивать READY до проверки.
Никаких legacy API или fallback на другой профиль при ошибке.

Для Binance, BingX, Bybit и Gate потребуется собственный адаптер парсера
официального формата. Один и тот же критерий инвентаризации, а не одна
HTML-эвристика для всех сайтов. Номер версии в URL не определяет её статус:
актуальность проверяется отдельно для каждой продуктовой линии. Действующие
специализированные CEX интерфейсы (например FIX или SBE) входят в scope
по SPEC; самостоятельные продукты не включаются автоматически.
