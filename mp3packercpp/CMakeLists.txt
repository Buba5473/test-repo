# ============================================================================
#  mp3packercpp — C++23 lossless MP3 optimizer
#  Target: amd64 (x86_64) with AVX-512 / AVX2 / SSE4.1 runtime dispatch
#  ---------------------------------------------------------------------------
#  Build options summary (see the Options section for the full list):
#
#    -DMP3PACKER_ENABLE_NATIVE=ON      # -march=native (do NOT distribute)
#    -DMP3PACKER_BASELINE_MARCH=...    # -march=<value> for the whole binary
#    -DMP3PACKER_ENABLE_AVX512=ON      # include AVX-512 code paths
#    -DMP3PACKER_ENABLE_AVX2=ON        # include AVX2 code paths
#    -DMP3PACKER_ENABLE_SSE41=ON       # include SSE4.1 code paths
#    -DMP3PACKER_BUILD_TESTS=ON        # build unit / golden / fuzz tests
#    -DMP3PACKER_BUILD_BENCHMARKS=ON   # build Google Benchmark suite
#    -DMP3PACKER_ENABLE_PGO=ON         # two-stage Profile-Guided Optimization
#    -DMP3PACKER_WARNINGS_AS_ERRORS=ON # -Werror
#
#  Typical invocations:
#
#    # Minimal release build
#    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
#    cmake --build build --parallel
#
#    # Maximum performance on the host CPU
#    cmake -S . -B build-perf -DCMAKE_BUILD_TYPE=Release \
#          -DMP3PACKER_ENABLE_NATIVE=ON
#    cmake --build build-perf --parallel
#
#    # Modern-CPU-only release build (Haswell+)
#    cmake -S . -B build-v3 -DCMAKE_BUILD_TYPE=Release \
#          -DMP3PACKER_BASELINE_MARCH=x86-64-v3
#    cmake --build build-v3 --parallel
#
#    # Debug with sanitizers
#    cmake -S . -B build-dbg -DCMAKE_BUILD_TYPE=Debug \
#    cmake --build build-dbg --parallel
#    ctest --test-dir build-dbg --output-on-failure
#
# ============================================================================

cmake_minimum_required(VERSION 3.28)

# ---------------------------------------------------------------------------
#  Project metadata
# ---------------------------------------------------------------------------
project(mp3packercpp
    VERSION      2.0.0
    DESCRIPTION  "Lossless MP3 optimizer with aggressive Huffman recompression"
    HOMEPAGE_URL "https://github.com/buba5473/mp3packercpp"
    LANGUAGES    CXX
)


# ---------------------------------------------------------------------------
#  Windows resource language (windres / rc.exe) — used for embedding
#  the application manifest and VERSIONINFO block into mp3packer.exe.
# ---------------------------------------------------------------------------
if(WIN32)
    enable_language(RC)
endif()

# ---------------------------------------------------------------------------
#  VERSIONINFO metadata (consumed by src/cli/mp3packer.rc.in).
# ---------------------------------------------------------------------------
set(PROJECT_VENDOR    "mp3packercpp contributors"
    CACHE STRING "Vendor name shown in Windows VERSIONINFO")
set(PROJECT_COPYRIGHT "Copyright (c) 2024-2026 mp3packercpp contributors"
    CACHE STRING "Copyright shown in Windows VERSIONINFO")

# VS_FF_DEBUG flag for VERSIONINFO in Debug builds.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(MP3PACKER_FILEFLAGS "0x1L")   # VS_FF_DEBUG
else()
    set(MP3PACKER_FILEFLAGS "0x0L")
endif()
# ---------------------------------------------------------------------------
#  C++23 standard — mandatory
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD          23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)   # -std=c++23, not -std=gnu++23
# The project contains no C++23 module units; disabling the Ninja
# P1689 dependency scan avoids probing libstdc++ std.cc / std.compat.cc
# with our warning flags on every configure (pure noise + latency).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# ---------------------------------------------------------------------------
#  Default build type
# ---------------------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
        Debug Release RelWithDebInfo MinSizeRel)
endif()

# ---------------------------------------------------------------------------
#  Global output directories
# ---------------------------------------------------------------------------
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# ---------------------------------------------------------------------------
#  Export compile commands for clangd / tooling
# ---------------------------------------------------------------------------
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---------------------------------------------------------------------------
#  Position-independent code (needed for shared libraries, harmless for static)
# ---------------------------------------------------------------------------
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ============================================================================
#  Options
# ============================================================================
if(NOT DEFINED MP3PACKER_BUILD_TESTS)
  set(_mp3packer_tests_default ${PROJECT_IS_TOP_LEVEL})
else()
  set(_mp3packer_tests_default ${MP3PACKER_BUILD_TESTS})
endif()
option(MP3PACKER_BUILD_TESTS        "Build unit / golden / fuzz tests" ${_mp3packer_tests_default})
option(MP3PACKER_BUILD_BENCHMARKS   "Build Google Benchmark suite"     OFF)
option(MP3PACKER_ENABLE_LTO         "Enable link-time optimization"    ON)
option(MP3PACKER_ENABLE_NATIVE      "Tune for the host CPU (-march=native)" OFF)
option(MP3PACKER_ENABLE_AVX512      "Enable AVX-512 code paths"        ON)
option(MP3PACKER_ENABLE_AVX2        "Enable AVX2 code paths"           ON)
option(MP3PACKER_ENABLE_SSE41       "Enable SSE4.1 code paths"         ON)
option(MP3PACKER_WARNINGS_AS_ERRORS "Treat warnings as errors"         OFF)
option(MP3PACKER_ENABLE_PGO         "Enable Profile-Guided Optimization" OFF)
option(MP3PACKER_STATIC_RUNTIME     "Statically link libstdc++/libgcc (UNIX, not Apple)" OFF)
option(MP3PACKER_BUILD_CLI          "Build the mp3packer CLI executable" ON)
option(MP3PACKER_INSTALL_HEADERS    "Install public headers"           ON)

