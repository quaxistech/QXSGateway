# Только локальный checkout принятой ревизии, без FetchContent/network.
set(QXSLIB_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../QXSLib" CACHE PATH
    "Local checkout of QXSLib v0.1.0")
include("${CMAKE_CURRENT_LIST_DIR}/VerifyQXSLib.cmake")
# Не допускаем успешную incremental build после изменения checkout между
# конфигурациями. Git status не заменяет доверенную цепочку поставки.
add_custom_target(gateway_verify_qxslib
    COMMAND "${CMAKE_COMMAND}" "-DQXSLIB_SOURCE_DIR=${_qxslib_root}"
        "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
        -P "${CMAKE_CURRENT_LIST_DIR}/VerifyQXSLib.cmake"
    VERBATIM)
# Обычные переменные намеренно перекрывают старые cache options: CMP0077
# при cmake_minimum_required(3.28) сохраняет их в option() дочернего проекта.
foreach(component IN ITEMS TESTS EXAMPLES JSON LOG NET HTTP WEBSOCKET SERVER
    POSTGRES SQLITE JOURNAL DECIMAL MONEY MATH CRYPTO ENCODING CONCURRENCY
    PROCESS METRICS HEALTH CLI RUNTIME)
    set(QXSLIB_BUILD_${component} OFF)
endforeach()
foreach(component IN ITEMS CONCURRENCY METRICS HEALTH RUNTIME)
    set(QXSLIB_BUILD_${component} ON)
endforeach()
if(NOT GATEWAY_SANITIZER STREQUAL "thread")
    # HTTP transport уже принят в QXSLib; включаем без дублирования сетевого стека.
    foreach(component IN ITEMS JSON LOG CLI PROCESS ENCODING NET HTTP WEBSOCKET SERVER SQLITE JOURNAL CRYPTO)
        set(QXSLIB_BUILD_${component} ON)
    endforeach()
endif()
if(TARGET QXS::core)
    message(FATAL_ERROR "QXSGateway currently owns its pinned QXSLib checkout; add Gateway before using QXS targets in the parent project")
endif()
add_subdirectory("${_qxslib_root}" "${CMAKE_CURRENT_BINARY_DIR}/qxslib" EXCLUDE_FROM_ALL)
foreach(target IN ITEMS qxs_core qxs_json qxs_config qxs_log qxs_concurrency
    qxs_process qxs_metrics qxs_health qxs_cli qxs_runtime qxs_encoding qxs_net qxs_http qxs_websocket qxs_server qxs_db qxs_sqlite qxs_journal qxs_crypto)
    if(TARGET ${target})
        add_dependencies(${target} gateway_verify_qxslib)
    endif()
endforeach()
