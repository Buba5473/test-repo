# Flake++ — корневой CMakeLists.txt
# Сборка библиотеки, CLI, тестов и бенчмарков.
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.25)

project(FlakePP
    VERSION 0.1.0
    DESCRIPTION "Fast FLAC encoder and recompressor with LPC/DP and SIMD dispatch"
    HOMEPAGE_URL "https://github.com/buba5473/FlakePP"
    LANGUAGES CXX
)

# ---------------------------------------------------------------------------
# Опции
# ---------------------------------------------------------------------------

option(FLAKEPP_BUILD_SHARED     "Build Flake++ as a shared library"       OFF)
option(FLAKEPP_BUILD_TESTS      "Build unit and integration tests"         ON)
option(FLAKEPP_BUILD_BENCHMARKS "Build microbenchmarks"                    OFF)
option(FLAKEPP_BUILD_TOOLS "Build auxiliary developer tools" ON)
option(FLAKEPP_WERROR           "Treat warnings as errors"                 OFF)
option(FLAKEPP_NATIVE           "Enable -march=native (not portable)"      OFF)
option(FLAKEPP_ENABLE_AVX512    "Enable AVX-512 codepaths"                 ON)
option(FLAKEPP_EMSCRIPTEN       "Enable Emscripten/WASM build"            OFF)
option(FLAKEPP_BUILD_FUZZERS    "Build libFuzzer targets (Clang only)"    OFF)

# Native lossless input decoders (WaxFlow-style).
# ALAC is implemented in this release; the others are stubs
# until their port PRs land (see intermediate/decoder.hpp).
option(FLAKEPP_INTERMEDIATE_ALAC    "Compile the native ALAC input decoder"       ON)
option(FLAKEPP_INTERMEDIATE_WAVPACK "Compile the native WavPack input decoder"    ON)
option(FLAKEPP_INTERMEDIATE_MONKEY  "Compile the native Monkey's Audio decoder"  ON)
option(FLAKEPP_INTERMEDIATE_WMA     "Compile the native WMA Lossless decoder"     ON)
option(FLAKEPP_INTERMEDIATE_TTA    "Compile the native TTA input decoder"        ON)
option(FLAKEPP_INTERMEDIATE_DSD    "Compile the native DSD (DSF/DFF) decoder"    ON)

option(FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
       "Zhao-2007 extreme block-size search (interval DP; very slow)" OFF)

# Mimalloc: глобальный аллокатор. Даёт существенный выигрыш
# в многопоточных сценариях (-j N) и batch-обработке (--recursive)
# за счёт per-thread free-list и меньшей конкуренции на malloc/free.
option(FLAKEPP_USE_MIMALLOC     "Link mimalloc as the global allocator"    ON)
option(FLAKEPP_FETCH_MIMALLOC   "Fetch mimalloc from GitHub if not found"  OFF)

# ---------------------------------------------------------------------------
# Стандарт C++23
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# GNUInstallDirs используется в install(...) ниже; подключаем заранее.
include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# Mimalloc: разрешение target'а (system → FetchContent → disabled)
# ---------------------------------------------------------------------------

set(FLAKEPP_MIMALLOC_TARGET "")

if(FLAKEPP_USE_MIMALLOC)
    find_package(mimalloc CONFIG QUIET)

    if(NOT TARGET mimalloc::mimalloc AND NOT TARGET mimalloc
       AND FLAKEPP_FETCH_MIMALLOC)
        include(FetchContent)
        set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
        set(MI_BUILD_STATIC ON  CACHE BOOL "" FORCE)
        set(MI_BUILD_TESTS  OFF CACHE BOOL "" FORCE)
        set(MI_OVERRIDE     ON  CACHE BOOL "" FORCE)
        FetchContent_Declare(
            mimalloc
            GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
            GIT_TAG        v2.1.7
            GIT_SHALLOW    TRUE
        )
        FetchContent_MakeAvailable(mimalloc)
    endif()

    # Разные версии mimalloc экспортируют разные имена target'ов.
    if(TARGET mimalloc::mimalloc)
        set(FLAKEPP_MIMALLOC_TARGET mimalloc::mimalloc)
    elseif(TARGET mimalloc)
        set(FLAKEPP_MIMALLOC_TARGET mimalloc)
    endif()

    if(FLAKEPP_MIMALLOC_TARGET)
        message(STATUS "Flake++: mimalloc enabled (target: ${FLAKEPP_MIMALLOC_TARGET})")
    else()
        message(STATUS "Flake++: mimalloc disabled (not found, FLAKEPP_FETCH_MIMALLOC=${FLAKEPP_FETCH_MIMALLOC})")
    endif()