# Baseline `-march` for the whole binary. SIMD kernels override it
# per-source via `set_source_files_properties(... COMPILE_OPTIONS ...)`.
# Set to `x86-64-v3` (Haswell+) if you only target modern CPUs and
# want the extra performance without the portability cost of
# `-march=native`.
set(MP3PACKER_BASELINE_MARCH "x86-64-v2" CACHE STRING
    "Baseline -march (x86-64-v2, x86-64-v3, ...). Empty disables.")

# ============================================================================
#  Compiler detection
# ============================================================================
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(MP3PACKER_GCC_LIKE ON)
elseif(MSVC)
    set(MP3PACKER_MSVC ON)
    add_compile_options(/Zc:__cplusplus)
else()
    message(FATAL_ERROR "Unsupported compiler: ${CMAKE_CXX_COMPILER_ID}")
endif()

# ============================================================================
#  Architecture check
# ============================================================================
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(MP3PACKER_ARCH_X86_64 ON)
else()
    set(MP3PACKER_ARCH_X86_64 OFF)
    if(MP3PACKER_ENABLE_AVX512 OR MP3PACKER_ENABLE_AVX2 OR MP3PACKER_ENABLE_SSE41)
        message(WARNING
            "SIMD options enabled but target arch is '${CMAKE_SYSTEM_PROCESSOR}'. "
            "SIMD source files will be skipped; only the scalar path will be built.")
    endif()
endif()

# ============================================================================
#  Global compile flags
# ============================================================================
if(MP3PACKER_GCC_LIKE)
    # -------- Warnings ----------------------------------------------------
    add_compile_options(
        -Wall -Wextra -Wpedantic
        -Wshadow
        -Wconversion
        -Wsign-conversion
        -Wcast-qual
        -Wcast-align
        -Wdouble-promotion
        -Wformat=2
        -Wimplicit-fallthrough
        -Wnull-dereference
        -Wold-style-cast
        -Woverloaded-virtual
        -Wnon-virtual-dtor
        -Wundef
        -Wunused
        -Wzero-as-null-pointer-constant
    )
    # -Wuseless-cast is GCC-only; Clang rejects it, which breaks
    # MP3PACKER_WARNINGS_AS_ERRORS=ON builds on clang64 / macOS clang.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-Wuseless-cast)
    endif()
    if(MP3PACKER_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()

    # -------- Debug --------------------------------------------------------
    add_compile_options($<$<CONFIG:Debug>:-O0>)
    add_compile_options($<$<CONFIG:Debug>:-g3>)
    add_compile_options($<$<CONFIG:Debug>:-fno-omit-frame-pointer>)
    add_compile_options($<$<CONFIG:Debug>:-fstack-protector-strong>)

    # -------- Release ------------------------------------------------------
    add_compile_options($<$<CONFIG:Release>:-O3>)
    add_compile_options($<$<CONFIG:Release>:-fno-math-errno>)
    add_compile_options($<$<CONFIG:Release>:-fno-trapping-math>)
    add_compile_options($<$<CONFIG:Release>:-fstrict-aliasing>)
    add_compile_options($<$<CONFIG:Release>:-fno-plt>)
add_compile_options($<$<CONFIG:Release>:-fno-semantic-interposition>)
    add_compile_options($<$<CONFIG:Release>:-fvisibility=hidden>)
    add_compile_options($<$<CONFIG:Release>:-fvisibility-inlines-hidden>)

    # -------- RelWithDebInfo ----------------------------------------------
    # Каждый опцион — отдельный генератор: CMake разбивает
    # аргументы команды по ';' ДО вычисления $<...>, поэтому
    # список опций внутри одного $<...> приводил к появлению
    # литеральных токенов '...>' в командной строке компилятора.
    add_compile_options($<$<CONFIG:RelWithDebInfo>:-O2>)
    add_compile_options($<$<CONFIG:RelWithDebInfo>:-g>)
    add_compile_options($<$<CONFIG:RelWithDebInfo>:-fno-omit-frame-pointer>)
    add_compile_options($<$<CONFIG:RelWithDebInfo>:-fvisibility=hidden>)

    # -------- MinSizeRel ---------------------------------------------------
    add_compile_options($<$<CONFIG:MinSizeRel>:-Os>)
    add_compile_options($<$<CONFIG:MinSizeRel>:-ffunction-sections>)
    add_compile_options($<$<CONFIG:MinSizeRel>:-fdata-sections>)
endif()

# ============================================================================
#  Architecture-specific baseline tuning
# ============================================================================
if(MP3PACKER_GCC_LIKE AND MP3PACKER_ARCH_X86_64)
    if(MP3PACKER_ENABLE_NATIVE)
        add_compile_options(-march=native -mtune=native)
        message(STATUS "mp3packercpp: using -march=native")
    elseif(MP3PACKER_BASELINE_MARCH)
        # Baseline ISA for the whole binary; per-source overrides
        # for the SIMD kernels are applied below.
        add_compile_options(-march=${MP3PACKER_BASELINE_MARCH} -mtune=generic)
        message(STATUS
            "mp3packercpp: baseline -march=${MP3PACKER_BASELINE_MARCH}")
    endif()

    add_compile_options(-m64)
    add_link_options(-m64)

    # FP math: strict IEEE, but allow FMA contraction for speed.
    add_compile_options(-ffp-contract=fast)
endif()

# ============================================================================
#  Link-Time / Interprocedural Optimization
# ============================================================================
#  Summary below prints ${MP3PACKER_IPO_OK}; without a default it
#  expanded to an empty string in Debug / LTO=OFF builds.
set(MP3PACKER_IPO_STATUS "OFF")
if(MP3PACKER_ENABLE_LTO AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    include(CheckIPOSupported)
    check_ipo_supported(RESULT MP3PACKER_IPO_SUPPORTED OUTPUT MP3PACKER_IPO_MSG)
    if(MP3PACKER_IPO_SUPPORTED)
        set(MP3PACKER_IPO_STATUS "ON")
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE        ON)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_MINSIZEREL     ON)
        message(STATUS "mp3packercpp: IPO/LTO enabled")
    else()
        message(WARNING "mp3packercpp: IPO not supported — ${MP3PACKER_IPO_MSG}")
    endif()
