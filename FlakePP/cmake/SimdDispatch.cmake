# Flake++ — SimdDispatch.cmake
# Runtime-диспетчеризация SIMD: скаляр, SSE4.1, AVX2, AVX-512.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Что делает этот модуль:
#   1. Определяет архитектуру цели (AMD64/x86-64, ARM64, иначе — scalar-only).
#   2. Предоставляет функцию flakepp_add_simd_object_library(), которая
#      собирает отдельный объектный таргет с нужными флагами компилятора.
#   3. Собирает объектный таргет flakepp_simd из скалярного и всех
#      доступных векторных уровней.
#   4. Экспортирует переменные FLAKEPP_SIMD_LEVELS и FLAKEPP_ARCH.
#
# Использование в корневом CMakeLists.txt:
#   include(cmake/SimdDispatch.cmake)
#   flakepp_build_simd_libraries()
#   target_link_libraries(flakepp PRIVATE flakepp_simd)

include_guard(GLOBAL)

# ---------------------------------------------------------------------------
# 1. Определение архитектуры
# ---------------------------------------------------------------------------

if(NOT DEFINED FLAKEPP_ARCH)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        set(FLAKEPP_ARCH "x86_64" CACHE STRING "Target architecture")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
        set(FLAKEPP_ARCH "aarch64" CACHE STRING "Target architecture")
    else()
        set(FLAKEPP_ARCH "unknown" CACHE STRING "Target architecture")
    endif()
endif()

message(STATUS "Flake++: target architecture = ${FLAKEPP_ARCH}")

# ---------------------------------------------------------------------------
# 2. Определение поддерживаемых SIMD-уровней
# ---------------------------------------------------------------------------

set(FLAKEPP_SIMD_LEVELS "scalar")

if(FLAKEPP_ARCH STREQUAL "x86_64")
    # AMD64: базовый набор — SSE2 (гарантирован), далее опционально.
    list(APPEND FLAKEPP_SIMD_LEVELS "sse41" "avx2")

    # AVX-512 включается отдельной опцией, т.к. не все CPU его поддерживают
    # и он может снижать частоту на некоторых микроархитектурах.
    option(FLAKEPP_ENABLE_AVX512 "Enable AVX-512 codepaths" ON)
    if(FLAKEPP_ENABLE_AVX512)
        list(APPEND FLAKEPP_SIMD_LEVELS "avx512")
    endif()
elseif(FLAKEPP_ARCH STREQUAL "aarch64")
    # ARM64: NEON обязателен по стандарту, но runtime-диспетчеризация
    # здесь избыточна — оставляем только scalar для совместимости API.
list(APPEND FLAKEPP_SIMD_LEVELS "neon")
    message(STATUS "Flake++: ARM64 detected, NEON kernel enabled")
endif()

list(REMOVE_DUPLICATES FLAKEPP_SIMD_LEVELS)
message(STATUS "Flake++: SIMD levels = ${FLAKEPP_SIMD_LEVELS}")

# ---------------------------------------------------------------------------
# 3. Внутренняя функция: флаги компилятора под уровень SIMD
# ---------------------------------------------------------------------------

function(_flakepp_simd_flags level out_var)
    set(_flags "")

    if(MSVC)
        if(level STREQUAL "sse41")
            # MSVC has no /arch:SSE4.1 (only SSE2, AVX,
            # AVX2, AVX512). SSE4.1 intrinsics work with
            # SSE2 codegen baseline; use /arch:SSE2.
            set(_flags "/arch:SSE2")
        elseif(level STREQUAL "avx2")
            set(_flags "/arch:AVX2")
        elseif(level STREQUAL "avx512")
            set(_flags "/arch:AVX512")
        endif()
        # /fp:fast не используем — для аудио важна детерминированность.
        list(APPEND _flags "/fp:precise")
    else()
        # GCC / Clang
        # Deterministic FP: never contract mul+add into FMA.
        list(APPEND _flags "-ffp-contract=off")
        if(level STREQUAL "sse41")
            set(_flags "-msse4.1")
        elseif(level STREQUAL "avx2")
            set(_flags "-mavx2" "-mfma" "-mbmi" "-mbmi2")
        elseif(level STREQUAL "avx512")
            set(_flags "-mavx512f" "-mavx512bw" "-mavx512vl"
                       "-mavx512dq" "-mavx512cd" "-mfma" "-mbmi" "-mbmi2")
        elseif(level STREQUAL "neon")
            # NEON is baseline on AArch64; no extra flags needed.
            set(_flags "")
        endif()
        # Отключаем авто-векторизацию за пределами заданного уровня,
        # чтобы скалярный путь оставался истинно скалярным.
        if(level STREQUAL "scalar")
            list(APPEND _flags "-fno-tree-vectorize")
            if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
                list(APPEND _flags "-fno-vectorize" "-fno-slp-vectorize")
            endif()
        endif()
    endif()

    set(${out_var} "${_flags}" PARENT_SCOPE)
