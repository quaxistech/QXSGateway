# Этап 7 — обновление REST-корпуса и Trading Statistics

> Исторический кандидат r6: на целевой Ubuntu 97/97 offline, 23/25 live HTTP; stage 7 не принят. Текущий кандидат: [Bitget public REST](bitget-stage7-public-rest.md).

Базовый HEAD: `078ccf775a26649f6fdac7542ff3029f9f35ae33` (main).
Кандидат каталога: `bitget-2026-12-13-r6`. SPEC v1.5, ROADMAP §4–5.
QXSLib v0.2.0 не меняется. Приёмка этапа 7 не заявляется.

## Проверенный REST snapshot

Исходный архив пользователя содержит current-rest, rest-diff, review-ledger.
Получение REST: 2026-12-13T05:17:32.352414+00:00. Сверены 342 хэша свежих
source_operation, 19 групп, 338 уникальных method/path, четыре alias-пары.
Множество ключей не изменилось. Ровно пять изменённых записей; обратное
преобразование рассмотренных полей восстанавливает все пять прежних SHA-256.
`research/contracts/rest-review-20261213.json` хранит provenance, все пары
старых/новых хэшей и пять рассмотренных исходных записей, без полного второго
снимка REST и без activation. Полные исходные записи заменяются в существующих
группах; старые схемы не сохраняются как fallback.

| Операция | Содержательное изменение |
|---|---|
| POST /api/v3/account/repay | repayAmount — USD; string; permission UTA mgt. read & write; 5/sec/UID |
| GET /api/v3/market/futures-long-short | 1 → 10/sec/IP |
| GET /api/v3/market/futures-position-long-short | 1 → 10/sec/IP |
| GET /api/v3/market/futures-account-long-short | 1 → 10/sec/IP |
| GET /api/v3/position/adlRank | уточнение headcount rank и новый adlPositionRank by size |

ADL: оба поля — строки. adlRank в (0,1], adlPositionRank в [0.0001,1], четыре
знака, обновление приблизительно раз в 15 секунд. Показатели не гарантируют
реальный порядок ADL. Source schema data=object, официальный example data=array;
это существующее противоречие сохранено. Производная structural schema и
официальный пример обновлены без устранения конфликта. Repay и ADL не становятся
runtime operations в этой поставке. Нельзя выдавать USD за размер монеты,
результат YES/NO за подтверждение только по HTTP 200 или повторять repay при
неопределённом исходе. Независимый reference audit должен остаться равным
прежнему (684 schemas, 386 examples, 350 valid, 36 invalid). Установщик
проверяет это на полном corpus до записи и прекращает установку при изменении.

## Runtime: вся группа Trading Statistics (10 операций)

Новый `rest/uta-v3/trading-stats.json`, 20 schemas и 20 request/success fixtures.
Все операции — public GET, без auth, permissions или side effects; только
точно рассмотренные endpoint IDs включены в кандидат service allowlist.
Действующие ACL остаются deny-by-default. Все 10 используют существующие
HTTP engine, QXSLib, common pool, admission, limiter, envelope и raw transport.
В `coverage.json` остаётся DOCUMENTED: существующий offline loader не принимает
READY/LIVE_VERIFIED; этот статус не меняется до переработки evidence contract.

| ID suffix | period | Quota/s/IP | data |
|---|---|---:|---|
| futures-account-long-short | 5m,15m,30m,1h,2h,4h,6h,12h,1d | 10 | array |
| futures-position-long-short | то же | 10 | array |
| futures-long-short | те же, но 1Dutc вместо 1d | 10 | array |
| futures-active-buy-sell | 5m,15m,30m,1h,2h,4h,6h,12h,1d | 1 | array |
| margin-isolated-borrow | 24h,30d | 1 | array |
| margin-loan-growth | 24h,30d | 1 | array |
| margin-long-short | 24h,30d | 1 | array |
| spot-fund-flow | 15m,30m,1h,2h,4h,1d | 1 | object |
| spot-net-flow | отсутствует | 1 | array |
| spot-whale-flow | отсутствует | 1 | array |

symbol обязателен. period необязателен: сохраняем omission, default upstream.
margin-loan-growth и margin-long-short дополнительно принимают необязательный
coin (base/quote selected symbol, default base). Динамическая принадлежность
coin инструменту — проверка биржи, без выдуманной декомпозиции ticker и без
локальной торговой модели. Не вводим недокументированные ограничения длины,
точности, retention или пагинацию. Все числовые финансовые поля — string;
не предполагаем обязательность каждого вложенного поля по одному примеру.
Успешный envelope проверяется как прежде, неизвестные поля не отбрасываются.
Пустой массив допустим для array contracts. Общий error envelope не объявляется
полной endpoint-specific error taxonomy. Независимые endpoint quotas плюс
существующий shared `bitget.common-ip` 8000/60s. В старом представлении UTA для
трёх изменившихся операций указан 1/sec/IP; современный reference имеет приоритет.

## Проверки и реальные границы

- Новый `gateway.bitget_review` сверяет весь источник, derived evidence,
  полный набор Trading Statistics, aliases и coverage. Регрессия: 30×3+7=97
  ожидаемых CTest, все 94 ранее принятых сохраняются. TSan scope прежний.
- `gateway.http_contract`: все 10 точных wire targets, default omission,
  запрет неизвестных параметров, несовместимые period, обе квоты, shape/type.
- `gateway.http_engine`: все 10 проходят fake upstream с точным RAW payload;
  negative schema and invalid parameter cases. Существующие тесты не удалены.
- `gatewayd --probe-http exchanges`: 25 public reads, включая прежние 15;
  прежние три параллельные фазы пяти бирж сохраняются. Новые 10 проходят
  последовательно через ту же engine. Ни credentials, ни listener, ни writes.
- `gatewayd --probe-ws exchanges`: ранее принятая live WS/RPC регрессия.
- Результаты целевой сборки/live не подтверждены в среде подготовки поставки.
  До прохождения регрессии не запускать обновлённый демон в эксплуатации.

Кандидат: 14/338 REST описаний в runtime, 324 отсутствуют. Все 14 сохраняют
DOCUMENTED. Не является полным адаптером. WS/RPC/SBE/MCP/OAuth, private auth,
Demo/VIP/Lo-La и полный semantic review всех остальных REST ещё не закрыты.
Hosted MCP подтверждён как `https://agent.bitget.com/mcp`, но tools/list и
OAuth contract в реальном соединении не проверены. Никаких старых MCP tools,
схем, V1/V2 или Classic fallback. Сохранённый 35-document protocol snapshot
и 87 WS examples не означают полный inventory. SPEC остаётся нормативным.

## Официальные источники

- https://www.bitget.com/docs/catalog/market/trading-stats
- https://www.bitget.com/docs/catalog/account/margin-borrow
- https://www.bitget.com/docs/catalog/trading/position-management
- https://www.bitget.com/docs/uta/quick-start
- https://www.bitget.com/legacy-docs/uta/public/trading-data/Get-Futures-Long-Short
- https://www.bitget.com/docs/uta/agent-hub
- https://www.bitget.com/docs/uta/websocket/sbe/sbe-intro