endif()

# ThinLTO for Clang (better build times, similar perf to full LTO).
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND MP3PACKER_ENABLE_LTO)
    add_compile_options($<$<CONFIG:Release>:-flto=thin>)
    add_link_options($<$<CONFIG:Release>:-flto=thin>)
endif()

# ============================================================================
#  Static runtime (Linux, optional)
# ============================================================================
if(MP3PACKER_STATIC_RUNTIME AND UNIX AND NOT APPLE)
    add_link_options(-static-libgcc -static-libstdc++)
    add_link_options(-Wl,-Bstatic -lstdc++ -Wl,-Bdynamic)
    message(STATUS "mp3packercpp: static runtime enabled")
endif()

# ============================================================================
#  PGO (Profile-Guided Optimization)
# ============================================================================
set(MP3PACKER_PGO_MODE "auto" CACHE STRING "PGO stage: generate|use|auto")
if(MP3PACKER_ENABLE_PGO AND MP3PACKER_GCC_LIKE)
    if(MP3PACKER_PGO_MODE STREQUAL "use" AND NOT EXISTS "${CMAKE_BINARY_DIR}/pgo-data")
        message(FATAL_ERROR "MP3PACKER_PGO_MODE=use but pgo-data is missing")
    endif()
    if(EXISTS "${CMAKE_BINARY_DIR}/pgo-data" AND NOT MP3PACKER_PGO_MODE STREQUAL "generate")
        add_compile_options(-fprofile-use=${CMAKE_BINARY_DIR}/pgo-data)
        add_compile_options(-fprofile-correction)
        add_link_options(-fprofile-use=${CMAKE_BINARY_DIR}/pgo-data)
        message(STATUS "mp3packercpp: PGO use (data: ${CMAKE_BINARY_DIR}/pgo-data)")
    else()
        add_compile_options(-fprofile-generate=${CMAKE_BINARY_DIR}/pgo-data)
        add_link_options(-fprofile-generate=${CMAKE_BINARY_DIR}/pgo-data)
        message(STATUS "mp3packercpp: PGO generate → run tests, then rebuild")
    endif()
endif()

# ============================================================================
#  Dependencies
# ============================================================================
include(FetchContent)

# --- minimp3 (third-party MP3 decoder — reserved for PCM verification) ---
option(MP3PACKER_FETCH_MINIMP3
    "Download minimp3 automatically for PCM-level golden verification" ON)

set(MP3PACKER_MINIMP3_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/minimp3"
    CACHE PATH "Path to minimp3 headers")

# Two verification levels exist:
#   * structural  — Mp3Optimizer::verify_round_trip() re-parses the output
#     and compares Huffman coefficients / side info / scalefactors;
#   * PCM-exact   — the --self-test PCM stage decodes both
#     streams through core/decoder.hpp (minimp3) and compares samples.
# MP3PACKER_HAVE_MINIMP3 is consumed by src/core/decoder.cpp; when it is
# 0 the wrapper returns DecodeError::Unsupported and the PCM test skips.
#
# NOTE: minimp3 is *not* a replacement for core/huffman_tables.cpp.
# huffman_tables.* are static ISO 11172-3 Table B.7 code tables used
# by our own Huffman encoder/decoder. minimp3 is a full MP3->PCM
# decoder (Huffman → requant → reorder → stereo → alias → IMDCT →
# filterbank). See readme.md "Huffman tables vs. minimp3 decoder".
# Pinned ref for reproducibility; override with -DMP3PACKER_MINIMP3_TAG=<commit>.
set(MP3PACKER_MINIMP3_TAG "master" CACHE STRING
    "minimp3 git ref used by FetchContent (pin a commit hash for reproducible builds)")
option(MP3PACKER_REQUIRE_PINNED_DEPS
    "Fail configuration when a fetched dependency is not pinned to a commit" OFF)
if(MP3PACKER_FETCH_MINIMP3 AND MP3PACKER_MINIMP3_TAG STREQUAL "master")
    if(MP3PACKER_REQUIRE_PINNED_DEPS)
        message(FATAL_ERROR
            "MP3PACKER_MINIMP3_TAG is 'master'. Pin a commit hash via "
            "-DMP3PACKER_MINIMP3_TAG=<sha> for reproducible builds.")
    else()
        message(WARNING
            "MP3PACKER_MINIMP3_TAG is 'master' — pin a commit hash for "
            "reproducible builds (-DMP3PACKER_REQUIRE_PINNED_DEPS=ON to enforce)")
    endif()
endif()
if(MP3PACKER_FETCH_MINIMP3 AND NOT EXISTS "${MP3PACKER_MINIMP3_DIR}/minimp3.h")
    FetchContent_Declare(minimp3
        GIT_REPOSITORY https://github.com/lieff/minimp3.git
        GIT_TAG        ${MP3PACKER_MINIMP3_TAG}
        GIT_SHALLOW    TRUE
    )
    FetchContent_GetProperties(minimp3)
if(NOT minimp3_POPULATED)
# CMP0169 (CMake 3.30+): FetchContent_Populate() with declared details
# is deprecated. minimp3 ships no CMakeLists.txt, so MakeAvailable()
# cannot be used; scope the old policy to this call instead.
if(POLICY CMP0169)
cmake_policy(PUSH)
cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_Populate(minimp3)
if(POLICY CMP0169)
cmake_policy(POP)
endif()
endif()
    set(MP3PACKER_MINIMP3_DIR "${minimp3_SOURCE_DIR}")
    message(STATUS
        "mp3packercpp: fetched minimp3 (${MP3PACKER_MINIMP3_TAG}) → ${MP3PACKER_MINIMP3_DIR}")
