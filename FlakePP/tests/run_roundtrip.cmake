# Flake++ — run_roundtrip.cmake
# Интеграционный тест: encode → verify → recompress → verify.
# Запускается через ctest с параметрами -DFLAKEPP_BIN и -DDATA_DIR.
# SPDX-License-Identifier: GPL-3.0-or-later

if(NOT DEFINED FLAKEPP_BIN)
    message(FATAL_ERROR "FLAKEPP_BIN not set")
endif()
if(NOT DEFINED DATA_DIR)
    message(FATAL_ERROR "DATA_DIR not set")
endif()

set(WAV_IN  "${DATA_DIR}/sine.wav")
set(FLAC_1  "${CMAKE_CURRENT_BINARY_DIR}/roundtrip_1.flac")
set(FLAC_2  "${CMAKE_CURRENT_BINARY_DIR}/roundtrip_2.flac")

if(NOT EXISTS "${WAV_IN}")
    # Auto-generate the fixture instead of skipping.
    find_program(PYTHON3_EXECUTABLE python3)
    if(PYTHON3_EXECUTABLE)
        get_filename_component(_tests_dir "${DATA_DIR}" DIRECTORY)
        get_filename_component(_repo_root "${_tests_dir}" DIRECTORY)
        set(_gen "${_repo_root}/scripts/gen_sine_wav.py")
        if(EXISTS "${_gen}")
            file(MAKE_DIRECTORY "${DATA_DIR}")
            execute_process(
                COMMAND "${PYTHON3_EXECUTABLE}" "${_gen}" "${WAV_IN}"
                RESULT_VARIABLE _gen_rc)
            if(_gen_rc EQUAL 0 AND EXISTS "${WAV_IN}")
                message(STATUS "generated test fixture: ${WAV_IN}")
            else()
                message(STATUS "SKIP: fixture generation failed")
                return()
            endif()
        else()
            message(STATUS "SKIP: test data missing: ${WAV_IN}")
            return()
        endif()
    else()
        message(STATUS "SKIP: test data missing: ${WAV_IN}")
        return()
    endif()
endif()

# 1. encode
execute_process(
    COMMAND "${FLAKEPP_BIN}" encode "${WAV_IN}" "${FLAC_1}" -e 6 -v -q
    RESULT_VARIABLE rc
)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "encode failed with code ${rc}")
endif()

if(NOT EXISTS "${FLAC_1}")
    message(FATAL_ERROR "encode did not produce ${FLAC_1}")
endif()

# 2. verify
execute_process(
    COMMAND "${FLAKEPP_BIN}" verify "${FLAC_1}" -q
    RESULT_VARIABLE rc
)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "verify failed with code ${rc}")
endif()

# 3. recompress
execute_process(
    COMMAND "${FLAKEPP_BIN}" recompress "${FLAC_1}" "${FLAC_2}" -e 10 -v -q
    RESULT_VARIABLE rc
)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "recompress failed with code ${rc}")
endif()

# 4. verify again
execute_process(
    COMMAND "${FLAKEPP_BIN}" verify "${FLAC_2}" -q
    RESULT_VARIABLE rc
)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "verify after recompress failed with code ${rc}")
endif()

message(STATUS "roundtrip OK: ${FLAC_1} -> ${FLAC_2}")

# Чистим за собой.
file(REMOVE "${FLAC_1}" "${FLAC_2}")