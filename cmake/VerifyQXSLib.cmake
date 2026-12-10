# Общая проверка на configure и build. Не выполняет сетевых операций.
set(_qxslib_pin "1f0703d459774571bc2e94d3539dd73ed07e4f70")
find_package(Git REQUIRED)
file(REAL_PATH "${QXSLIB_SOURCE_DIR}" _qxslib_root)
function(_qxslib_git output)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_qxslib_root}" ${ARGN}
        RESULT_VARIABLE rc OUTPUT_VARIABLE result ERROR_VARIABLE diagnostic
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "Cannot verify local QXSLib checkout")
    endif()
    set(${output} "${result}" PARENT_SCOPE)
endfunction()
_qxslib_git(_root rev-parse --show-toplevel)
file(REAL_PATH "${_root}" _root)
_qxslib_git(_head rev-parse HEAD)
_qxslib_git(_tag rev-parse "refs/tags/v0.1.0^{commit}")
_qxslib_git(_dirty status --porcelain=v1 --untracked-files=all)
if(NOT _root STREQUAL _qxslib_root OR NOT _head STREQUAL _qxslib_pin OR
   NOT _tag STREQUAL _qxslib_pin OR NOT _dirty STREQUAL "")
    message(FATAL_ERROR "QXSLib must be a clean checkout of v0.1.0 at ${_qxslib_pin}")
endif()
