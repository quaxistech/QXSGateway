# QXSGateway

Универсальный сервис технического взаимодействия с API криптовалютных бирж.
C++23, Linux, CMake 3.28+, Ninja. Нормативный документ — [SPEC.md](SPEC.md).

## Текущее состояние

Фундаментальное ядро (этап 3) принято: 18/18 тестов на целевой Ubuntu.
Этап 4 в разработке: проверяемый REST catalog, профиль JSON Schema,
immutable revision и атомарный reload в памяти. Первый адаптер ориентирован
исключительно на UTA V3, текущий UTA WS JSON/RPC, SBE и hosted Agent Hub.
Описаны три документированные публичные UTA REST-операции, но ни одна ещё
не исполняется. Из официального Zudoku извлечены 342 UTA записи (338 уникальных
method/path) в 19 группах. Семантическая проверка endpoint-level, WS/SBE/MCP
и авторизованных профилей не завершена. Каталог проверяется отдельно от Runtime, не активируется
при запуске демона. `ready=false`, `listener_active=false`, `catalog_revision=null`.
Демон не открывает сетевых портов, Unix sockets или БД. Не устанавливать
его как production gateway и не передавать ему API-ключи.

## Зависимость QXSLib

Нужен чистый локальный checkout `v0.1.0`, commit
`1f0703d459774571bc2e94d3539dd73ed07e4f70`. По умолчанию соседний каталог
`../QXSLib`. CMake проверяет HEAD, локальный тег, состояние tracked и
untracked файлов на configure и build. Ignored build-артефакты допустимы.
Используется `add_subdirectory`; автоматического скачивания и повторного
запуска полной приёмки QXSLib нет. Для другого пути задайте
`-DQXSLIB_SOURCE_DIR=/absolute/path/to/QXSLib` при конфигурации каждого
нужного preset. Требуются установленные зависимости принятой QXSLib:
Boost.JSON, spdlog, CLI11 и C++23 toolchain, а для тестов — Python 3.
На этом этапе libcurl, OpenSSL, SQLite, PostgreSQL и Boost.URL не нужны.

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

Логи и JUnit: `build/gateway-checks/`. Ожидается 9 тестов в Debug,
Release и ASan/UBSan, 3 в TSan (30 зарегистрированных тестов суммарно).
TSan покрывает domain, ResourceBudget и Runtime; JSON/Config, catalog и полноценный
launcher не собираются в этом профиле в соответствии с принятой QXSLib
матрицей. Это ограничение, а не утверждение о TSan-проверке всего демона.
Скрипт не меняет исходники, Git index, коммиты и удалённый репозиторий.
После восстановления файлов из архива, если сохранены старые timestamps,
один раз используйте `--clean`. В обычной работе нужна incremental build.

## Запуск ядра после сборки

```bash
./build/debug/gatewayd --version
./build/debug/gatewayd --check-catalog exchanges/bitget
./build/debug/gatewayd --config config/gateway.example.json --check-config
./build/debug/gatewayd --config config/gateway.example.json --diagnostics
./build/debug/gatewayd --config config/gateway.example.json
```

`--check-catalog` проверяет документированную кандидатную ревизию, не запускает сеть и не означает готовность API.
`--check-config` не создаёт workers, слушателей или хранилищ.
`--diagnostics` выполняет полный lifecycle ядра и завершает процесс.
Обычный запуск ожидает SIGINT/SIGTERM, остановить Ctrl+C. Стандартный
вывод — локальные JSON-снимки при старте и завершении, stderr — лог QXSLib.
`--config` обязателен для запуска; конфигурация не содержит секретов.

Подробности: [docs/foundation.md](docs/foundation.md).

Формат и границы текущего каталога: [docs/catalog.md](docs/catalog.md).
Исходные контракты и аудит: [docs/bitget-contracts.md](docs/bitget-contracts.md).
