# Этап 3 — фундаментальное ядро QXSGateway

> Исторический документ этапа 3 (принятая ревизия e082b33). Команды
> и числа 18/18 относятся к той ревизии. Скрипт `scripts/check_gateway.py`
> в текущем дереве проверяет расширенную регрессионную матрицу; актуальные
> результаты и scope см. в [catalog.md](catalog.md) и README.

## Граница этапа

SPEC v1.0 не изменяется. В этом этапе создаются типы и инварианты, ресурсные
ограничения, конфигурация, композиция QXSLib Runtime и локальная диагностика.
Биржевые descriptors и сервер не имитируются. `OperationIdentity` —
минимальная типизированная проекция будущего проверенного каталога, не сам
каталог и не ACL. `prepare_context` проверяет согласованность запроса и
дедлайн, но не разрешает отправку. Все операции требуют дальнейшей проверки
каталога, ACL и применимых схем. За пределами тестов нет зарегистрированных
операций и нет сетевого исполнения.

## Модули и владение

- `gateway_domain`: чистые предметные типы, абсолютный deadline,
  проверки локальных настроек и логический `ResourceBudget`.
- `gateway_config`: QXS::config, строгий JSON для настроек и envelope
  `/v1/call`; это ещё не HTTP endpoint. `RequestDocument` владеет исходным
  JSON и структурным DOM preview. Boost.JSON может представлять число
  через double; preview нельзя использовать для точной подписи или
  финансовых параметров. На этапе каталога потребуется проверяемая
  обработка исходных числовых лексем. Никакого dispatch здесь нет.
- `gateway_runtime`: `Application` владеет Settings, ResourceBudget и
  QXS::runtime::Runtime. Runtime уничтожается первым и выполняет
  cleanup, пока захваченный невладеющий указатель на бюджет валиден.
- `gatewayd`: CLI11 через QXS::cli, QXS::process::Signals до создания
  любых потоков, QXS::log, затем Application. Cleanup в обратном порядке.
  Точная длительность join не обещается; произвольный callback должен
  кооперативно соблюдать Control.

`Status`, `DeliveryState` и `CommandState` независимы. Полученный HTTP
ответ не гарантирует подтверждённое исполнение записи. Консервативный
`CallResult` по умолчанию INTERNAL_ERROR/POSSIBLY_SENT. `Failure` в
проверках admission описывает доказанно неотправленный вызов; не
использовать такой default для неоднозначной transport ошибки.

`Principal` имеет monostate по умолчанию; она отклоняется. LocalPrincipal
заполняет будущий Unix transport из SO_PEERCRED, RemotePrincipal — после
аутентификации. ID из JSON не аутентифицирует пользователя. Для эффекта,
отличного от read, обязательны account_ref и command_id. Cacheable допускается
только для public read. max_age_ms запрещён для некешируемого метода.
Окружение не берётся из входного envelope; только из проверенной операции.

`RawPayload` владеет исходными байтами. RAW JSON не пересериализуется.
Метаданные upstream и безопасный allowlist headers отделены. Проверка
UTF-8, сериализация raw_json/raw_base64, ACL перед output, journal и
reconciliation относятся к последующим исполнителям.

## Ресурсы

`ResourceBudget::acquire` под одним mutex резервирует сразу clients,
pending и bytes. Сравнение `need > cap-used` исключает overflow;
при отказе ни один счётчик не меняется. Lease move-only, владеет
shared_ptr на State и автоматически освобождает ресурс. После close
новые lease запрещены, старые корректно освобождаются. Метод snapshot
читает согласованный трёхмерный бюджет. Это логический бюджет данных,
не hard RSS limit, не upstream quota и не исполнитель очереди.
На следующих этапах его lease будут привязаны к реальным запросам,
буферам и клиентам. Пока входящий транспорт отсутствует.

Worker Pool ограничен независимо от pending requests: очередь фоновых
работ и очередь сетевых вызовов имеют разные назначения. Нет отдельного
потока на запрос/клиента. I/O threads, connect timeout, retry, per-origin,
per-client, idle и reconnect настройки проверяются сейчас; их применение
к сетевому транспорту начинается при реализации transport. Это не
объявление уже работающих сетевых лимитов.

## Конфигурация