endif()

# Экспорт compile_commands.json для clangd.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
# Build metadata for flakepp::build_info()
# ---------------------------------------------------------------------------

find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE FLAKEPP_GIT_HASH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
endif()
if(FLAKEPP_GIT_HASH)
    add_compile_definitions(FLAKEPP_GIT_HASH="${FLAKEPP_GIT_HASH}")
endif()
string(TIMESTAMP FLAKEPP_BUILD_DATE "%Y-%m-%d" UTC)
add_compile_definitions(FLAKEPP_BUILD_DATE="${FLAKEPP_BUILD_DATE}")

# ---------------------------------------------------------------------------
# Функция предупреждений (используется и в SimdDispatch.cmake)
# ---------------------------------------------------------------------------

function(flakepp_set_warnings target)
    set(_flakepp_no_native FALSE)
    if("NO_NATIVE" IN_LIST ARGN)
        set(_flakepp_no_native TRUE)
    endif()
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
            /permissive-
            /Zc:__cplusplus
            /Zc:preprocessor
        )
        if(FLAKEPP_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
            -Wsign-conversion
            -Wcast-qual
            -Wcast-align
            -Wnon-virtual-dtor
            -Wold-style-cast
            -Woverloaded-virtual
            -Wdouble-promotion
            -Wformat=2
            -Wundef
            -Wnull-dereference
        )
        if(FLAKEPP_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
        if(FLAKEPP_NATIVE AND NOT _flakepp_no_native)
            target_compile_options(${target} PRIVATE -march=native)
        endif()
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Определение архитектуры и SIMD-диспетчеризации
# ---------------------------------------------------------------------------

include(cmake/SimdDispatch.cmake)
flakepp_build_simd_libraries()
flakepp_print_simd_matrix()

# ---------------------------------------------------------------------------
# Основная библиотека
# ---------------------------------------------------------------------------

set(FLAKEPP_SOURCES
    src/core/allocator.cpp
    src/core/io_source.cpp
    src/core/build_info.cpp
    src/core/i18n.cpp
    src/core/presets.cpp
    src/core/abr.cpp
    src/core/detmath.cpp
    src/core/fixp.cpp
    src/decode/decoder.cpp
    src/decode/streaming_decoder.cpp
    src/decode/region_decoder.cpp
    src/core/bitstream.cpp
    src/core/crc.cpp
    src/core/md5.cpp
    src/core/cpuinfo.cpp
    src/core/thread_pool.cpp
    src/core/frame.cpp
    src/core/entropy.cpp
    src/core/rice_cost.cpp
    src/lossy/bit_reduction.cpp
    src/lossy/mdct.cpp
    src/lossy/noise_shaping.cpp
    src/lossy/hybrid.cpp
    src/lossy/hybrid_adaptive.cpp
    src/lossy/vad.cpp
    src/lossy/psychoacoustic.cpp

    src/lpc/autocorrelation.cpp
    src/lpc/levinson_durbin.cpp
    src/lpc/candidate_search.cpp
    src/lpc/residual_analysis.cpp
    src/metadata/seektable.cpp
    src/core/unicode.cpp

    src/partition/dynamic_programming.cpp
    src/partition/variable_block.cpp

    src/encode/encoder.cpp
    src/encode/planar.cpp
src/encode/pcm_probe.cpp
    src/decode/wav_writer.cpp
    src/encode/wav_reader.cpp
    src/encode/aiff_reader.cpp
    src/decode/aiff_writer.cpp
    src/encode/pcm_stream.cpp
    src/lpc/multiscale.cpp
    src/encode/caf_reader.cpp
    src/decode/caf_writer.cpp

    src/recompress/recompressor.cpp
    src/recompress/flac_parser.cpp

    src/metadata/metadata.cpp
    src/metadata/id3v2.cpp
    src/metadata/reader.cpp
    src/encode/stereo.cpp
    src/encode/lossy_config.cpp
    src/ogg/ogg.cpp
    src/cue/cue.cpp
    src/split/split.cpp
    src/core/lock.cpp
    src/core/disk.cpp
    src/core/signal.cpp
    src/core/config.cpp
    src/core/journal.cpp
src/core/process.cpp
    src/core/glob.cpp
    src/intermediate/detect.cpp
    src/intermediate/demuxer.cpp
    src/intermediate/alac_codec.cpp
    src/intermediate/mp4_atoms.cpp
    src/intermediate/registry.cpp
    src/intermediate/dispatch.cpp
    src/cue/encoding.cpp
    src/core/replaygain.cpp
    src/core/validation.cpp
    src/intermediate/tak_decode.cpp
    src/metadata/wave_metadata.cpp)

# Zhao-2007 B1: extreme block-size search. One TU; the #else branch
# provides the throwing fallback when the option is OFF.
list(APPEND FLAKEPP_SOURCES
src/partition/extreme_blocksize.cpp)

if(FLAKEPP_BUILD_SHARED)
    add_library(flakepp_lib SHARED ${FLAKEPP_SOURCES})
else()
    add_library(flakepp_lib STATIC ${FLAKEPP_SOURCES})
endif()

add_library(FlakePP::lib ALIAS flakepp_lib)
if(FLAKEPP_ENABLE_EXTREME_BLOCKSIZE)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_ENABLE_EXTREME_BLOCKSIZE=1)
    message(STATUS "Flake++: extreme block-size search = ON (slow)")