endif()

if(EXISTS "${MP3PACKER_MINIMP3_DIR}/minimp3.h")
    set(MP3PACKER_HAVE_MINIMP3 ON)
    message(STATUS
        "mp3packercpp: minimp3 found at ${MP3PACKER_MINIMP3_DIR} "
        "(PCM round-trip tests enabled)")
else()
    set(MP3PACKER_HAVE_MINIMP3 OFF)
    message(STATUS
        "mp3packercpp: minimp3 not found — PCM-level verification disabled. "
        "Structural round-trip verification remains active. "
        "Set -DMP3PACKER_FETCH_MINIMP3=ON to auto-download.")
endif()

# --- GoogleTest (only if tests enabled) -----------------------------------
if(MP3PACKER_BUILD_TESTS)
    # Prefer a system / vcpkg / conan GTest to keep the build
    # working offline. Fall back to FetchContent only when the
    # package is not available.
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        message(STATUS
            "mp3packercpp: system GTest not found — fetching from GitHub")
        FetchContent_Declare(googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG        v1.15.2
            GIT_SHALLOW    TRUE
        )
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
        # Third-party warnings: gtest compiles itself with our global
        # warning flags (-Wuseless-cast / -Wattributes /
        # -Wstringop-overread fire on its internals — not actionable).
        # Silence locally for the gtest/gmock targets; our code stays
        # strict.
        foreach(tgt gtest gtest_main gmock gmock_main)
            if(TARGET ${tgt})
                target_compile_options(${tgt} PRIVATE -w)
            endif()
        endforeach()
    else()
        message(STATUS
            "mp3packercpp: using system GTest ${GTest_VERSION}")
    endif()
endif()

# --- Google Benchmark (only if benchmarks enabled) -------------------------
if(MP3PACKER_BUILD_BENCHMARKS)
    FetchContent_Declare(benchmark
        GIT_REPOSITORY https://github.com/google/benchmark.git
        GIT_TAG        v1.9.1
        GIT_SHALLOW    TRUE
    )
    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(benchmark)
    # Third-party warnings are not actionable under -Werror.
    foreach(tgt benchmark benchmark_main)
    if(TARGET ${tgt})
    target_compile_options(${tgt} PRIVATE -w)
    endif()
    endforeach()
endif()

# ============================================================================
#  Core library — mp3packercore
# ============================================================================
add_library(mp3packercore STATIC
    # Core pipeline
    src/core/bit_reservoir.cpp
    src/core/huffman.cpp
    src/core/huffman_tables.cpp
    src/core/frame_packer.cpp
    src/core/vbr_cbr.cpp
    src/core/lame_header.cpp
    src/core/bitrate_ctrl.cpp
    src/core/parse.cpp
    src/core/optimizer.cpp
src/core/optimizer_verify.cpp
    src/core/verify_report.cpp

    # Platform support
    src/platform/unicode_path.cpp

    # Internal minimp3 wrapper (stub when minimp3 is unavailable;
    # used only by tests via decode_mp3_to_pcm16()).
    src/core/decoder.cpp

    # SIMD dispatch (always compiled)
    src/simd/dispatch.cpp
)

# ---- Conditional SIMD kernels ---------------------------------------------
#  Each SIMD file is added only when its ISA is enabled AND the target is
#  x86_64. On non-x86 or when the ISA is disabled, the file is omitted and
#  the inline scalar shims from the corresponding header are used.
#
if(MP3PACKER_ARCH_X86_64 AND MP3PACKER_ENABLE_SSE41
   AND NOT MSVC)  # MSVC has no target attributes
    target_sources(mp3packercore PRIVATE
        src/simd/huffman_sse41.cpp
    )
    target_compile_definitions(mp3packercore PUBLIC  MP3PACKER_ENABLE_SSE41=1)
endif()

if(MP3PACKER_ARCH_X86_64 AND MP3PACKER_ENABLE_AVX2
   AND NOT MSVC)
    target_sources(mp3packercore PRIVATE
        src/simd/huffman_avx2.cpp
    )
    target_compile_definitions(mp3packercore PUBLIC  MP3PACKER_ENABLE_AVX2=1)
endif()

if(MP3PACKER_ARCH_X86_64 AND MP3PACKER_ENABLE_AVX512
   AND NOT MSVC)
    target_sources(mp3packercore PRIVATE
        src/simd/huffman_avx512.cpp
    )
    target_compile_definitions(mp3packercore PUBLIC  MP3PACKER_ENABLE_AVX512=1)
endif()

# ---- Third-party header hygiene ------------------------------------
#  decoder.cpp is the only TU including minimp3.h; its C-style code
#  trips -Wold-style-cast / -Wconversion / -Wuseless-cast. Silence
#  locally so trace logs stay readable; project code stays strict.
# -Wuseless-cast is GCC-only; Clang rejects the -Wno- form as an
# unknown warning option. Split the suppression list by compiler.
set(_mp3packer_minimp3_suppress
"-Wno-old-style-cast;-Wno-conversion;-Wno-sign-conversion;-Wno-double-promotion;-Wno-cast-align")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
list(APPEND _mp3packer_minimp3_suppress "-Wno-useless-cast")
endif()
set_source_files_properties(src/core/decoder.cpp PROPERTIES
COMPILE_OPTIONS "${_mp3packer_minimp3_suppress}")
# ---- Include directories ---------------------------------------------------
target_include_directories(mp3packercore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${MP3PACKER_MINIMP3_DIR}
)

