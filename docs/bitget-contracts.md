# Bitget — полный исходный корпус и scope UTA V3 (2026-12-10)

## Целевая область и состояние

Первый адаптер: UTA V3 REST, UTA WS JSON/RPC, актуальный SBE и Agent Hub
MCP/OAuth, подтверждённые demo/live/VIP/Lo-La профили. Classic V2 не входит
в обязательный scope. Сохранённые Classic-контракты — только справочные
данные, не executable descriptors. API V1 не реализуется. Не переключать
профиль, account mode или окружение автоматически. Добавление отдельных
Classic методов требует подтверждённой необходимости, официального API и
совместимости аккаунта. См. SPEC 1.1, раздел 9.

Это исследовательский корпус из `bitget-contracts-complete.zip`, а не
исполняемый каталог. Все записи имеют `SOURCE_EXTRACTED_NOT_REVIEWED` и
`executable:false`. Runtime manifest r2 содержит три ранее проверенных
UTA кандидата (time, rpi-symbols, tickers), ни один не исполняется.
Trust ограничивает profile=uta-v3, origin=https://api.bitget.com,
path-prefix=/api/v3/, environment=live. Signed auth пока не разрешён.

## Источник и точность

Используются структурированные данные официального Zudoku,
GetNavigationOperations и OperationsForTag. Не выполняется JavaScript,
исходные числовые лексемы сохраняются. Новые группы получены предыдущим
импортёром непосредственно с официального сайта. Все 60 групп имеют
NAVIGATION_MATCHED, source_errors пуст. Повторный массовый сбор не нужен.
Legacy-страницы UTA (не Classic API), датированные changelog и профильные
руководства дополняют схемы; при конфликте запросы не разрешаются.

`groups/*.json`: 676 записей, исходные OpenAPI operation, структурные
проекции, source URL, примеры и текстовые evidence. `index.json` и
`aliases.json` — адреса и повторы. `groups.json` — 60 групп.
`legacy-evidence.json`: тексты и примеры предыдущей документации.
`protocols.json`: 133 протокольных документа, 186 современных WS JSON
примеров. `sbe-current.xml`, `sbe-sources.json`, `protocol-audit.json`:
версии XML и независимый аудит трёх бинарных примеров. `reviewed-rules.json`:
отдельно проверенные правила шести REST-операций (не runtime validator).

## Количество и уникальность

| Профиль | Группы | Записи | Уникальные method+path внутри профиля |
|---|---:|---:|---:|
| UTA | 19 | 342 | 338 |
| Classic (справочно) | 41 | 334 | 334 |
| Всего | 60 | 676 | 672 |

669 уникальных method+path без профиля: три v3 broker commission endpoints
также описаны внутри Classic, но все три уже присутствуют в UTA. Счётчик
638 из оглавления не является знаменателем полноты. Среди четырёх UTA
aliases два quota-контракта совпадают по parameters/requestBody/responses
и description, два Reality-контракта конфликтуют по query/body, схеме и
квоте. Нельзя автоматически слить конфликтующие контракты.

- GET /api/v3/user/rate-limit-quota (account, institutional-rate-limit);
- POST /api/v3/user/set-rate-limit-quota (account, institutional-rate-limit);
- POST /api/v3/trade/place-reality-order (reality, trading);
- POST /api/v3/trade/cancel-reality-order (reality, trading).

Актуальная профильная документация Reality и руководство подтверждают
venue-dependent placement quota, отмена следует Crypto rate limit. Общая
страница Order Management описывает другую форму запроса и whitelist.
До разрешения wire placement и всех вариантов ограничений не активировать
оба специальных Reality endpoints. Ссылки:
https://www.bitget.com/docs/catalog/reality/trading
https://www.bitget.com/docs/catalog/trading/order-management
https://www.bitget.com/docs/uta/reality-trading-guide
https://www.bitget.com/docs/uta/changelog/2026-08

Legacy unmatched: GET /api/v3/market/instruments. (у записи нет источника,
точка не является подтверждённым endpoint) и POST
/api/v3/account/sub-deposit-records (старый источник, требуется разрешить
расхождение метода с современным GET). Не включать как две новые операции.

## Аудит схем

Независимый Draft 2020-12: 1352/1352 структурных схем валидны; 748
проверенных примеров (685 валидных, 63 противоречия источника). Из них 662
response examples (601 валидный, 61 противоречие), 21 body example
(19 валидных, 2 противоречия), 65 синтетических примеров пустых query.
UTA: 350 валидных, 36 отрицательных; Classic: 335 и 27. Все 676 source
security = null, structured responses только HTTP 200. Не интерпретировать
это как public auth или исчерпывающий error contract. Финансовые и
pagination evidence — не проверенные правила, не runtime validation.

## Copy Trading

В текущем Zudoku: 27 UTA futures copy trading записей, включая
follower-settings, modify-follower-settings, unfollow, current-copy,
copy-settings, current-positions, copy-transfer, copy-max-transferable,
copy-transfer-record, TPSL, close-positions и lead account read methods.
Не утверждать наличие программного интерфейса публичного глобального
рейтинга всех трейдеров или совпадение старой модели Smart Copy/Diverse
Follow с новым контрактом. Отдельно подтвердить account eligibility.

Источники:
https://www.bitget.com/docs/catalog/copy-trading/follower
https://www.bitget.com/docs/catalog/copy-trading/public-private
https://www.bitget.com/docs/uta/Introduction?locale=en
https://www.bitget.com/docs/classic/uta-api-upgrade-guide
https://www.bitget.com/support/articles/12560603895768

## Проверка и оставшаяся работа

`python3 scripts/check_stage3.py --phase all --jobs 1` — 9 тестов Debug,
Release, ASan/UBSan, 3 TSan (30 запусков). `gateway.source_contracts`
проверяет все 1352 схемы и 748 примеров на реальном C++ Schemas. Сохранение
дешёвого offline regression Classic не означает обязательной реализации.
`gateway.catalog` проверяет запрет неподдерживаемого профиля, v2/v30 paths,
подмены окружения, общих квот и несовместимой смены метода при reload.
Независимый повторный audit требует jsonschema, не нужен обычному CTest.
Этап 4 открыт: семантическая проверка 338 UTA endpoints, финансовые
ограничения, пагинация, error variants, auth, WS/SBE/MCP, actual discovery,
дескрипторы и контрактные тесты. Не считать извлечение приёмкой API.