endfunction()

# ---------------------------------------------------------------------------
# 4. Публичная функция: собрать объектный таргет под уровень SIMD
# ---------------------------------------------------------------------------

# flakepp_add_simd_object_library(
#     NAME     flakepp_simd_sse41
#     LEVEL    sse41
#     SOURCES  src/simd/sse41.cpp
#     [INCLUDES include]
#     [DEFINES  FLAKEPP_SIMD_LEVEL=1]
# )
function(flakepp_add_simd_object_library)
    cmake_parse_arguments(ARG "" "NAME;LEVEL" "SOURCES;INCLUDES;DEFINES" ${ARGN})

    if(NOT ARG_NAME OR NOT ARG_LEVEL OR NOT ARG_SOURCES)
        message(FATAL_ERROR
            "flakepp_add_simd_object_library: NAME, LEVEL и SOURCES обязательны")
    endif()

    add_library(${ARG_NAME} OBJECT ${ARG_SOURCES})
    add_library(FlakePP::${ARG_NAME} ALIAS ${ARG_NAME})

    set_target_properties(${ARG_NAME} PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
    )

    # Флаги под уровень.
    _flakepp_simd_flags(${ARG_LEVEL} _simd_flags)
    if(_simd_flags)
        target_compile_options(${ARG_NAME} PRIVATE ${_simd_flags})
    endif()

    # Включаемые каталоги.
    target_include_directories(${ARG_NAME}
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    if(ARG_INCLUDES)
        target_include_directories(${ARG_NAME} PRIVATE ${ARG_INCLUDES})
    endif()

    # Макросы: удобно для #if в коде.
    if(ARG_LEVEL STREQUAL "scalar")
        target_compile_definitions(${ARG_NAME} PRIVATE FLAKEPP_SIMD_LEVEL=0)
    elseif(ARG_LEVEL STREQUAL "sse41")
        target_compile_definitions(${ARG_NAME} PRIVATE FLAKEPP_SIMD_LEVEL=1)
    elseif(ARG_LEVEL STREQUAL "avx2")
        target_compile_definitions(${ARG_NAME} PRIVATE FLAKEPP_SIMD_LEVEL=2)
    elseif(ARG_LEVEL STREQUAL "avx512")
        target_compile_definitions(${ARG_NAME} PRIVATE FLAKEPP_SIMD_LEVEL=3)
    elseif(ARG_LEVEL STREQUAL "neon")
        target_compile_definitions(${ARG_NAME} PRIVATE FLAKEPP_SIMD_LEVEL=4)
    endif()

    if(ARG_DEFINES)
        target_compile_definitions(${ARG_NAME} PRIVATE ${ARG_DEFINES})
    endif()

    # Предупреждения — те же, что и у основного проекта, если они заданы.
    if(COMMAND flakepp_set_warnings)
        flakepp_set_warnings(${ARG_NAME} NO_NATIVE)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# 5. Публичная функция: собрать все SIMD-уровни и объединить в один таргет
# ---------------------------------------------------------------------------

# flakepp_build_simd_libraries()
#
# Создаёт:
#   flakepp_simd_scalar
#   flakepp_simd_sse41   (если AMD64)
#   flakepp_simd_avx2    (если AMD64)
#   flakepp_simd_avx512  (если AMD64 и FLAKEPP_ENABLE_AVX512=ON)
#   flakepp_simd         — INTERFACE-таргет, агрегирующий все объектные
#                          библиотеки; линкуется к основному flakepp.
function(flakepp_build_simd_libraries)
    if(TARGET flakepp_simd)
        return()
    endif()

    # --- scalar ---
    flakepp_add_simd_object_library(
        NAME    flakepp_simd_scalar
        LEVEL   scalar
        SOURCES src/simd/scalar.cpp
    )

    # --- sse41 ---
    if("sse41" IN_LIST FLAKEPP_SIMD_LEVELS)
        flakepp_add_simd_object_library(
            NAME    flakepp_simd_sse41
            LEVEL   sse41
            SOURCES src/simd/sse41.cpp
        )
    endif()

    # --- avx2 ---
    if("avx2" IN_LIST FLAKEPP_SIMD_LEVELS)
        flakepp_add_simd_object_library(
            NAME    flakepp_simd_avx2
            LEVEL   avx2
            SOURCES src/simd/avx2.cpp
        )
    endif()

    # --- avx512 ---
    if("avx512" IN_LIST FLAKEPP_SIMD_LEVELS)
        flakepp_add_simd_object_library(
            NAME    flakepp_simd_avx512
            LEVEL   avx512
            SOURCES src/simd/avx512.cpp
        )
    endif()

# --- neon ---
    if("neon" IN_LIST FLAKEPP_SIMD_LEVELS)
        flakepp_add_simd_object_library(
            NAME    flakepp_simd_neon
            LEVEL   neon
            SOURCES src/simd/neon.cpp
        )
    endif()

    # --- dispatch ---
    add_library(flakepp_simd_dispatch OBJECT src/simd/dispatch.cpp)
    set_target_properties(flakepp_simd_dispatch PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
    )
    target_include_directories(flakepp_simd_dispatch
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    # PRIVATE-дефиниции, чтобы dispatch.cpp видел FLAKEPP_HAVE_*.
foreach(_lvl sse41 avx2 avx512 neon)
        if(TARGET flakepp_simd_${_lvl})
            target_compile_definitions(flakepp_simd_dispatch PRIVATE
                FLAKEPP_HAVE_${_lvl})
        endif()
    endforeach()
    if(COMMAND flakepp_set_warnings)
        flakepp_set_warnings(flakepp_simd_dispatch NO_NATIVE)
    endif()

    # --- агрегирующий INTERFACE-таргет ---
    add_library(flakepp_simd INTERFACE)
    add_library(FlakePP::simd ALIAS flakepp_simd)

    target_sources(flakepp_simd INTERFACE
        $<TARGET_OBJECTS:flakepp_simd_scalar>
        $<TARGET_OBJECTS:flakepp_simd_dispatch>
    )

foreach(_lvl sse41 avx2 avx512 neon)
        if(TARGET flakepp_simd_${_lvl})
            target_sources(flakepp_simd INTERFACE
                $<TARGET_OBJECTS:flakepp_simd_${_lvl}>
            )
            target_compile_definitions(flakepp_simd INTERFACE
                FLAKEPP_HAVE_${_lvl}
            )
        endif()
    endforeach()

    # Сообщаем коду, что runtime-диспетчеризация вообще активна.
    if(NOT FLAKEPP_ARCH STREQUAL "unknown")
        target_compile_definitions(flakepp_simd INTERFACE FLAKEPP_HAVE_SIMD)
    endif()

    message(STATUS "Flake++: SIMD object libraries built")
endfunction()

# ---------------------------------------------------------------------------
# 6. Диагностическая функция: вывести матрицу поддерживаемых уровней
# ---------------------------------------------------------------------------

function(flakepp_print_simd_matrix)
    message(STATUS "Flake++ SIMD matrix:")
    message(STATUS "  arch              = ${FLAKEPP_ARCH}")
    message(STATUS "  scalar            = ON (always)")
foreach(_lvl sse41 avx2 avx512 neon)
        if(_lvl IN_LIST FLAKEPP_SIMD_LEVELS)
            message(STATUS "  ${_lvl} = ON")
        else()
            message(STATUS "  ${_lvl} = OFF")
        endif()
    endforeach()
    message(STATUS "  FLAKEPP_ENABLE_AVX512 = ${FLAKEPP_ENABLE_AVX512}")
    message(STATUS "  compiler = ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
endfunction()