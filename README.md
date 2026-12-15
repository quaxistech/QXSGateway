# QXSGateway

Библиотечно-ориентированный технический слой и самостоятельный сервис взаимодействия с API криптовалютных бирж.
C++23, Linux, CMake 3.28+, Ninja. Нормативный baseline — [SPEC.md](SPEC.md);
согласованный объём пяти бирж и 12 этапов — [ROADMAP.md](ROADMAP.md).
SPEC v1.5 согласует scope пяти бирж, HTTP/WS engines и account/credential identity.

## Текущее состояние

Этапы 1–5 приняты на целевой Ubuntu. Ревизия кода
`2fc0d38f4d5060ead6c5a8c2e101ea9664e5edcf` прошла 73/73 offline,
15/15 live HTTP, 5/5 live WS streams и Binance public time RPC.
Все пять потоков подтвердили subscribe ACK, первый валидный snapshot,
shared payload для двух потребителей и unsubscribe ACK. Фактически 6 WS
connections, 0 reconnects, 0 overflow, natural_drain=true, sessions=0,
acceptance_passed=true. BingX r6 устраняет ранее обнаруженную ошибку ACK
с пустым dataType; фактические snapshot и отписка теперь подтверждены.
Diagnostic capture доступен только через
`gatewayd --probe-ws-bingx exchanges --capture-public-frames`;
обычный probe и daemon не выводят RAW кадры. Secure Execution + Client Access (этап 6): см. запись приёмки ниже.
Кандидат private REST gate, durable intent, time refresh и read-only recovery прошёл 82/82 offline, 15/15 HTTP, 5/5 WS + RPC на commit `397631c4d97c9d42686fed88ed9e38a79d5bdca4`. Текущая поставка интегрирует Foundation Runtime, ресурсный admission, CredentialStore, safe private read retry и async streaming SDK; миграция на QXSLib v0.2.0 принята (85/85 offline, 15/15 HTTP, 5/5 WS и RPC на 198c95b). На 858d5fb подтверждены private WS/RPC, RAW binary, native Unix/WSS SDK, 85/85 offline, 15/15 HTTP, 5/5 WS + RPC и distinct-UID IPC. Предыдущая поставка: Debug/Release 28/28, ASan/UBSan 27/28, distinct-UID IPC пройден. Добавлены durable credential lifecycle, per-message clock refresh и fair worker admission. Production private endpoints не активированы.

**Приёмка этапа 6:** подтверждены 94/94 offline (29 Debug, 29 Release, 29 ASan/UBSan, 7 TSan), 5 каталогов, 15/15 live public HTTP, 5/5 live WS + 1/1 RPC, distinct-UID group IPC. Подробности и границы — `docs/stage6-acceptance.md`.
Границы и запуск — [docs/secure-execution.md](docs/secure-execution.md).
Пять бирж, 351 REST (Bitget: 337), 28 каталогизированных WS, 1 WS RPC, 39 профилей. Семь дополнительных приватных Bitget WS зарегистрированы в trusted runtime. r20 принят как checkpoint `0a4b9144b41a9e3f7e6dd0f5a19102946977c3c9` (148 offline, 64 HTTP, 8 WS, 1 RPC); новый кандидат этапа 7: [Bitget r21 — публичные JSON WebSocket](docs/bitget-stage7-r21.md). Этап 7 не принят.
Принятый этап 5 — общий public WS manager поверх QXS::websocket, multiplexing,
fan-out, ACK/snapshot, heartbeat, bounded gzip, reconnect/epoch, capacity leases,
shared RateLimiter и public RPC correlation. Публичный build-tree target:
`QXSGateway::websocket`, заголовок `<quaxis/gateway/websocket.hpp>`.
`gatewayd --probe-http exchanges` — 64 callable public reads; 19 отдельных RAW probes, из них 3 ожидаемых upstream-отказа (не success). `gatewayd --probe-ws exchanges`
— восемь public streams, включая три Bitget SBE, с двумя внутренними потребителями и Binance public time RPC.
Обычный `gatewayd --config` сохраняет диагностический lifecycle без listener.
Входящий сервис запускается явно через `gatewayd --serve` с защищённой access policy. `--check-catalog-set` остаётся offline: `activated=false`,
`executable_operations=0`. Никаких API keys, private/write или произвольного URL.
Общие ACL, SDK и secure execution приняты в этапе 6 в зафиксированных границах. Полные биржевые адаптеры, production private auth, delta/sequence/CRC hooks и production deployment ещё не приняты. Не устанавливать как production gateway и не передавать ключи.