else()
    message(STATUS "Flake++: extreme block-size search = OFF")
endif()

# audiojs/decode pattern: each intermediate decoder is an
# OPTIONAL object library. Keep the core FLAC library small
# and let downstream builds link only the formats they need.
if(FLAKEPP_INTERMEDIATE_ALAC)
    add_library(flakepp_intermediate_alac OBJECT
            src/intermediate/alac.cpp)
        target_include_directories(flakepp_intermediate_alac PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
    flakepp_set_warnings(flakepp_intermediate_alac)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_intermediate_alac>)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_HAVE_ALAC=1)
    message(STATUS "Flake++: ALAC input decoder = ON (object lib)")
else()
    message(STATUS "Flake++: ALAC input decoder = OFF")
endif()
if(FLAKEPP_INTERMEDIATE_WAVPACK)
    add_library(flakepp_intermediate_wavpack OBJECT
            src/intermediate/wavpack.cpp)
        target_include_directories(flakepp_intermediate_wavpack PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
    flakepp_set_warnings(flakepp_intermediate_wavpack)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_intermediate_wavpack>)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_HAVE_WAVPACK=1)
    message(STATUS "Flake++: WavPack input decoder = ON (object lib)")
else()
    message(STATUS "Flake++: WavPack input decoder = OFF")
endif()
if(FLAKEPP_INTERMEDIATE_MONKEY)
    add_library(flakepp_intermediate_ape OBJECT
            src/intermediate/ape.cpp
            src/intermediate/ape_tag.cpp)
        target_include_directories(flakepp_intermediate_ape PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
    flakepp_set_warnings(flakepp_intermediate_ape)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_intermediate_ape>)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_HAVE_MONKEY=1)
    message(STATUS "Flake++: APE input decoder = ON (object lib)")
else()
    message(STATUS "Flake++: APE input decoder = OFF")
endif()

if(FLAKEPP_INTERMEDIATE_WMA)
    add_library(flakepp_intermediate_wma OBJECT
            src/intermediate/wma_lossless.cpp)
        target_include_directories(flakepp_intermediate_wma PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
    flakepp_set_warnings(flakepp_intermediate_wma)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_intermediate_wma>)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_HAVE_WMA=1)
    message(STATUS "Flake++: WMA Lossless input decoder = ON (object lib)")
else()
    message(STATUS "Flake++: WMA Lossless input decoder = OFF")
endif()
if(FLAKEPP_INTERMEDIATE_TTA)
    add_library(flakepp_intermediate_tta OBJECT
            src/intermediate/tta.cpp)
        target_include_directories(flakepp_intermediate_tta PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
    flakepp_set_warnings(flakepp_intermediate_tta)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_intermediate_tta>)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_HAVE_TTA=1)
    message(STATUS "Flake++: TTA input decoder = ON (object lib)")
