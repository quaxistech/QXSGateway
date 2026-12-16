# Bitget UTA Stage 7 — r27 candidate (2026-12-16)

База Git: `7349737e4f286298e7c65bca23d4f0a21719d18c` (r25).
Поставка включает шесть полных файлов r26 (в том числе исправленные r27 версии).
По полученному логу r26: 166/166 offline, 64/64 HTTP, 15/15 WS с ACK,
public RPC 1/1, natural drain; локальные изменения ещё не опубликованы.
Stage 7 OPEN. SPEC v1.5 не изменяется.

## Подтверждённый hosted MCP

Публичный tools/list из r25 подтверждает MCP edition 2025-11-25.
Актуальные инструменты: search, read, write. Старые guide, do_query,
do_request_open_api исключены из допуска. Сохранены только три актуальных
дескриптора в research/bitget-agent-hub/current-tools.json, а также публичная
resource metadata. Issuer: https://agent.bitget.com/oauth. Полная metadata
authorization server ещё не получена. Сведения о client registration,
PKCE, token endpoint и revocation не угадываются.

Официальный источник: https://www.bitget.com/docs/uta/agent-hub .
Дескрипторы получены непосредственно от сервера в r25. Наличие wrapper tools
не доказывает покрытие всех multiplexed actions.

## Реализация

- Отдельная validation projection схем MCP: удаляет исключительно annotation
  keywords default и корректный examples array на schema nodes. Не изменяет
  constraints, имена полей, const/enum, exact reviewed descriptor или RAW.
  Неизвестные constraints по-прежнему отклоняются общим compiler.
- Approved public search registry: `research/bitget-agent-hub/mcp-tools.json`.
  Только `bitget.uta.mcp.search`; никакого автоматического допуска read/write.
- `scripts/bitget_agent_inventory.py` запускает отдельный временный экземпляр
  штатного gatewayd с единственным локальным principal и search grant, без
  внешних credentials, без remote listener. Использует тот же MCP/HTTP engine,
  schema validation, ACL и Unix IPC. Поиск по группам/именам, сохранение RAW
  ответов, ограничение очереди, остановка после трёх последовательных ошибок.
  Не исполняет call из ответа search. Не запускает ни read, ни write tools.
  Временная политика и локальный токен не экспортируются.
- Поиск работает в рамках существующей локальной защитной квоты 60 HTTP/min:
  пауза между вызовами 6.5 s, т.к. каждый IPC вызов создаёт MCP lifecycle.
  Это не заявленный лимит биржи. Список кандидатов не является доказательством
  полноты, эвристическое извлечение не утверждает семантику операций.
- Регрессия на реальном search descriptor: ограничения limit, неизвестные
  поля, точное сравнение descriptor, включая annotations, и проверка успешного
  вызова на synthetic transport. Offline Python tests проверяют сбор evidence.

## Развёртывание

Поставка допускает чистый r25 либо точный незакоммиченный r26. Случайные
изменения, другая ветка, изменение origin/main или несовпадение содержимого
останавливают installer до записи. Проверяется полная матрица, 64 HTTP,
15 WS/ACK, RPC и natural drain. Отдельные RAW diagnostics r25 не повторяются.
Полные результаты search и публичной OAuth metadata собираются в отдельный
архив в Downloads, включая частичный результат при ошибках upstream.
`--publish-candidate` явно публикует только проверенный checkpoint; не Stage 7
acceptance. Никаких реальных сделок, переводов, выводов, авторизации или
изменения ключей при автоматических проверках.

Для полного этапа 7 остаются: фактический каталог действий search, отдельные
параметры/permissions/result variants, подтверждённая identity proof для private
MCP (актуальный read wrapper не содержит outputSchema), обязательный dry-run,
явное подтверждение и stateVersion/reconciliation для write, live OAuth,
безопасные demo/private проверки, закрытие coverage и профилей. Не считать
наличие search, синтетические тесты или отсутствие credentials доказательством
READY/LIVE_VERIFIED/ACCESS_REQUIRED. Не подменять отсутствие фактов предположением.