# Propagate the minimp3 availability flag to all consumers
# (#if guards in tests). The header path stays PRIVATE because
# only decoder.cpp includes minimp3.h directly.
if(MP3PACKER_HAVE_MINIMP3)
    target_compile_definitions(mp3packercore PUBLIC MP3PACKER_HAVE_MINIMP3=1)
endif()

target_compile_features(mp3packercore PUBLIC cxx_std_23)
target_compile_options(mp3packercore PRIVATE $<$<CONFIG:Release>:-funroll-loops>)

# ---- Per-source SIMD flags -------------------------------------------------
#  These files use intrinsics and MUST be compiled with matching flags.
#  Each kernel gets explicit -m flags plus -mno-<wider ISA> so the
#  compiler cannot emit instructions the runtime dispatch will not
#  guard for this file.
#
set_source_files_properties(src/simd/huffman_sse41.cpp PROPERTIES
    COMPILE_OPTIONS "-msse4.1;-mno-avx"
)
set_source_files_properties(src/simd/huffman_avx2.cpp PROPERTIES
    COMPILE_OPTIONS "-mavx2;-mfma;-mno-avx512f"
)
if(MP3PACKER_ARCH_X86_64 AND MP3PACKER_ENABLE_AVX512)
    set_source_files_properties(src/simd/huffman_avx512.cpp PROPERTIES
        COMPILE_OPTIONS
            "-mavx512f;-mavx512dq;-mavx512bw;-mavx512vl;-mfma"
    )
endif()

# ---- Feature macros --------------------------------------------------------
target_compile_definitions(mp3packercore
    PUBLIC
        MP3PACKER_VERSION="${PROJECT_VERSION}"
)

# ---- Threading -------------------------------------------------------------
find_package(Threads REQUIRED)
target_link_libraries(mp3packercore PUBLIC Threads::Threads)

# ---- macOS: CoreFoundation backs Unicode normalization (NFD/NFC) --------
#  unicode_path.cpp uses CFStringNormalize instead of a partial, hand-rolled
#  Unicode table. Only Apple targets link it; other platforms normalize to
#  a no-op, which is correct for their filesystems.
if(APPLE)
find_library(COREFOUNDATION_LIBRARY CoreFoundation REQUIRED)
target_link_libraries(mp3packercore PUBLIC ${COREFOUNDATION_LIBRARY})
target_compile_definitions(mp3packercore PRIVATE MP3PACKER_HAVE_COREFOUNDATION=1)
message(STATUS "mp3packercpp: CoreFoundation -> ${COREFOUNDATION_LIBRARY}")
endif()

# ---- Alias -----------------------------------------------------------------
add_library(mp3packer::core ALIAS mp3packercore)

# ============================================================================
#  CLI executable — mp3packer
# ============================================================================
if(MP3PACKER_BUILD_CLI)
    add_executable(mp3packer
        src/cli/main.cpp
        src/cli/dir_processor.cpp
        src/cli/i18n.cpp
        src/cli/args.cpp
        src/cli/self_test.cpp
    )

    target_link_libraries(mp3packer PRIVATE mp3packer::core)

    # Windows resources: embedded application manifest + VERSIONINFO
    # ---------------------------------------------------------------------
    #  mp3packer.rc.in is configured (CMake substitutes @PROJECT_VERSION@
    #  and related variables) and compiled by windres / rc.exe. The
    #  embedded manifest enables longPathAware, UTF-8 active code page,
    #  and PerMonitorV2 DPI awareness on Windows. Without this block
    #  the .rc.in / .manifest files exist on disk but never reach the
    #  binary.
    if(WIN32)
        set(MP3PACKER_RC_IN  "${CMAKE_CURRENT_SOURCE_DIR}/src/cli/mp3packer.rc.in")
        set(MP3PACKER_RC_OUT "${CMAKE_CURRENT_BINARY_DIR}/mp3packer.rc")
        if(EXISTS "${MP3PACKER_RC_IN}")
            configure_file("${MP3PACKER_RC_IN}" "${MP3PACKER_RC_OUT}" @ONLY)
            target_sources(mp3packer PRIVATE "${MP3PACKER_RC_OUT}")
            set_source_files_properties("${MP3PACKER_RC_OUT}"
                PROPERTIES LANGUAGE RC)
        endif()
    endif()


    # ---------------------------------------------------------------------
    #  libstdc++exp — GCC 14+ runtime for std::print
    #  ---------------------------------------------------------------------
    #  std::print in GCC 14+ delegates to std::__open_terminal /
    #  std::__write_to_terminal, whose definitions live in a SEPARATE
    #  library libstdc++exp.a (not libstdc++.a). Without this, linking
    #  fails with `undefined reference to std::__open_terminal`.
    #
    #  We do not hard-code the name — find_library searches the standard
    #  GCC library directory (which is on the linker path for MinGW /
    #  Linux). If not found, the check below aborts the configure step
    #  with a clear message rather than failing at link time.
    # Invalidate cached experimental-library paths when the compiler changes:
    # a stale STDCXXEXP_LIBRARY from another GCC version breaks std::print links.
    set(_mp3packer_cxx_sig "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}")
    if(DEFINED MP3PACKER_CXX_SIG AND NOT MP3PACKER_CXX_SIG STREQUAL _mp3packer_cxx_sig)
        unset(STDCXXEXP_LIBRARY CACHE)
        unset(CXXEXP_LIBRARY CACHE)
    endif()
    set(MP3PACKER_CXX_SIG "${_mp3packer_cxx_sig}" CACHE INTERNAL "")
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
        AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "14")
    find_library(STDCXXEXP_LIBRARY
            NAMES stdc++exp
            DOC "GCC experimental C++23 library (std::print runtime)")
        if(NOT STDCXXEXP_LIBRARY)
            message(FATAL_ERROR
                "libstdc++exp not found — required by std::print with GCC ${CMAKE_CXX_COMPILER_VERSION}.\n"
                "On MSYS2 UCRT64: pacman -S --force mingw-w64-ucrt-x86_64-gcc\n"
                "On Debian/Ubuntu: apt install g++-${CMAKE_CXX_COMPILER_VERSION}")
        endif()
        message(STATUS
            "mp3packercpp: libstdc++exp → ${STDCXXEXP_LIBRARY}")
        target_link_libraries(mp3packer PRIVATE ${STDCXXEXP_LIBRARY})
    endif()

    # Clang on Windows (CLANG64): std::print symbols live in