## Зависимость QXSLib

Нужен чистый локальный checkout `v0.2.0`, commit
`6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`. По умолчанию соседний каталог
`../QXSLib`. CMake проверяет HEAD, локальный тег, состояние tracked и
untracked файлов на configure и build. Ignored build-артефакты допустимы.
Используется `add_subdirectory`; автоматического скачивания и повторного
запуска полной приёмки QXSLib нет. Для другого пути задайте
`-DQXSLIB_SOURCE_DIR=/absolute/path/to/QXSLib` при конфигурации каждого
нужного preset. Требуются установленные зависимости принятой QXSLib:
Boost.JSON, spdlog, CLI11 и C++23 toolchain, а для тестов — Python 3.
Для HTTP нужны принятые QXSLib зависимости: libcurl >= 8.10 с OpenSSL backend, OpenSSL >= 3, Boost.URL; для локальных TLS-тестов openssl CLI. Для gzip — zlib development headers/library (Ubuntu: zlib1g-dev). Для кандидата этапа 6 дополнительно нужны SQLite development headers/library (Ubuntu: libsqlite3-dev) ; потоковый SDK использует нативный QXS::websocket (libcurl WS API не требуется). PostgreSQL не нужен.

## Сборка и тестирование

```bash
cmake --preset debug
cmake --build --preset debug --parallel 1
ctest --preset debug
```

Другие presets: `release`, `asan`, `tsan`. Полная проверка текущего этапа:

```bash
python3 scripts/check_gateway.py --phase all --jobs 1
```

Логи и JUnit: `build/gateway-checks/`. 42 теста в Debug,
Release и ASan/UBSan, 7 в TSan (133 ожидаемых теста суммарно).
Фактические результаты фиксируются после запуска на целевой Ubuntu.
TSan включает domain, ResourceBudget, Runtime, rate limiter, native
CommandJournal/SQLite, Upgrade grant и fair admission/control permit. JSON/Config, catalog, HTTP/WS
execution/transport, PolicySlot, daemon и IPC SDK не включены.

Offline validation: `gatewayctl config validate --settings PATH --access PATH --catalog PATH`.
Можно проверять отдельные файлы независимо. `gatewayctl diagnostics` — SDK status.


## Подключение каталога как C++23-библиотеки

Текущий публичный build-tree API предназначен для offline inspection и
подготовки wire contracts; ни сеть, ни секреты не активируются. В родительском
CMake-проекте, до самостоятельного подключения QXSLib, можно использовать:

```cmake
cmake_minimum_required(VERSION 3.28)
project(my_application LANGUAGES CXX)
set(QXSGATEWAY_BUILD_DAEMON OFF CACHE BOOL "" )
set(QXSGATEWAY_BUILD_TESTS OFF CACHE BOOL "" )
add_subdirectory(/absolute/path/to/QXSGateway gateway-build)
add_executable(my_application main.cpp)
target_link_libraries(my_application PRIVATE QXSGateway::catalog)
```

```cpp
#include <quaxis/gateway/catalog.hpp>
#include <cstdlib>

int main(int argc, char** argv) {
    namespace cat = quaxis::gateway::catalog;
    if (argc != 2) return EXIT_FAILURE;
    auto registry = quaxis::gateway::exchanges::builtin_registry();
    if (!registry) return EXIT_FAILURE;
    cat::MultiStore store(std::move(*registry));
    auto loaded = store.initialize(argv[1]);
    if (!loaded) return EXIT_FAILURE;
    auto revision = (*loaded)->exchange("bitget");
    if (!revision) return EXIT_FAILURE;
    auto prepared = cat::prepare_public_http(*revision, "bitget.uta.market.time", "{}");
    return prepared ? EXIT_SUCCESS : EXIT_FAILURE;
}
```