else()
    message(STATUS "Flake++: TTA input decoder = OFF")
endif()
if(FLAKEPP_INTERMEDIATE_DSD)
    add_library(flakepp_intermediate_dsd OBJECT
            src/intermediate/dsd.cpp)
        target_include_directories(flakepp_intermediate_dsd PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
    flakepp_set_warnings(flakepp_intermediate_dsd)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_intermediate_dsd>)
    target_compile_definitions(flakepp_lib PUBLIC
        FLAKEPP_HAVE_DSD=1)
    message(STATUS "Flake++: DSD input decoder = ON (object lib)")
else()
    message(STATUS "Flake++: DSD input decoder = OFF")
endif()
add_library(flakepp_intermediate_multichannel OBJECT
    src/intermediate/multichannel.cpp)
target_include_directories(flakepp_intermediate_multichannel PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
flakepp_set_warnings(flakepp_intermediate_multichannel)
target_sources(flakepp_lib PRIVATE
    $<TARGET_OBJECTS:flakepp_intermediate_multichannel>)

add_library(flakepp_intermediate_shorten OBJECT
    src/intermediate/shorten.cpp)
target_include_directories(flakepp_intermediate_shorten PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
flakepp_set_warnings(flakepp_intermediate_shorten)
target_sources(flakepp_lib PRIVATE
    $<TARGET_OBJECTS:flakepp_intermediate_shorten>)
target_compile_definitions(flakepp_lib PUBLIC
    FLAKEPP_HAVE_SHORTEN=1)
message(STATUS "Flake++: Shorten decoder = ON (object lib)")

add_library(flakepp_intermediate_tak OBJECT
    src/intermediate/tak.cpp)
target_include_directories(flakepp_intermediate_tak PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
flakepp_set_warnings(flakepp_intermediate_tak)
target_sources(flakepp_lib PRIVATE
    $<TARGET_OBJECTS:flakepp_intermediate_tak>)
target_compile_definitions(flakepp_lib PUBLIC
    FLAKEPP_HAVE_TAK=1)
message(STATUS "Flake++: TAK decoder = ON (object lib)")

add_library(flakepp_intermediate_bonk OBJECT
    src/intermediate/bonk.cpp)
target_include_directories(flakepp_intermediate_bonk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
flakepp_set_warnings(flakepp_intermediate_bonk)
target_sources(flakepp_lib PRIVATE
    $<TARGET_OBJECTS:flakepp_intermediate_bonk>)
target_compile_definitions(flakepp_lib PUBLIC
    FLAKEPP_HAVE_BONK=1)
message(STATUS "Flake++: Bonk decoder = ON (object lib)")

if(FLAKEPP_EMSCRIPTEN)
    # Emscripten: pthreads + growable memory; SIMD-объектные
    # библиотеки собираются, но выполняется только scalar путь.
    target_compile_options(flakepp_lib PRIVATE -pthread)
    target_link_options(flakepp_lib PRIVATE
        -pthread -sALLOW_MEMORY_GROWTH=1)
endif()

# Mimalloc линкуем PRIVATE: override остаётся внутри flakepp_lib;
# потребители получают линковку без глобальной подмены malloc.
if(FLAKEPP_MIMALLOC_TARGET)
    target_link_libraries(flakepp_lib PRIVATE ${FLAKEPP_MIMALLOC_TARGET})
target_compile_definitions(flakepp_lib PRIVATE FLAKEPP_USE_MIMALLOC=1)
endif()

target_include_directories(flakepp_lib
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

# Линкуем объектные библиотеки SIMD через INTERFACE-таргет.
# Embed SIMD object files directly into flakepp_lib. The INTERFACE
# target flakepp_simd references $<TARGET_OBJECTS:...>, which cannot
# be exported via install(EXPORT); by embedding the objects and
# avoiding the link, flakepp_lib becomes self-contained and
# installable. flakepp_simd remains available for tests and
# benchmarks that link it directly.
if(TARGET flakepp_simd_scalar)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_simd_scalar>)
endif()
if(TARGET flakepp_simd_dispatch)
    target_sources(flakepp_lib PRIVATE
        $<TARGET_OBJECTS:flakepp_simd_dispatch>)
endif()
foreach(_flakepp_lvl sse41 avx2 avx512 neon)
    if(TARGET flakepp_simd_${_flakepp_lvl})
        target_sources(flakepp_lib PRIVATE
            $<TARGET_OBJECTS:flakepp_simd_${_flakepp_lvl}>)
        target_compile_definitions(flakepp_lib PUBLIC
            FLAKEPP_HAVE_${_flakepp_lvl})
    endif()
endforeach()
if(NOT FLAKEPP_ARCH STREQUAL "unknown")
    target_compile_definitions(flakepp_lib PUBLIC FLAKEPP_HAVE_SIMD)
endif()

# Потоки нужны везде, где используется ThreadPool.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(UCHARDET QUIET uchardet)
endif()
if(UCHARDET_FOUND)
    target_include_directories(flakepp_lib PRIVATE ${UCHARDET_INCLUDE_DIRS})
    target_link_libraries(flakepp_lib PRIVATE ${UCHARDET_LIBRARIES})
    target_compile_definitions(flakepp_lib PUBLIC FLAKEPP_HAVE_UCHARDET=1)
    message(STATUS "Flake++: uchardet found — CUE encoding detection enabled")
else()
    message(STATUS "Flake++: uchardet not found — using heuristic fallback")
endif()
find_package(Threads REQUIRED)
target_link_libraries(flakepp_lib PUBLIC Threads::Threads)

flakepp_set_warnings(flakepp_lib)

set_target_properties(flakepp_lib PROPERTIES
    OUTPUT_NAME "flakepp"
    VERSION     ${PROJECT_VERSION}
    SOVERSION   ${PROJECT_VERSION_MAJOR}
)

# Version header generation is intentionally disabled: version_string
# lives in core.hpp. Re-enable configure_file here if that changes.

# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

set(FLAKEPP_CLI_SOURCES
    src/cli/main.cpp
    src/cli/options.cpp
    src/cli/output.cpp
    src/cli/batch.cpp
    src/cli/run.cpp
    src/cli/cmd_encode.cpp
    src/cli/cmd_decode.cpp
    src/cli/cmd_recompress.cpp
    src/cli/cmd_library.cpp
    src/cli/cmd_split.cpp
    src/cli/cmd_meta.cpp
    src/cli/cmd_tools.cpp)
add_executable(flakepp ${FLAKEPP_CLI_SOURCES})
target_sources(flakepp PRIVATE src/cli/self_test.cpp)
target_link_libraries(flakepp PRIVATE flakepp_lib)

if(WIN32)
    # Windows application manifest (DPI, long paths, UTF-8 code page)
    # and VERSIONINFO resource. No-op on Unix.
    enable_language(RC)
    target_sources(flakepp PRIVATE
        resources/flakepp.rc
        resources/flakepp.manifest)
endif()
flakepp_set_warnings(flakepp)

# Цели с одинаковым именем: библиотека — flakepp_lib, бинарник — flakepp.
# Внешним потребителям доступен alias FlakePP::lib.
add_executable(FlakePP::cli ALIAS flakepp)

# ---------------------------------------------------------------------------
# Тесты
# ---------------------------------------------------------------------------

if(FLAKEPP_BUILD_TESTS)
    enable_testing()

    # Тесты — простые самодостаточные бинарники, использующие assert.
    # Внешние зависимости (Catch2, GTest) не требуются.

    # Test support: a thin INTERFACE wrapper over flakepp_lib.
    # The previous design re-compiled ~35 source files into a
    # separate static library, doubling build time and risking ODR
    # issues for tests that also linked flakepp_lib. flakepp_lib
    # already carries: all core sources, the SIMD dispatch object
    # libraries, the intermediate decoders (gated by
    # FLAKEPP_INTERMEDIATE_*), mimalloc when enabled, and the
    # public headers. Tests get every one of those by linking
    # flakepp_test_support.
    add_library(flakepp_test_support INTERFACE)
    target_link_libraries(flakepp_test_support INTERFACE
        flakepp_lib)

    # Kept as an empty variable so the ~35 test invocations that
    # pass `${FLAKEPP_TEST_COMMON}` in their SOURCES list keep
    # working. The actual source files now come from flakepp_lib.
    set(FLAKEPP_TEST_COMMON "")

    function(flakepp_add_test name)
        cmake_parse_arguments(ARG "" "" "SOURCES" ${ARGN})

        add_executable(${name} ${ARG_SOURCES})
        # Everything the test needs — sources, definitions, include
        # directories, mimalloc, Threads — propagates from flakepp_lib
        # via the INTERFACE link on flakepp_test_support.
        target_link_libraries(${name} PRIVATE flakepp_test_support)
        target_include_directories(${name} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
        )
        flakepp_set_warnings(${name})

        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests
        )
    endfunction()

    flakepp_add_test(test_lpc
        SOURCES tests/test_lpc.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_abr_memory
        SOURCES tests/test_abr_memory.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_partition
        SOURCES tests/test_partition.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_encode
        SOURCES tests/test_encode.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_flac_reference
        SOURCES tests/test_flac_reference.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_recompress
        SOURCES tests/test_recompress.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_lossy
        SOURCES tests/test_lossy.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_halac_features
        SOURCES tests/test_halac_features.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_monkeys_features
        SOURCES tests/test_monkeys_features.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_frame
        SOURCES tests/test_frame.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_decode
        SOURCES tests/test_decode.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_sela_baseline
        SOURCES tests/test_sela_baseline.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_entropy
        SOURCES tests/test_entropy.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_rice_optimization
        SOURCES tests/test_rice_optimization.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_fuzz_parsers
        SOURCES tests/test_fuzz_parsers.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_property_based
        SOURCES tests/test_property_based.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_audit_fixes
        SOURCES tests/test_audit_fixes.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_cue_style
        SOURCES tests/test_cue_style.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_ape_tag
        SOURCES tests/test_ape_tag.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_cli_spec
        SOURCES tests/test_cli_spec.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_cuesheet
        SOURCES tests/test_cuesheet.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_cueblade_features
        SOURCES tests/test_cueblade_features.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_null_roundtrip
        SOURCES tests/test_null_roundtrip.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_ogg
        SOURCES tests/test_ogg.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_adpcm_features
        SOURCES tests/test_adpcm_features.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_streaming
        SOURCES tests/test_streaming.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_pcm_stream
        SOURCES tests/test_pcm_stream.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_caf
        SOURCES tests/test_caf.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_aiff
        SOURCES tests/test_aiff.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_fixp
        SOURCES tests/test_fixp.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_mdct_lc3plus_vectors
        SOURCES tests/test_mdct_lc3plus_vectors.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_mdct
        SOURCES tests/test_mdct.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_source
        SOURCES tests/test_source.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_reference_decoder
        SOURCES tests/test_reference_decoder.cpp ${FLAKEPP_TEST_COMMON})
    flakepp_add_test(test_flac_conformance
        SOURCES tests/test_flac_conformance.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_intermediate
        SOURCES tests/test_intermediate.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_wma_mclms
        SOURCES tests/test_wma_mclms.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_demuxer
        SOURCES tests/test_demuxer.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_demuxer_formats
        SOURCES tests/test_demuxer_formats.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_reanim_fixes
        SOURCES tests/test_reanim_fixes.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_roadmap
        SOURCES tests/test_roadmap.cpp ${FLAKEPP_TEST_COMMON})

    flakepp_add_test(test_patch_regressions
SOURCES tests/test_patch_regressions.cpp ${FLAKEPP_TEST_COMMON})

flakepp_add_test(test_reanim_v5
SOURCES tests/test_reanim_v5.cpp ${FLAKEPP_TEST_COMMON})

flakepp_add_test(test_thesis_features
    SOURCES tests/test_thesis_features.cpp ${FLAKEPP_TEST_COMMON})

flakepp_add_test(test_zhao_features
    SOURCES tests/test_zhao_features.cpp ${FLAKEPP_TEST_COMMON})

flakepp_add_test(test_v9_gating
    SOURCES tests/test_v9_gating.cpp ${FLAKEPP_TEST_COMMON})

flakepp_add_test(test_v10
    SOURCES tests/test_v10.cpp ${FLAKEPP_TEST_COMMON})

# Интеграционный round-trip: encode -> verify -> recompress -> verify.
    # Тест самостоятельно скипается, если tests/data/sine.wav отсутствует.
    add_test(NAME test_roundtrip
        COMMAND ${CMAKE_COMMAND}
            -DFLAKEPP_BIN=$<TARGET_FILE:flakepp>
            -DDATA_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/data
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_roundtrip.cmake
    )
    set_tests_properties(test_roundtrip PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests
        TIMEOUT 300
    )
endif()

# ---------------------------------------------------------------------------
# Бенчмарки
# ---------------------------------------------------------------------------

if(FLAKEPP_BUILD_BENCHMARKS)
    add_executable(flakepp_bench
        benchmarks/bench_main.cpp
    )
    # Link the prebuilt library instead of recompiling
    # FLAKEPP_SOURCES: one compile per source file across
    # the entire build.
    target_link_libraries(flakepp_bench PRIVATE flakepp_lib)
    if(FLAKEPP_MIMALLOC_TARGET)
        target_link_libraries(flakepp_bench PRIVATE ${FLAKEPP_MIMALLOC_TARGET})
        target_compile_definitions(flakepp_bench PRIVATE FLAKEPP_USE_MIMALLOC=1)
    endif()
    target_include_directories(flakepp_bench PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    flakepp_set_warnings(flakepp_bench)
endif()

# ---------------------------------------------------------------------------
# Fuzzers (opt-in, Clang + libFuzzer)
# ---------------------------------------------------------------------------

if(FLAKEPP_BUILD_FUZZERS)
    include(cmake/Fuzzers.cmake)
    flakepp_add_fuzzer(fuzz_find_frame_end
        tests/fuzz/fuzz_find_frame_end.cpp)
    flakepp_add_fuzzer(fuzz_decode_stream
        tests/fuzz/fuzz_decode_stream.cpp)
    flakepp_add_fuzzer(fuzz_metadata
        tests/fuzz/fuzz_metadata.cpp)
    flakepp_add_fuzzer(fuzz_intermediate_decode
        tests/fuzz/fuzz_intermediate_decode.cpp)
endif()

# ---------------------------------------------------------------------------
# Вспомогательные инструменты разработчика
# ---------------------------------------------------------------------------

if(FLAKEPP_BUILD_TOOLS)
    # Дамп возможностей CPU: plain-text или JSON.
    add_executable(flakepp_cpudump tools/cpudump.cpp)
    target_link_libraries(flakepp_cpudump PRIVATE flakepp_lib)
    flakepp_set_warnings(flakepp_cpudump)

    # Сравнение двух FLAC-файлов по метаданным и кадрам.
    add_executable(flakepp_flacdiff tools/flacdiff.cpp)
    target_link_libraries(flakepp_flacdiff PRIVATE flakepp_lib)
    flakepp_set_warnings(flakepp_flacdiff)

    install(TARGETS flakepp_cpudump flakepp_flacdiff
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# ---------------------------------------------------------------------------
# Установка
# ---------------------------------------------------------------------------

install(TARGETS flakepp_lib flakepp
    EXPORT FlakePPTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY include/flakepp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)

# Экспорт целей для find_package(FlakePP).
install(EXPORT FlakePPTargets
    FILE FlakePPTargets.cmake
    NAMESPACE FlakePP::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FlakePP
)
include(CMakePackageConfigHelpers)
configure_package_config_file(
    cmake/FlakePPConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/FlakePPConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FlakePP
)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/FlakePPConfig.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FlakePP
)

# ---------------------------------------------------------------------------
# Итоговая сводка
# ---------------------------------------------------------------------------

message(STATUS "")
message(STATUS "Flake++ configuration summary:")
message(STATUS "  version            = ${PROJECT_VERSION}")
message(STATUS "  build type         = ${CMAKE_BUILD_TYPE}")
message(STATUS "  shared library     = ${FLAKEPP_BUILD_SHARED}")
message(STATUS "  tests              = ${FLAKEPP_BUILD_TESTS}")
message(STATUS "  benchmarks         = ${FLAKEPP_BUILD_BENCHMARKS}")
message(STATUS "  warnings as errors = ${FLAKEPP_WERROR}")
message(STATUS "  native tuning      = ${FLAKEPP_NATIVE}")
message(STATUS "  AVX-512 codepaths  = ${FLAKEPP_ENABLE_AVX512}")
message(STATUS "")