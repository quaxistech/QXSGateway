cmake_minimum_required(VERSION 3.28)
project(QXSGateway VERSION 0.1.0
    DESCRIPTION "Cryptocurrency Exchange Connectivity Gateway" LANGUAGES CXX)

option(QXSGATEWAY_BUILD_DAEMON "Build the standalone Gateway daemon" ${PROJECT_IS_TOP_LEVEL})
option(QXSGATEWAY_BUILD_TESTS "Build Gateway tests" ${PROJECT_IS_TOP_LEVEL})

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
if(NOT GATEWAY_SANITIZER STREQUAL "thread")
    # CURL::libcurl нужен HTTP adapter только для типизированных CURLcode.
    # Сам сетевой transport остаётся в QXS::http.
    find_package(CURL 8.10 REQUIRED)
    find_package(ZLIB REQUIRED)
endif()
include(cmake/QXSLib.cmake)

add_library(gateway_build_options INTERFACE)
target_compile_options(gateway_build_options INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow)

# Модуль без JSON отделён для настоящего TSan-теста, а не для заглушек.
add_library(gateway_domain STATIC src/core/contracts.cpp src/core/resources.cpp)
target_include_directories(gateway_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(gateway_domain PUBLIC cxx_std_23)
add_library(QXSGateway::domain ALIAS gateway_domain)
target_link_libraries(gateway_domain PUBLIC QXS::core Threads::Threads PRIVATE gateway_build_options)

add_library(gateway_runtime STATIC src/core/application.cpp)
target_link_libraries(gateway_runtime PUBLIC gateway_domain QXS::runtime
    PRIVATE gateway_build_options)

add_library(QXSGateway::runtime ALIAS gateway_runtime)

# Общий rate limiter не зависит от JSON или transport; отдельная TSan
# регрессия, доступен будущему HTTP и WS dispatcher.
add_library(gateway_rate STATIC src/execution/rate_limiter.cpp)
target_include_directories(gateway_rate PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(gateway_rate PUBLIC cxx_std_23)
target_link_libraries(gateway_rate PUBLIC Threads::Threads PRIVATE gateway_build_options)
add_library(QXSGateway::rate ALIAS gateway_rate)

# Native journal has no JSON dependency and is tested in TSan too.
add_library(gateway_journal STATIC src/access/command_journal.cpp)
target_link_libraries(gateway_journal PUBLIC gateway_domain QXS::journal QXS::crypto QXS::encoding PRIVATE gateway_build_options)
add_library(QXSGateway::journal ALIAS gateway_journal)
if(NOT GATEWAY_SANITIZER STREQUAL "thread")
    add_library(gateway_config STATIC src/core/config.cpp src/core/request.cpp)
    target_link_libraries(gateway_config PUBLIC gateway_domain QXS::config
        PRIVATE gateway_build_options)
    # Каталог использует строгий JSON QXSLib, поэтому следует тому же
    # ограничению TSan, что и config. Не создаём подмену реализации.
    add_library(gateway_catalog STATIC src/catalog/schema.cpp src/catalog/catalog.cpp
        src/catalog/registry.cpp src/catalog/http_contract.cpp src/catalog/protocol_contract.cpp
        src/catalog/quota_contract.cpp src/catalog/advanced_contract.cpp
        src/exchanges/registry.cpp src/exchanges/protocol_policy.cpp
        src/exchanges/bitget/catalog_policy.cpp src/exchanges/bitget/sbe.cpp)
    target_link_libraries(gateway_catalog PUBLIC gateway_domain QXS::config QXS::encoding QXS::crypto
        PRIVATE gateway_build_options)
    add_library(QXSGateway::catalog ALIAS gateway_catalog)
    add_library(QXSGateway::config ALIAS gateway_config)
    add_library(gateway_http_execution STATIC src/execution/http_engine.cpp src/execution/mcp_client.cpp
        src/execution/http_response.cpp src/execution/qxs_http_transport.cpp src/exchanges/http_policy.cpp)
    target_link_libraries(gateway_http_execution PUBLIC gateway_catalog gateway_rate QXS::http
        PRIVATE CURL::libcurl gateway_build_options)
    add_library(QXSGateway::http ALIAS gateway_http_execution)
    add_library(gateway_ws_execution STATIC src/execution/ws_engine.cpp
        src/execution/ws_codec.cpp src/execution/qxs_ws_transport.cpp)
    target_link_libraries(gateway_ws_execution PUBLIC gateway_catalog gateway_rate QXS::websocket gateway_http_execution
        PRIVATE ZLIB::ZLIB gateway_build_options)
    add_library(QXSGateway::websocket ALIAS gateway_ws_execution)
    # QXS::server/journal остаются владельцами сетевых и DB протоколов.
    find_package(OpenSSL 3.0 REQUIRED)
    add_library(gateway_access STATIC src/access/policy.cpp src/access/private_execution.cpp src/access/private_ws.cpp src/access/private_ws_command.cpp src/access/mcp_access.cpp src/access/service.cpp src/exchanges/bitget/private_rest.cpp src/exchanges/bitget/private_ws.cpp src/exchanges/bitget/trading_ws.cpp src/exchanges/bingx/private_rest.cpp src/exchanges/bybit/private_rest.cpp src/exchanges/bybit/rest_signing.cpp src/exchanges/bybit/account_inspection.cpp)
    target_link_libraries(gateway_access PUBLIC gateway_config gateway_http_execution gateway_ws_execution
        QXS::server gateway_journal QXS::crypto QXS::concurrency gateway_runtime PRIVATE OpenSSL::Crypto gateway_build_options)
    add_library(QXSGateway::access ALIAS gateway_access)
    set_source_files_properties(src/access/service.cpp PROPERTIES COMPILE_DEFINITIONS
        "QXS_GATEWAY_VERSION=\"${PROJECT_VERSION}\"")
    add_library(quaxis-gateway-client STATIC src/client/client.cpp src/client/async_stream.cpp src/client/stream_frame.cpp)
    target_include_directories(quaxis-gateway-client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(quaxis-gateway-client PRIVATE QXS::json QXS::core QXS::http QXS::websocket OpenSSL::Crypto Threads::Threads gateway_build_options)
    add_library(QXSGateway::client ALIAS quaxis-gateway-client)
    if(QXSGATEWAY_BUILD_DAEMON)
        add_executable(gatewayctl apps/gatewayctl/main.cpp)
        target_include_directories(gatewayctl PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(gatewayctl PRIVATE QXSGateway::client gateway_access gateway_build_options)
        add_executable(gatewayd apps/gatewayd/main.cpp)
        target_compile_definitions(gatewayd PRIVATE QXS_GATEWAY_VERSION="${PROJECT_VERSION}")
        target_link_libraries(gatewayd PRIVATE gateway_runtime gateway_config gateway_catalog gateway_http_execution gateway_ws_execution
            QXS::process QXS::log QXS::cli gateway_access gateway_build_options)
        install(TARGETS gatewayd gatewayctl RUNTIME DESTINATION bin)
        install(DIRECTORY exchanges/ DESTINATION share/quaxis-gateway/exchanges
            PATTERN "research" EXCLUDE)
    endif()
endif()

if(QXSGATEWAY_BUILD_TESTS)
    include(CTest)
endif()
if(QXSGATEWAY_BUILD_TESTS AND BUILD_TESTING)
    add_executable(qxs_dependency_test tests/unit/dependency_test.cpp)
    target_link_libraries(qxs_dependency_test PRIVATE gateway_runtime gateway_build_options)
    add_test(NAME gateway.dependencies COMMAND qxs_dependency_test)
    add_executable(gateway_domain_test tests/unit/domain_test.cpp)
    target_link_libraries(gateway_domain_test PRIVATE gateway_domain gateway_build_options)
    add_test(NAME gateway.domain COMMAND gateway_domain_test)
    add_executable(gateway_application_test tests/unit/application_test.cpp)
    target_link_libraries(gateway_application_test PRIVATE gateway_runtime gateway_build_options)
    add_test(NAME gateway.application COMMAND gateway_application_test)
    add_executable(gateway_rate_limiter_test tests/unit/rate_limiter_test.cpp)
    target_link_libraries(gateway_rate_limiter_test PRIVATE QXSGateway::rate gateway_build_options)
    add_test(NAME gateway.rate_limiter COMMAND gateway_rate_limiter_test)
    set_tests_properties(gateway.dependencies gateway.domain gateway.application gateway.rate_limiter PROPERTIES TIMEOUT 30)
    add_executable(gateway_journal_test tests/unit/command_journal_test.cpp)
    target_link_libraries(gateway_journal_test PRIVATE gateway_journal gateway_build_options)
    add_test(NAME gateway.command_journal COMMAND gateway_journal_test)
    add_executable(gateway_ws_upgrade_test tests/unit/ws_upgrade_test.cpp)
    target_link_libraries(gateway_ws_upgrade_test PRIVATE gateway_domain Threads::Threads gateway_build_options)
    add_test(NAME gateway.ws_upgrade COMMAND gateway_ws_upgrade_test)
    set_tests_properties(gateway.command_journal gateway.ws_upgrade PROPERTIES TIMEOUT 60)
    add_executable(gateway_admission_test tests/unit/admission_test.cpp)
    target_link_libraries(gateway_admission_test PRIVATE gateway_domain Threads::Threads gateway_build_options)
    add_test(NAME gateway.admission COMMAND gateway_admission_test)
    set_tests_properties(gateway.admission PROPERTIES TIMEOUT 30)
    if(TARGET gateway_catalog)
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
        add_executable(gateway_multi_catalog_test tests/unit/multi_catalog_test.cpp)
        target_link_libraries(gateway_multi_catalog_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.multi_catalog COMMAND gateway_multi_catalog_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        add_executable(gateway_http_contract_test tests/unit/http_contract_test.cpp)
        target_link_libraries(gateway_http_contract_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.http_contract COMMAND gateway_http_contract_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        add_executable(gateway_protocol_contract_test tests/unit/protocol_contract_test.cpp)
        target_link_libraries(gateway_protocol_contract_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.protocol_contract COMMAND gateway_protocol_contract_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        # Проверяем именно публичный build-tree target как потребитель библиотеки.
        add_executable(gateway_quota_contract_test tests/unit/quota_contract_test.cpp)
        target_link_libraries(gateway_quota_contract_test PRIVATE QXSGateway::catalog gateway_build_options)
        add_test(NAME gateway.quota_contract COMMAND gateway_quota_contract_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        add_executable(gateway_advanced_contract_test tests/unit/advanced_contract_test.cpp)
        target_link_libraries(gateway_advanced_contract_test PRIVATE QXSGateway::catalog gateway_build_options)
        add_test(NAME gateway.advanced_contract COMMAND gateway_advanced_contract_test)
        # Реальные структурные схемы производителя как offline regression
        # fixtures. Исследовательский corpus не активируется в runtime.
        add_executable(gateway_source_contracts_test tests/unit/source_contracts_test.cpp)
        target_link_libraries(gateway_source_contracts_test PRIVATE gateway_catalog gateway_build_options)
        add_test(NAME gateway.source_contracts COMMAND gateway_source_contracts_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges/bitget/research/contracts")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        find_program(GATEWAY_OPENSSL_EXECUTABLE NAMES openssl REQUIRED)
        add_executable(gateway_http_engine_test tests/unit/http_engine_test.cpp)
        target_link_libraries(gateway_http_engine_test PRIVATE QXSGateway::http gateway_build_options)
        add_test(NAME gateway.http_engine COMMAND gateway_http_engine_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        add_executable(gateway_http_pool_test tests/integration/http_pool_test.cpp)
        target_link_libraries(gateway_http_pool_test PRIVATE QXSGateway::http gateway_build_options)
        add_test(NAME gateway.http_pool COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/http_pool_fixture.py"
            "$<TARGET_FILE:gateway_http_pool_test>" "${GATEWAY_OPENSSL_EXECUTABLE}")
        set_tests_properties(gateway.http_engine gateway.http_pool PROPERTIES TIMEOUT 90)
        add_executable(gateway_ws_codec_test tests/unit/ws_codec_test.cpp)
        target_link_libraries(gateway_ws_codec_test PRIVATE QXSGateway::websocket ZLIB::ZLIB gateway_build_options)
        add_test(NAME gateway.ws_codec COMMAND gateway_ws_codec_test)
        add_executable(gateway_ws_engine_test tests/unit/ws_engine_test.cpp)
        target_link_libraries(gateway_ws_engine_test PRIVATE QXSGateway::websocket gateway_build_options)
        add_test(NAME gateway.ws_engine COMMAND gateway_ws_engine_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        # Отдельная регрессия всего пути BingX: controlled stop, gzip,
        # heartbeat, matching ACK, generation и независимость Binance.
        add_executable(gateway_ws_bingx_test tests/unit/ws_bingx_test.cpp)
        target_link_libraries(gateway_ws_bingx_test PRIVATE QXSGateway::websocket ZLIB::ZLIB gateway_build_options)
        add_test(NAME gateway.ws_bingx COMMAND gateway_ws_bingx_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        add_executable(gateway_bitget_sbe_test tests/unit/bitget_sbe_test.cpp)
        target_link_libraries(gateway_bitget_sbe_test PRIVATE QXSGateway::websocket gateway_build_options)
        add_test(NAME gateway.bitget_sbe COMMAND gateway_bitget_sbe_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        set_tests_properties(gateway.bitget_sbe PROPERTIES TIMEOUT 90)
        add_executable(gateway_mcp_client_test tests/unit/mcp_client_test.cpp)
        target_link_libraries(gateway_mcp_client_test PRIVATE QXSGateway::http gateway_build_options)
        add_test(NAME gateway.mcp_client COMMAND gateway_mcp_client_test)
        set_tests_properties(gateway.mcp_client PROPERTIES TIMEOUT 30)
        add_executable(gateway_mcp_access_test tests/unit/mcp_access_test.cpp)
        target_link_libraries(gateway_mcp_access_test PRIVATE gateway_access gateway_build_options)
        add_test(NAME gateway.mcp_access COMMAND gateway_mcp_access_test)
        set_tests_properties(gateway.mcp_access PROPERTIES TIMEOUT 60)
        add_test(NAME gateway.bitget_oauth COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/bitget_oauth_test.py")
        set_tests_properties(gateway.bitget_oauth PROPERTIES TIMEOUT 30)
        add_test(NAME gateway.bitget_agent_inventory COMMAND ${Python3_EXECUTABLE} -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/bitget_agent_inventory_test.py")
        set_tests_properties(gateway.bitget_agent_inventory PROPERTIES TIMEOUT 30)
        add_executable(gateway_bitget_ws_json_test tests/unit/bitget_ws_json_test.cpp)
        target_link_libraries(gateway_bitget_ws_json_test PRIVATE QXSGateway::websocket gateway_build_options)
        add_test(NAME gateway.bitget_ws_json COMMAND gateway_bitget_ws_json_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        set_tests_properties(gateway.bitget_ws_json PROPERTIES TIMEOUT 90)
        add_test(NAME gateway.bitget_compile COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/bitget_compile_test.py")
        set_tests_properties(gateway.bitget_compile PROPERTIES TIMEOUT 120)
        add_test(NAME gateway.bybit_compile COMMAND ${Python3_EXECUTABLE} -B "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile_bybit_rest.py")
        set_tests_properties(gateway.bybit_compile PROPERTIES TIMEOUT 30)
        add_executable(gateway_bybit_private_test tests/unit/bybit_private_test.cpp)
        target_link_libraries(gateway_bybit_private_test PRIVATE gateway_access gateway_build_options)
        add_test(NAME gateway.bybit_private COMMAND gateway_bybit_private_test
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/fixtures/bitget/synthetic-rsa-test-only.txt")
        set_tests_properties(gateway.bybit_private PROPERTIES TIMEOUT 60)
        add_executable(gateway_ws_transport_test tests/integration/ws_transport_test.cpp)
        target_link_libraries(gateway_ws_transport_test PRIVATE QXSGateway::websocket gateway_build_options)
        add_test(NAME gateway.ws_transport COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/ws_transport_fixture.py"
            "$<TARGET_FILE:gateway_ws_transport_test>" "${GATEWAY_OPENSSL_EXECUTABLE}")
        set_tests_properties(gateway.ws_codec gateway.ws_engine gateway.ws_bingx gateway.ws_transport PROPERTIES TIMEOUT 90)
        add_test(NAME gateway.source_inventory COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/source_inventory_test.py")
        add_test(NAME gateway.bitget_review COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/bitget_review_test.py")
        add_test(NAME gateway.bitget_public COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/bitget_public_test.py")
        set_tests_properties(gateway.source_contracts gateway.source_inventory gateway.bitget_review gateway.bitget_public PROPERTIES TIMEOUT 120)
        add_test(NAME gateway.sbe_schema COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/sbe_schema_test.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/exchanges/bitget/schemas/sbe/bitget-v5.xml")
        add_executable(gateway_stream_sdk_test tests/unit/stream_sdk_test.cpp)
        target_include_directories(gateway_stream_sdk_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(gateway_stream_sdk_test PRIVATE QXSGateway::client QXS::json gateway_build_options)
        add_test(NAME gateway.stream_sdk COMMAND gateway_stream_sdk_test)
        set_tests_properties(gateway.stream_sdk PROPERTIES TIMEOUT 30)
        add_executable(gateway_access_test tests/unit/access_test.cpp)
        target_link_libraries(gateway_access_test PRIVATE gateway_access gateway_build_options)
        add_test(NAME gateway.access COMMAND gateway_access_test)
        set_tests_properties(gateway.access PROPERTIES TIMEOUT 60)
        add_executable(gateway_bingx_private_test tests/unit/bingx_private_test.cpp)
        target_link_libraries(gateway_bingx_private_test PRIVATE gateway_access gateway_build_options)
        add_test(NAME gateway.bingx_private COMMAND gateway_bingx_private_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        set_tests_properties(gateway.bingx_private PROPERTIES TIMEOUT 90)
        add_executable(gateway_bitget_private_test tests/unit/bitget_private_test.cpp)
        target_link_libraries(gateway_bitget_private_test PRIVATE gateway_access gateway_build_options)
        add_test(NAME gateway.bitget_private COMMAND gateway_bitget_private_test "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
        foreach(suite bitget_rest_inventory bitget_rest_reads bitget_rest_commands)
            add_test(NAME gateway.${suite} COMMAND ${Python3_EXECUTABLE} -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/${suite}_test.py")
            set_tests_properties(gateway.${suite} PROPERTIES TIMEOUT 120)
        endforeach()
        add_test(NAME gateway.bitget_ws_review COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/bitget_ws_review_test.py")
        set_tests_properties(gateway.bitget_ws_review PROPERTIES TIMEOUT 90)
        # Набор последовательно выполняет signed REST fixtures, WS и recovery.
        # Под ASan/UBSan суммарное время может превысить две минуты.
        set_tests_properties(gateway.bitget_private PROPERTIES TIMEOUT 240)
        if(TARGET gatewayd)
            add_executable(gateway_secure_fixture tests/integration/secure_fixture.cpp)
            target_link_libraries(gateway_secure_fixture PRIVATE gateway_access gateway_build_options)
            add_executable(gateway_native_stream tests/integration/native_stream.cpp)
            target_link_libraries(gateway_native_stream PRIVATE QXSGateway::client QXS::json gateway_build_options)
            add_test(NAME gateway.secure_service COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/secure_service.py"
                "$<TARGET_FILE:gatewayd>" "$<TARGET_FILE:gatewayctl>" "${CMAKE_CURRENT_SOURCE_DIR}/exchanges" "${GATEWAY_OPENSSL_EXECUTABLE}" "$<TARGET_FILE:gateway_secure_fixture>" "$<TARGET_FILE:gateway_native_stream>")
            set_tests_properties(gateway.secure_service PROPERTIES TIMEOUT 240)
            add_test(NAME gateway.ws_fixture_client COMMAND ${Python3_EXECUTABLE} -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/ws_fixture_client_test.py")
            set_tests_properties(gateway.ws_fixture_client PROPERTIES TIMEOUT 30)
            add_test(NAME gateway.lifecycle COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/lifecycle.py"
                "$<TARGET_FILE:gatewayd>" "${CMAKE_CURRENT_SOURCE_DIR}/config/gateway.example.json"
                "${CMAKE_CURRENT_SOURCE_DIR}/exchanges/bitget")
            add_test(NAME gateway.catalog_cli COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/catalog_cli.py"
            "$<TARGET_FILE:gatewayd>" "${CMAKE_CURRENT_SOURCE_DIR}/exchanges")
            # Внешний CTest watchdog должен учитывать несколько последовательных
            # проверок большого каталога, особенно в ASan/UBSan.
            set_tests_properties(gateway.lifecycle PROPERTIES TIMEOUT 120)
            set_tests_properties(gateway.catalog_cli PROPERTIES TIMEOUT 480)
        endif()
        # Валидация всех схем растёт с каталогом; отдельный ограниченный бюджет.
        # В r19 реальная ASan-проверка gateway.catalog заняла 111.20 s.
        # Сохраняем ограниченный watchdog, но с запасом для загруженного хоста.
        set_tests_properties(gateway.catalog PROPERTIES TIMEOUT 240)
        set_tests_properties(gateway.multi_catalog PROPERTIES TIMEOUT 120)
        set_tests_properties(gateway.config gateway.schema
            gateway.http_contract gateway.protocol_contract gateway.quota_contract gateway.advanced_contract
            gateway.sbe_schema PROPERTIES TIMEOUT 60)
    endif()
endif()