# libc++experimental.a; link it when present (harmless otherwise).
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND WIN32)
find_library(CXXEXP_LIBRARY NAMES c++experimental)
if(CXXEXP_LIBRARY)
target_link_libraries(mp3packer PRIVATE ${CXXEXP_LIBRARY})
message(STATUS "mp3packercpp: libc++experimental -> ${CXXEXP_LIBRARY}")
endif()
endif()
# Faster startup and better security on Linux.
    if(UNIX AND NOT APPLE)
        target_link_options(mp3packer PRIVATE
            -Wl,-z,now
            -Wl,-z,relro
            -Wl,--as-needed
            -Wl,--gc-sections
        )
    endif()

    # On Windows, mark as a console app so stdout/stderr work.
    if(WIN32)
        set_target_properties(mp3packer PROPERTIES
            WIN32_EXECUTABLE OFF
        )
    endif()
endif()

# ============================================================================
#  Tests
# ============================================================================
if(MP3PACKER_BUILD_TESTS)
    enable_testing()
    # GoogleTest discovery helper (used by every test target below).
    include(GoogleTest)

    # --- Unit tests (core) -------------------------------------------------
    file(GLOB MP3PACKER_UNIT_TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/*.cpp")
    if(MP3PACKER_UNIT_TEST_SOURCES)
        add_executable(mp3packer_tests ${MP3PACKER_UNIT_TEST_SOURCES})
        target_link_libraries(mp3packer_tests
            PRIVATE mp3packer::core GTest::gtest_main)
        gtest_discover_tests(mp3packer_tests PROPERTIES LABELS "unit" DISCOVERY_TIMEOUT 120)
    else()
        message(STATUS "mp3packercpp: tests/unit empty — mp3packer_tests skipped")
    endif()

    # --- CLI tests (dir_processor + main dispatch) ------------------------
    file(GLOB MP3PACKER_CLI_TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli/*.cpp")
    if(MP3PACKER_BUILD_CLI AND MP3PACKER_CLI_TEST_SOURCES)
        add_executable(mp3packer_cli_tests
            ${MP3PACKER_CLI_TEST_SOURCES}
            src/cli/dir_processor.cpp
            src/cli/i18n.cpp
            src/cli/args.cpp
            src/cli/self_test.cpp
        )
        target_include_directories(mp3packer_cli_tests
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(mp3packer_cli_tests
            PRIVATE mp3packer::core GTest::gtest_main
        )
        if(STDCXXEXP_LIBRARY)
            target_link_libraries(mp3packer_cli_tests
                PRIVATE ${STDCXXEXP_LIBRARY})
        endif()
        gtest_discover_tests(mp3packer_cli_tests
            PROPERTIES LABELS "cli" DISCOVERY_TIMEOUT 120)
    endif()

    # --- Golden / regression tests ----------------------------------------
    file(GLOB MP3PACKER_GOLDEN_TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/*.cpp")
    if(MP3PACKER_GOLDEN_TEST_SOURCES)
        add_executable(mp3packer_golden ${MP3PACKER_GOLDEN_TEST_SOURCES})
        target_link_libraries(mp3packer_golden
            PRIVATE mp3packer::core GTest::gtest_main)
        gtest_discover_tests(mp3packer_golden PROPERTIES LABELS "golden" DISCOVERY_TIMEOUT 120)
    else()
        message(STATUS "mp3packercpp: tests/golden empty — mp3packer_golden skipped")
    endif()

    # --- Fuzz tests (Clang + libFuzzer) ------------------------------------
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(MP3PACKER_FUZZ_TARGETS
            fuzz_frame_decode
            fuzz_repack
            fuzz_header_parse
            fuzz_huffman_decode
            fuzz_huffman_vs_exhaustive
            fuzz_probe_frame
            fuzz_reservoir_solve
            fuzz_tags
            fuzz_cli_args
            )

        foreach(fuzz_name IN LISTS MP3PACKER_FUZZ_TARGETS)
            set(fuzz_src
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/${fuzz_name}.cpp")
            if(NOT EXISTS "${fuzz_src}")
                message(STATUS "mp3packercpp: skipping fuzz target ${fuzz_name} (no source)")
                continue()
            endif()
            add_executable(mp3packer_${fuzz_name}
            ${fuzz_src}
            )
            # The CLI-arg target exercises cli/args.cpp, which is not part of
            # mp3packercore; compile it (and its i18n dependency) into the target.
            if(fuzz_name STREQUAL "fuzz_cli_args")
                target_sources(mp3packer_${fuzz_name} PRIVATE
                    src/cli/args.cpp
                    src/cli/i18n.cpp
                )
            endif()
            target_link_libraries(mp3packer_${fuzz_name}
                PRIVATE mp3packer::core
            )
            target_compile_options(mp3packer_${fuzz_name} PRIVATE
                -fsanitize=fuzzer
                -fno-omit-frame-pointer
                -g
            )
            target_link_options(mp3packer_${fuzz_name} PRIVATE
                -fsanitize=fuzzer
            )
            set_target_properties(mp3packer_${fuzz_name} PROPERTIES
                EXCLUDE_FROM_ALL TRUE
                LABELS "fuzz"
            )
        endforeach()
    else()
        message(STATUS "mp3packercpp: fuzz targets require Clang — skipped")
    endif()
endif()

# ============================================================================
#  Benchmarks
# ============================================================================
if(MP3PACKER_BUILD_BENCHMARKS)
    file(GLOB MP3PACKER_BENCH_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/bench/*.cpp")
    add_executable(mp3packer_bench
        ${MP3PACKER_BENCH_SOURCES})
    target_link_libraries(mp3packer_bench
        PRIVATE mp3packer::core
                benchmark::benchmark
                benchmark::benchmark_main
    )
    # -march=native makes the benchmark binary non-distributable and
    # breaks on heterogeneous CI runners; allow opting out.
    option(MP3PACKER_BENCH_NATIVE
           "Tune benchmarks for the host CPU (-march=native)" ON)
    target_compile_options(mp3packer_bench PRIVATE
        $<$<CONFIG:Release>:-O3>)
    if(MP3PACKER_BENCH_NATIVE AND MP3PACKER_ARCH_X86_64)
        target_compile_options(mp3packer_bench PRIVATE
            $<$<CONFIG:Release>:-march=native>)
    endif()
endif()

# ============================================================================
#  Install rules
# ============================================================================
include(GNUInstallDirs)

if(MP3PACKER_BUILD_CLI)
    install(TARGETS mp3packer
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT Runtime
    )
endif()

install(TARGETS mp3packercore
    EXPORT      mp3packercore-targets
    ARCHIVE     DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY     DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME     DESTINATION ${CMAKE_INSTALL_BINDIR}
    COMPONENT   Development
)

if(MP3PACKER_INSTALL_HEADERS)
    # NOTE: src/cli/self_test.hpp and self_test_corpus.hpp are test-support
    # headers. They are installed for embedders that compile self_test.cpp
    # themselves; the symbols live in the CLI, NOT in mp3packercore.
    install(DIRECTORY src/core src/simd src/platform src/cli
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        COMPONENT Development
        FILES_MATCHING
        PATTERN "*.hpp"
        PATTERN "*.h"
        PATTERN "self_test*" EXCLUDE
    )
    install(FILES src/cli/self_test.hpp src/cli/self_test_corpus.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cli
        COMPONENT TestDev
    )
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    install(FILES LICENSE
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/licenses/mp3packercpp
        COMPONENT Runtime
    )
endif()

install(EXPORT mp3packercore-targets
    FILE      mp3packercore-targets.cmake
    NAMESPACE mp3packer::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mp3packercore
    COMPONENT Development
)

include(CMakePackageConfigHelpers)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/mp3packercore-config-version.cmake"
    VERSION       ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mp3packercore-config.cmake.in")
    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mp3packercore-config.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/mp3packercore-config.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mp3packercore
    )
else()
    message(FATAL_ERROR
        "cmake/mp3packercore-config.cmake.in is missing. It is part of the "
        "source tree; restore it instead of relying on a second, inline "
        "copy of the package-config template.")
endif()

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/mp3packercore-config.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/mp3packercore-config-version.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mp3packercore
    COMPONENT Development
)

# ============================================================================
#  CPack — packaging
# ============================================================================
set(CPACK_PACKAGE_NAME             "mp3packercpp")
set(CPACK_PACKAGE_VENDOR           "buba5473")
set(CPACK_PACKAGE_VERSION          "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION      "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_HOMEPAGE_URL     "${PROJECT_HOMEPAGE_URL}")
set(CPACK_PACKAGE_CONTACT          "https://github.com/buba5473")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    set(CPACK_RESOURCE_FILE_LICENSE
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
else()
    set(_mp3packer_license_stub
        "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.stub")
    if(NOT EXISTS "${_mp3packer_license_stub}")
        file(WRITE "${_mp3packer_license_stub}"
            "mp3packercpp — MIT License.\n")
    endif()
    set(CPACK_RESOURCE_FILE_LICENSE "${_mp3packer_license_stub}")
endif()
set(CPACK_GENERATOR                "TGZ;ZIP")

if(WIN32)
  # Only advertise installers whose toolchains are actually present.
  find_program(MP3PACKER_MAKENSIS_EXECUTABLE makensis)
  if(MP3PACKER_MAKENSIS_EXECUTABLE)
    list(APPEND CPACK_GENERATOR "NSIS")
  endif()
  find_program(MP3PACKER_WIX_CANDLE_EXECUTABLE candle)
  if(MP3PACKER_WIX_CANDLE_EXECUTABLE)
    list(APPEND CPACK_GENERATOR "WIX")
  endif()
elseif(APPLE)
    list(APPEND CPACK_GENERATOR "DragNDrop")
else()
    list(APPEND CPACK_GENERATOR "DEB;RPM")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS   "libstdc++6 (>= 14)")
    set(CPACK_RPM_PACKAGE_AUTOREQ      ON)
endif()

include(CPack)

# ============================================================================
#  CI-friendly targets
# ============================================================================

# Built-in regression battery as a ctest entry (label: core).
if(MP3PACKER_BUILD_TESTS AND MP3PACKER_BUILD_CLI AND TARGET mp3packer)
add_test(NAME self-test COMMAND mp3packer --self-test --depth quick)
set_tests_properties(self-test PROPERTIES LABELS "core")
if(UNIX)
    add_test(NAME hygiene.single_minimp3_impl
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_single_definition.sh")
    set_tests_properties(hygiene.single_minimp3_impl PROPERTIES LABELS "unit")
endif()
endif()
if(MP3PACKER_BUILD_TESTS AND UNIX AND MP3PACKER_BUILD_CLI)
    # Integration scripts (require lame/ffmpeg/mpg123/mp3val;
    # each script self-skips if its external tools are missing).
    foreach(script test_matrix test_regression test_random)
        set(script_path "${CMAKE_CURRENT_SOURCE_DIR}/scripts/${script}.sh")
        if(EXISTS "${script_path}")
            add_test(NAME "scripts.${script}"
                COMMAND bash "${script_path}")
            set_tests_properties("scripts.${script}" PROPERTIES
                ENVIRONMENT "MP3PACKER=$<TARGET_FILE:mp3packer>;MATRIX_DEPTH=quick;SEED=42;N_CASES=10"
                LABELS "integration;${script}"
            )
        endif()
    endforeach()
endif()

if(MP3PACKER_BUILD_TESTS)
    #  ctest runs unit + cli + golden + integration labels, so `check`
    #  must build every test target AND the CLI (integration scripts
    #  invoke $<TARGET_FILE:mp3packer>). Depending on mp3packer_tests
    #  alone made `--target check` fail on a fresh build directory.
    set(MP3PACKER_CHECK_DEPS "")
    if(TARGET mp3packer_tests)
        list(APPEND MP3PACKER_CHECK_DEPS mp3packer_tests)
    endif()
    if(TARGET mp3packer_cli_tests)
        list(APPEND MP3PACKER_CHECK_DEPS mp3packer_cli_tests)
    endif()
    if(TARGET mp3packer_golden)
        list(APPEND MP3PACKER_CHECK_DEPS mp3packer_golden)
    endif()
    if(TARGET mp3packer)
        list(APPEND MP3PACKER_CHECK_DEPS mp3packer)
    endif()
    add_custom_target(check
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
        DEPENDS ${MP3PACKER_CHECK_DEPS}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Running mp3packercpp test suite"
    )
endif()

if(MP3PACKER_BUILD_BENCHMARKS)
    add_custom_target(bench-quick
        COMMAND $<TARGET_FILE:mp3packer_bench> --benchmark_min_time=0.1s
        DEPENDS mp3packer_bench
        COMMENT "Running short benchmarks"
    )
endif()

if(MP3PACKER_ENABLE_PGO AND TARGET mp3packer)
  add_custom_target(pgo-train
    COMMAND $<TARGET_FILE:mp3packer> --self-test --depth full
    COMMENT "PGO training: self-test corpus (run before the use stage)")
endif()
find_program(CLANG_FORMAT_EXECUTABLE clang-format)
if(CLANG_FORMAT_EXECUTABLE)
    file(GLOB_RECURSE MP3PACKER_ALL_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/bench/*.cpp"
    )
    add_custom_target(format
        COMMAND ${CLANG_FORMAT_EXECUTABLE} -i ${MP3PACKER_ALL_SOURCES}
        COMMENT "Applying clang-format"
    )
endif()
# ============================================================================
#  Self-test crash-localisation trace (compile-time resource)
# ============================================================================
#  Bakes MP3PACKER_SELFTEST_TRACE=1 into every target that compiles
#  src/cli/self_test.cpp. The gate is evaluated at compile time only:
#  the program performs NO environment lookup (see the trace helper in
#  src/cli/self_test.cpp). Rebuild with -DMP3PACKER_SELFTEST_TRACE=ON to
#  obtain a binary that prints each invariant / corpus case to stderr,
#  localising hard crashes without any external variable.
option(MP3PACKER_SELFTEST_TRACE
       "Bake self-test stderr tracing into the binary (diagnostic)" OFF)
if(MP3PACKER_SELFTEST_TRACE)
    message(STATUS
        "mp3packercpp: self-test trace compiled in (MP3PACKER_SELFTEST_TRACE=1)")
    if(TARGET mp3packer)
        target_compile_definitions(mp3packer PRIVATE MP3PACKER_SELFTEST_TRACE=1)
    endif()
    if(TARGET mp3packercore)
        target_compile_definitions(mp3packercore PRIVATE MP3PACKER_SELFTEST_TRACE=1)
    endif()
    if(TARGET mp3packer_cli_tests)
        target_compile_definitions(mp3packer_cli_tests
            PRIVATE MP3PACKER_SELFTEST_TRACE=1)
    endif()
endif()


# ============================================================================
#  Sanitizers via system toolchain runtimes (cmake/BuildAsan.cmake)
# ============================================================================
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildAsan.cmake")

# ============================================================================
#  Summary
# ============================================================================
message(STATUS "")
message(STATUS "================ mp3packercpp ${PROJECT_VERSION} ================")
message(STATUS "  Compiler        : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  Build type      : ${CMAKE_BUILD_TYPE}")
message(STATUS "  C++ standard    : ${CMAKE_CXX_STANDARD}")
message(STATUS "  Target arch     : ${CMAKE_SYSTEM_PROCESSOR}")
message(STATUS "  LTO / IPO       : ${MP3PACKER_IPO_STATUS}")
message(STATUS "  Native tuning   : ${MP3PACKER_ENABLE_NATIVE}")
message(STATUS "  Baseline -march : ${MP3PACKER_BASELINE_MARCH}")
message(STATUS "  SSE4.1          : ${MP3PACKER_ENABLE_SSE41}")
message(STATUS "  AVX2            : ${MP3PACKER_ENABLE_AVX2}")
message(STATUS "  AVX-512         : ${MP3PACKER_ENABLE_AVX512}")
message(STATUS "  ASan            : ${MP3PACKER_ASAN_STATUS}")
message(STATUS "  UBSan           : ${MP3PACKER_UBSAN_STATUS}")
message(STATUS "  TSan            : ${MP3PACKER_TSAN_STATUS}")
message(STATUS "  PGO             : ${MP3PACKER_ENABLE_PGO}")
message(STATUS "  Static runtime  : ${MP3PACKER_STATIC_RUNTIME}")
message(STATUS "  Build CLI       : ${MP3PACKER_BUILD_CLI}")
message(STATUS "  Build tests     : ${MP3PACKER_BUILD_TESTS}")
message(STATUS "  Build benchs    : ${MP3PACKER_BUILD_BENCHMARKS}")
message(STATUS "  minimp3         : ${MP3PACKER_HAVE_MINIMP3}")
message(STATUS "==============================================================")
message(STATUS "")