cmake_minimum_required(VERSION 3.28)
project(QXSGateway VERSION 0.1.0
    DESCRIPTION "Cryptocurrency Exchange Connectivity Gateway" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Санитайзер должен инструментировать и Gateway, и подключаемые архивы.
# Нельзя смешивать ASan и TSan в одном процессе.
set(GATEWAY_SANITIZER "none" CACHE STRING "none, address, thread")
set_property(CACHE GATEWAY_SANITIZER PROPERTY STRINGS none address thread)
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "Gateway requires GCC or Clang on Linux")
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Gateway requires Linux")
endif()
if(GATEWAY_SANITIZER STREQUAL "address")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
        -fno-sanitize-recover=all -fno-pie)
    add_link_options(-fsanitize=address,undefined -no-pie)
elseif(GATEWAY_SANITIZER STREQUAL "thread")
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
elseif(NOT GATEWAY_SANITIZER STREQUAL "none")
    message(FATAL_ERROR "Unknown GATEWAY_SANITIZER")
endif()
# Принятая QXSLib проверена с Werror; распространяем его на оба дерева.
add_compile_options(-Werror)

# ResourceBudget использует std::mutex/std::jthread; общий Threads target
# виден и QXSLib в дочерней директории.
find_package(Threads REQUIRED)
include(cmake/QXSLib.cmake)

add_library(gateway_build_options INTERFACE)
target_compile_options(gateway_build_options INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow)

# Модуль без JSON отделён для настоящего TSan-теста, а не для заглушек.
add_library(gateway_domain STATIC src/core/contracts.cpp src/core/resources.cpp)
target_include_directories(gateway_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(gateway_domain PUBLIC QXS::core Threads::Threads PRIVATE gateway_build_options)

add_library(gateway_runtime STATIC src/core/application.cpp)
target_link_libraries(gateway_runtime PUBLIC gateway_domain QXS::runtime
    PRIVATE gateway_build_options)

if(NOT GATEWAY_SANITIZER STREQUAL "thread")
    add_library(gateway_config STATIC src/core/config.cpp src/core/request.cpp)
    target_link_libraries(gateway_config PUBLIC gateway_domain QXS::config
        PRIVATE gateway_build_options)
    # Каталог использует строгий JSON QXSLib, поэтому следует тому же
    # ограничению TSan, что и config. Не создаём подмену реализации.
    add_library(gateway_catalog STATIC src/catalog/schema.cpp src/catalog/catalog.cpp
        src/exchanges/bitget/catalog_policy.cpp)
    target_link_libraries(gateway_catalog PUBLIC gateway_domain QXS::config
        PRIVATE gateway_build_options)
    add_executable(gatewayd apps/gatewayd/main.cpp)
    target_compile_definitions(gatewayd PRIVATE QXS_GATEWAY_VERSION="${PROJECT_VERSION}")
    target_link_libraries(gatewayd PRIVATE gateway_runtime gateway_config gateway_catalog
        QXS::process QXS::log QXS::cli gateway_build_options)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(qxs_dependency_test tests/unit/dependency_test.cpp)
    target_link_libraries(qxs_dependency_test PRIVATE gateway_runtime gateway_build_options)
    add_test(NAME gateway.dependencies COMMAND qxs_dependency_test)
    add_executable(gateway_domain_test tests/unit/domain_test.cpp)
    target_link_libraries(gateway_domain_test PRIVATE gateway_domain gateway_build_options)
    add_test(NAME gateway.domain COMMAND gateway_domain_test)
    add_executable(gateway_application_test tests/unit/application_test.cpp)
    target_link_libraries(gateway_application_test PRIVATE gateway_runtime gateway_build_options)
    add_test(NAME gateway.application COMMAND gateway_application_test)
    set_tests_properties(gateway.dependencies gateway.domain gateway.application PROPERTIES TIMEOUT 30)
    if(TARGET gatewayd)
        add_executable(gateway_config_test tests/unit/config_test.cpp)
        target_link_libraries(gateway_config_test PRIVATE gateway_config gateway_build_options)
        add_test(NAME gateway.config COMMAND gateway_config_test)
        add_executable(gateway_schema_test tests/unit/schema_test.cpp)
        target_link_libraries(gateway_schema_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.schema COMMAND gateway_schema_test)
        add_executable(gateway_catalog_test tests/unit/catalog_test.cpp)
        target_link_libraries(gateway_catalog_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.catalog COMMAND gateway_catalog_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges/bitget")
        # Реальные структурные схемы производителя как offline regression
        # fixtures. Исследовательский corpus не активируется в runtime.
        add_executable(gateway_source_contracts_test tests/unit/source_contracts_test.cpp)
        target_link_libraries(gateway_source_contracts_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.source_contracts COMMAND gateway_source_contracts_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges/bitget/research/contracts")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_test(NAME gateway.source_import COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/import_bitget_contracts_test.py")
        set_tests_properties(gateway.source_contracts gateway.source_import PROPERTIES TIMEOUT 120)
        add_test(NAME gateway.lifecycle COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lifecycle.py"
            "$<TARGET_FILE:gatewayd>" "${CMAKE_CURRENT_SOURCE_DIR}/config/gateway.example.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges/bitget")
        set_tests_properties(gateway.config gateway.lifecycle gateway.schema gateway.catalog PROPERTIES TIMEOUT 60)
    endif()
endif()