Аргумент программы — путь к `exchanges/`. Дополнительные build-tree targets:
`QXSGateway::domain`, `QXSGateway::runtime`, `QXSGateway::config`.
Владелец QXSLib в таком дереве — Gateway; сначала добавить Gateway, затем
использовать созданные QXS targets в parent, не подключать QXSLib второй раз.
Нет install/export package или стабильного ABI. `QXSGateway::http` — технический build-tree execution API для доверенного владельца daemon/runtime, не клиентский SDK и не разрешение независимых pools каждого приложения. При standalone сборке daemon/tests по умолчанию включены.
В кандидате доступен build-tree `QXSGateway::client` и `gatewayctl`; независимые сетевые процессы
не должны обходить shared budgets, ACL и journal. Для нескольких приложений
рекомендуется один gatewayd с общими соединениями/квотами.

## Запуск ядра после сборки

```bash
./build/debug/gatewayd --version
./build/debug/gatewayd --check-catalog exchanges/bitget
./build/debug/gatewayd --check-catalog exchanges/binance --catalog-exchange binance
./build/debug/gatewayd --check-catalog-set exchanges
./build/debug/gatewayd --probe-http exchanges
./build/debug/gatewayd --probe-ws exchanges
./build/debug/gatewayd --config config/gateway.example.json --check-config
./build/debug/gatewayd --config config/gateway.example.json --diagnostics
./build/debug/gatewayd --config config/gateway.example.json
```

`--check-catalog` проверяет документированную кандидатную ревизию, не запускает
сеть и не означает готовность API. По умолчанию используется Bitget,
для другой биржи требуется явный `--catalog-exchange`.
`--check-catalog-set` требует все зарегистрированные каталоги сразу,
выводит отдельные ревизии и суммарные счётчики; сетевой доступ не включается.
`--probe-http` явно выполняет 64 callable public reads; `--probe-ws` проверяет 8 public streams и 1 RPC, включая fan-out и unsubscribe ACK. По каждой операции обязательны subscribe ACK, snapshot, shared payload, unsubscribe ACK и отсутствие NACK; также отсутствие overflow и естественный drain до shutdown. `--probe-ws-bingx exchanges` — отдельная диагностика одного публичного потока, не замена полной приёмки. Печатается ограниченная диагностика стадий, кодов и счётчиков без raw payload; внешний доступ может быть недоступен. `--check-config` не создаёт workers, слушателей или хранилищ.
`--diagnostics` выполняет полный lifecycle ядра и завершает процесс.
Обычный запуск ожидает SIGINT/SIGTERM, остановить Ctrl+C. Стандартный
вывод — локальные JSON-снимки при старте и завершении, stderr — лог QXSLib.
`--config` обязателен для запуска; конфигурация не содержит секретов.

Подробности: [docs/foundation.md](docs/foundation.md).
Формат исходного REST-загрузчика: [docs/catalog.md](docs/catalog.md)
(историческое описание принятой ревизии до мультибиржевого расширения).
Контракт REST и точная подготовка запроса: [docs/rest-contract.md](docs/rest-contract.md).
Текущий общий реестр и снимки: [docs/multi-exchange-catalog.md](docs/multi-exchange-catalog.md).
Исходные контракты и аудит UTA: [docs/bitget-contracts.md](docs/bitget-contracts.md).
Протокольные контракты: [docs/protocol-contract.md](docs/protocol-contract.md).

Граница этапа 3, общие квоты и advanced contracts: [docs/stage3-acceptance.md](docs/stage3-acceptance.md).

Описание HTTP execution и граница приёмки: [docs/http-execution.md](docs/http-execution.md).

Описание WebSocket execution и граница приёмки: [docs/ws-execution.md](docs/ws-execution.md).

Bitget r22: [private UTA WebSocket contracts and unsubscribe drain](docs/bitget-stage7-r22.md).

Bitget r23: [оставшиеся UTA REST-контракты, Reality WS и исправление публикации](docs/bitget-stage7-r23.md). Этап 7 не принят.

Bitget r24: [торговый WS RPC, изолированные Demo-профили и hosted MCP transport](docs/bitget-stage7-r24.md). `gatewayd --probe-mcp` выполняет discovery без вызова инструментов; результат не означает полного закрытия этапа 7.

Bitget r25: [OAuth lifecycle и доступ hosted MCP через IPC](docs/bitget-stage7-r25.md). OAuth operator tool, защищённый credential bundle, reviewed tool ACL и journal. Реальные дескрипторы Agent Hub должны быть проверены по discovery; этап 7 остаётся открыт.
