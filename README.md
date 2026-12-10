# QXSGateway

Универсальный сервис технического взаимодействия с API криптовалютных бирж.
C++23, Linux, CMake 3.28+, Ninja. Нормативный документ — [SPEC.md](SPEC.md).

## Текущее состояние

Этап 3: фундаментальное ядро. Первый будущий адаптер — Bitget. На этом
этапе `gatewayd` запускает QXSLib Runtime, проверяет конфигурацию, выводит
локальные диагностические снимки и штатно останавливается по SIGINT/SIGTERM.
Каталог, входящий API, SDK, реальные биржевые операции и transport ещё не
подключены. `ready=false`, `listener_active=false`, `catalog_revision=null`.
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
python3 scripts/check_stage3.py --phase all --jobs 1
```

Логи и JUnit: `build/stage3-checks/`. Ожидается 5 тестов в Debug,
Release и ASan/UBSan, 3 в TSan (18 зарегистрированных тестов суммарно).
TSan покрывает domain, ResourceBudget и Runtime; JSON/Config и полноценный
launcher не собираются в этом профиле в соответствии с принятой QXSLib
матрицей. Это ограничение, а не утверждение о TSan-проверке всего демона.
Скрипт не меняет исходники, Git index, коммиты и удалённый репозиторий.

## Запуск ядра после сборки

```bash
./build/debug/gatewayd --version
./build/debug/gatewayd --config config/gateway.example.json --check-config
./build/debug/gatewayd --config config/gateway.example.json --diagnostics
./build/debug/gatewayd --config config/gateway.example.json
```

`--check-config` не создаёт workers, слушателей или хранилищ.
`--diagnostics` выполняет полный lifecycle ядра и завершает процесс.
Обычный запуск ожидает SIGINT/SIGTERM, остановить Ctrl+C. Стандартный
вывод — локальные JSON-снимки при старте и завершении, stderr — лог QXSLib.
`--config` обязателен для запуска; конфигурация не содержит секретов.

Подробности: [docs/foundation.md](docs/foundation.md).
