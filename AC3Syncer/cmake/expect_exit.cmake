# expect_exit.cmake — проверка кода возврата CLI (контракт 0/1/2).
# cmake -DEXE=<path> -DEXPECT=<code> "-DARGS=a;b;c" -P expect_exit.cmake
execute_process(COMMAND "${EXE}" ${ARGS}
                RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
if(NOT "${rc}" STREQUAL "${EXPECT}")
  message(FATAL_ERROR "expected exit ${EXPECT}, got '${rc}' for ${ARGS}")
endif()
