# ============================================================
# QXSGateway — основная конфигурация системы сборки.
# ============================================================

# Минимальная версия CMake.
cmake_minimum_required(VERSION 3.28)

# Название проекта, текущая версия и используемый язык.
project(
    QXSGateway
    VERSION 0.1.0
    DESCRIPTION "Cryptocurrency Exchange Connectivity Gateway"
    LANGUAGES CXX
)

# ============================================================
# Настройки языка C++.
# ============================================================

# Используем стандарт C++23.
set(CMAKE_CXX_STANDARD 23)

# Запрещаем автоматический переход на более старый стандарт.
# Если компилятор не поддерживает C++23, конфигурация
# проекта должна завершиться ошибкой.
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Отключаем нестандартные расширения компилятора GNU.
# Предпочитаем стандартный C++23.
set(CMAKE_CXX_EXTENSIONS OFF)

# Отключаем автоматическое сканирование модулей C++20/23.
#
# В проекте используются традиционные заголовочные файлы,
# поэтому дополнительный анализ зависимостей модулей
# на данном этапе не требуется.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Создаём compile_commands.json.
# Этот файл содержит команды компиляции каждого файла
# и используется средствами анализа кода в VS Code.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ============================================================
# Поиск внешних библиотек.
# ============================================================

# Boost.JSON.
# Базовые заголовочные файлы Boost также содержат
# Boost.Asio и Boost.Beast.
find_package(Boost 1.83 CONFIG REQUIRED COMPONENTS json)

# Библиотека для выполнения HTTP/HTTPS-запросов.
find_package(CURL REQUIRED)

# Библиотека криптографии и TLS.
find_package(OpenSSL 3.0 REQUIRED)

# Библиотека локального технического журнала.
find_package(SQLite3 REQUIRED)

# Поддержка многопоточности.
find_package(Threads REQUIRED)

# ============================================================
# Общие параметры компиляции.
# ============================================================

# INTERFACE — специальная цель CMake, которая сама
# не создаёт исполняемый файл или библиотеку.
# Она хранит настройки, используемые другими целями.
add_library(qxs_build_options INTERFACE)

# Настраиваем предупреждения компилятора.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")

    target_compile_options(
        qxs_build_options
        INTERFACE
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wshadow
    )

endif()

# ============================================================
# Основное исполняемое приложение.
# ============================================================

# Создаём исполняемый файл gatewayd.
add_executable(
    gatewayd
    apps/gatewayd/main.cpp
)

# Передаём версию проекта в исходный код C++.
# Благодаря этому версия хранится в одном месте — CMake.
target_compile_definitions(
    gatewayd
    PRIVATE
        QXS_GATEWAY_VERSION="${PROJECT_VERSION}"
)

# Подключаем общие параметры компиляции.
target_link_libraries(
    gatewayd
    PRIVATE
        qxs_build_options
)

# ============================================================
# Автоматическое тестирование.
# ============================================================

# Подключаем стандартную систему тестирования CTest.
include(CTest)

# Тесты собираются, если BUILD_TESTING включён.
if(BUILD_TESTING)

    # Создаём программу проверки зависимостей.
    add_executable(
        qxs_dependency_test
        tests/unit/dependency_test.cpp
    )

    # Подключаем все основные библиотеки проекта.
    target_link_libraries(
        qxs_dependency_test
        PRIVATE
            qxs_build_options
            Boost::json
            CURL::libcurl
            OpenSSL::SSL
            OpenSSL::Crypto
            SQLite::SQLite3
            Threads::Threads
    )

    # Регистрируем тест проверки библиотек.
    add_test(
        NAME dependencies
        COMMAND qxs_dependency_test
    )

    # Регистрируем тест запуска основной программы.
    add_test(
        NAME gateway_version
        COMMAND gatewayd --version
    )

endif()
