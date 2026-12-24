# QXSGateway

Библиотечно-ориентированный технический слой и самостоятельный сервис взаимодействия с API криптовалютных бирж.
C++23, Linux, CMake 3.28+, Ninja. Нормативный baseline — [SPEC.md](SPEC.md);
порядок реализации и принятый объём — [ROADMAP.md](ROADMAP.md).
Цель текущей production-приёмки: Bitget UTA + Bybit V5 в одном Gateway.

## Текущее состояние

Этапы 1–6 приняты в границах [ROADMAP.md](ROADMAP.md). **Релиз `v0.1.0`**
зафиксирован для ограниченной локальной эксплуатации публичных API
(`Bitget UTA` и `Bybit V5`) и интеграции прикладных сервисов (`QXSAdmin`,
`QXSList`), без подтверждения готовности к реальной торговле. Состояние и
доказательства приведены в [матрице приёмки](docs/production-acceptance.md).
Действующие контракты BingX (включая подписанные чтения), Binance и Gate.io
сохраняются в каталоге и входят в обязательную регрессию.

Bitget r26 содержит 358 REST-дескрипторов, включая 14 Demo, и 32 WS
с Reality, SBE и Demo. Bybit r7 — 26 публичных и шесть подписанных
чтений, внутренний proof и 40 публичных WS для четырёх категорий. Отдельно
зарегистрированы 14 приватных потоков и 12 торговых RPC Bitget live/demo;
у Binance есть публичный WS RPC `time`. Наличие дескриптора или
доверенной runtime-привязки не означает private live-верификацию.

Для [QXSAdmin](docs/secure-execution.md#qxsadmin) доступны локальные
`gatewayctl snapshot`, `reload-checked`, `reconcile-checked` и соответствующие
маршруты `QXSGateway::client`. Общие компоненты и подключение клиентов описаны в
[docs/secure-execution.md](docs/secure-execution.md); актуальные
контракты и ограничения Bitget — в [docs/bitget-contracts.md](docs/bitget-contracts.md),
проверка предпосылок ТЗ BingX Bot Copy — в [docs/bingx-bot-copy-feasibility.md](docs/bingx-bot-copy-feasibility.md).
Исходный корпус актуального Bybit V5, без старых версий и без runtime-активации, —
в [docs/bybit-api-corpus.md](docs/bybit-api-corpus.md).

## Зависимость QXSLib

Нужен чистый локальный checkout `v0.2.1`, commit
`d25e677e8cef78e8b44e9b5658808e13611fd334`. По умолчанию соседний каталог
`../QXSLib`. CMake проверяет HEAD, локальный тег, состояние tracked и
untracked файлов на configure и build. Ignored build-артефакты допустимы.
Используется `add_subdirectory`; автоматического скачивания и повторного
запуска полной приёмки QXSLib нет. Для другого пути задайте
`-DQXSLIB_SOURCE_DIR=/absolute/path/to/QXSLib` при конфигурации каждого
нужного preset. Требуются установленные зависимости принятой QXSLib:
Boost.JSON, spdlog, CLI11 и C++23 toolchain, а для тестов — Python 3.
Для HTTP нужны принятые QXSLib зависимости: libcurl >= 8.10 с OpenSSL backend, OpenSSL >= 3, Boost.URL; для локальных TLS-тестов openssl CLI. Для gzip — zlib development headers/library (Ubuntu: zlib1g-dev). Для кандидата этапа 6 дополнительно нужны SQLite development headers/library (Ubuntu: libsqlite3-dev) ; потоковый SDK использует нативный QXS::websocket (libcurl WS API не требуется). PostgreSQL не нужен.

Если родительское приложение использует PostgreSQL, задайте
`QXSGATEWAY_ENABLE_QXSLIB_POSTGRES=ON` перед `add_subdirectory(QXSGateway)`.
Это подключит `QXS::postgres` из того же закреплённого QXSLib и потребует
libpq development files. Приложение линкует `QXSGateway::client`,
`QXS::postgres`, `QXS::json` и `QXS::log`; журнал Gateway остаётся на SQLite.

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

Логи и JUnit: `build/gateway-checks/`. Скрипт проверяет точный состав матрицы
и отклоняет пропущенные сценарии. Для сборки с нуля используйте `--clean`.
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

## Локальная установка и пользовательский systemd

```bash
cmake --install build/release --prefix "$HOME/.local"
mkdir -p "$HOME/.config/quaxis-gateway" && chmod 700 "$HOME/.config/quaxis-gateway"
# Создайте ~/.config/quaxis-gateway/access.json (chmod 600) с публичными grants
~/.local/bin/gatewayctl config validate \
  --access "$HOME/.config/quaxis-gateway/access.json" \
  --catalog "$HOME/.local/share/quaxis-gateway/exchanges"
install -Dm644 deploy/systemd/quaxis-gateway.service \
  "$HOME/.config/systemd/user/quaxis-gateway.service"
systemctl --user daemon-reload
systemctl --user enable --now quaxis-gateway.service
```

Управление и диагностика локального демона (Unix IPC `$XDG_RUNTIME_DIR/quaxis-gateway/gateway.sock`,
без внешних TCP-слушателей):

```bash
systemctl --user status quaxis-gateway.service
journalctl --user -u quaxis-gateway.service -n 50 --no-pager
~/.local/bin/gatewayctl health
~/.local/bin/gatewayctl status
~/.local/bin/gatewayctl diagnostics
~/.local/bin/gatewayctl capabilities
~/.local/bin/gatewayctl snapshot
# printf '{"if_match":"<token>"}\n' | ~/.local/bin/gatewayctl reload-checked
```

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
`--probe-http` выполняет безопасные публичные чтения; `--probe-ws`
проверяет публичные потоки и Binance `time` RPC, включая fan-out,
subscribe/unsubscribe ACK и естественный drain. `--probe-ws-bingx exchanges`
изолирует семь потоков BingX (с `--capture-public-frames` — только depth5).
Эти проверки используют общие
движки без входящего listener. `--check-config` не создаёт workers,
слушателей или хранилищ.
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

`gatewayd --probe-mcp` выполняет discovery Agent Hub без вызова инструментов.
Допуск проверенных действий через Unix IPC и публичная проверка OAuth
описаны в [docs/bitget-contracts.md](docs/bitget-contracts.md).