`schema_version: 1` обязателен. `limits`, `runtime`, `debug_logging`
необязательны, default значения — в Settings. Дубликаты, неизвестные
поля, неверные типы, неподдерживаемые версии, отрицательные величины и
противоречащие друг другу диапазоны отклоняются. Конфигурация — доверенный
обычный файл; секреты не предусмотрены на текущем этапе. QXS::config
не реализует полную JSON Schema и не заменяет будущую проверку каталога.

Defaults из SPEC сохранены. Дополнительные локальные решения текущего
этапа: request body 2 MiB, max timeout 60 s (настраиваемый до 600 s),
worker threads 4, worker queue 256, I/O threads 2 (ещё не создаются),
log queue 8192, startup timeout 15 s, shutdown timeout 30 s. ID длиной
1–128 ASCII символов из букв, цифр, `_`, `-`, `.`, max_age 24 h.
Ограничение log_queue <=16000 учитывает внутренний бюджет QXSLib Log
64 MiB при default payload=4096, identifier=64, worker=1, extra slot=1.
Эти значения не являются биржевыми лимитами и могут быть обоснованно
уточнены при появлении реального потребителя.

## Lifecycle и диагностика

В стартовом Health обязательные зависимости api_catalog и incoming_listener
неработоспособны, поэтому running/live не означают ready. SIGTERM и SIGINT
обрабатывает QXS::process::Signals; Runtime снимает readiness, останавливает
Scheduler, закрывает admission и дренирует Pool, завершает hooks. Бюджет
закрывается явно даже если Runtime не дошёл до start hook. Logger shutdown
после освобождения Runtime. Не выводятся raw argv, неизвестные поля,
пути конфигурации, исключения, ключи или request body.

## Проверки

| CTest | Что проверяет |
|---|---|
| gateway.dependencies | QXSLib version и реальный Runtime start/shutdown |
| gateway.domain | настройки, identity, effects, RAW, deadline/cancellation, RAII и concurrent budget |
| gateway.application | startup, readiness, shutdown, повторный start, остановка до старта |
| gateway.config | строгий config и envelope, отсутствие произвольного URL, RAW request |
| gateway.lifecycle | CLI, отсутствие утечки argv/config, diagnostics, реальные SIGTERM/SIGINT |

Тесты не используют assert, отключаемый NDEBUG. Матрица стадии проверяет
точное множество тестов, return codes и JUnit; skipped не считается успехом.
Это не полная приёмка SPEC T01–T22; будущие HTTP/WS/API/ACL/journal тесты
не объявляются пройденными. В TSan намеренно исключены JSON/Config и launcher.

## Дальнейший roadmap

1. Подготовка Gateway — завершена.
2. QXSLib v0.1.0 — принята владельцем.
3. Фундаментальное ядро — данный комплект; принять после сборки и тестов.
4. Полная актуальная инвентаризация Bitget и API Catalog (schema, profile,
   manifest, coverage, errors, validation, revision/reload).
5. HTTP execution layer: dispatcher, deadlines/cancellation, quotas, fair
   bounded admission, cache/single-flight, safe retries и RAW.
6. WS execution layer: connection/subscription registries, fan-out,
   ACK/login, heartbeat, recovery, epoch, integrity, backpressure, binary/RPC.
7. Полный Bitget adapter: UTA/Classic REST/WS/SBE/MCP/OAuth, auth/time,
   coverage, durable commands и безопасная live verification.
8. Gateway server: v1 HTTP/WS, Unix/mTLS, ACL, reload, journal/reconciliation.
9. SDK и CLI: полный контракт, одинаковое поведение local/remote,
   безопасный reconnect, без автоматического replay writes.
10. Интеграция, systemd user, документация, T01–T22, полная production
    acceptance, стресс и реальные измерения. Release только после приёмки.

QXSLib HTTP v0.1.0 владеет своим Multi worker, WS — внешним executor.
На транспортном этапе потребуется сохранить это разделение без лишних
потоков на запрос. Публичные HTTP/WS clients v0.1.0 не имеют явного Unix
socket API; перед SDK исследовать совместимое расширение QXSLib отдельно.
Не менять принятый тег, не добавлять второй сетевой стек, не создавать
QXSProviders и не изменять другие QUAXIS репозитории в этом этапе.
