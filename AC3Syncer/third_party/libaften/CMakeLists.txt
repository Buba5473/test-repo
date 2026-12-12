# ---------------------------------------------------------------------------
# libaften — статическая сборка AC-3 энкодера (LGPL-2.1-or-later).
#
# Собирается encoder core С потоками и С runtime-диспетчеризацией SIMD
# (SSE/SSE2/SSE3, AVX для оконной функции): они нужны и для --repair,
# и для полноценного --encode. Backend выбирается по CPUID.
# Все флаги оптимизации (CMAKE_BUILD_TYPE, LTO, -march, --gc-sections)
# наследуются из родительского проекта.
# ---------------------------------------------------------------------------

set(_aften_dir "${CMAKE_CURRENT_SOURCE_DIR}")

set(_aften_sources
    "${_aften_dir}/a52enc.c"
    "${_aften_dir}/bitalloc.c"
    "${_aften_dir}/bitio.c"
    "${_aften_dir}/crc.c"
    "${_aften_dir}/dynrng.c"
    "${_aften_dir}/window.c"
    "${_aften_dir}/mdct.c"
    "${_aften_dir}/exponent.c"
    "${_aften_dir}/filter.c"
    "${_aften_dir}/util.c"
    "${_aften_dir}/pcm/byteio.c"
    "${_aften_dir}/pcm/convert.c"
    "${_aften_dir}/pcm/pcm.c"
    "${_aften_dir}/pcm/raw.c"
    "${_aften_dir}/pcm/wav.c"
    "${_aften_dir}/x86_cpu_caps.c"
    "${_aften_dir}/sse_window.c"
    "${_aften_dir}/sse_mdct.c"
"${_aften_dir}/sse3_mdct.c"
"${_aften_dir}/sse_exponent.c"
    "${_aften_dir}/avx_window.c"
)

add_library(aften STATIC ${_aften_sources})
if(AC3SYNCER_DOUBLE)
    target_compile_definitions(aften PUBLIC CONFIG_DOUBLE)
endif()
# Static build: AFTEN_API must not expand to dllimport in the
# library's own definitions. PUBLIC so consumers inherit it.
target_compile_definitions(aften PUBLIC AFTEN_STATIC)

# --- Threading ------------------------------------------------------
if(WIN32)
    # PUBLIC: A52Context embeds A52GlobalThreadSync only when a thread
# backend is enabled, so any consumer including a52.h must see the
# same configuration or every field offset shifts.
target_compile_definitions(aften PUBLIC HAVE_WINDOWS_THREADS
        _WIN32_WINNT=0x0A00 WINVER=0x0A00)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(aften PUBLIC Threads::Threads)
    # PUBLIC: A52Context embeds A52GlobalThreadSync only when a thread
# backend is enabled, so any consumer including a52.h must see the
# same configuration or every field offset shifts.
target_compile_definitions(aften PUBLIC HAVE_POSIX_THREADS)
    include(CheckSymbolExists)
    # get_nprocs() is a GNU extension: detect it with the SAME feature
    # macro used at compile time, otherwise the check succeeds while
    # the declaration is hidden under -std=c99.
    set(CMAKE_REQUIRED_DEFINITIONS "-D_GNU_SOURCE")
    check_symbol_exists(get_nprocs "sys/sysinfo.h" _aften_have_get_nprocs)
    unset(CMAKE_REQUIRED_DEFINITIONS)
    if(_aften_have_get_nprocs)
        target_compile_definitions(aften PRIVATE HAVE_GET_NPROCS _GNU_SOURCE)
    endif()
endif()

# Apple: sysctl-based CPU counting in threading.h.
if(APPLE)
    target_compile_definitions(aften PRIVATE SYS_DARWIN)
endif()

target_include_directories(aften PUBLIC "${_aften_dir}")

# --- Feature detection -----------------------------------------------------
include(CheckIncludeFile)

# POSIX memalign for libaften/mem.h (aligned FLOAT buffers).
include(CheckSymbolExists)
set(CMAKE_REQUIRED_FLAGS "-D_POSIX_C_SOURCE=200112L")
check_symbol_exists(posix_memalign "stdlib.h" _aften_have_posix_memalign)
unset(CMAKE_REQUIRED_FLAGS)
if(MSVC)
    target_compile_definitions(aften PRIVATE HAVE_MM_MALLOC)
elseif(_aften_have_posix_memalign)
    target_compile_definitions(aften PRIVATE
        HAVE_POSIX_MEMALIGN
        _POSIX_C_SOURCE=200112L)
endif()
# 64-bit stdio positioning for pcm.c (Win32 uses _fseeki64).
if(NOT WIN32)
    set(CMAKE_REQUIRED_DEFINITIONS "-D_POSIX_C_SOURCE=200112L")
    check_symbol_exists(fseeko "stdio.h" _aften_have_fseeko)
    unset(CMAKE_REQUIRED_DEFINITIONS)
    if(_aften_have_fseeko)
        target_compile_definitions(aften PRIVATE
            HAVE_FSEEKO _POSIX_C_SOURCE=200112L)
    endif()
endif()

check_include_file(inttypes.h _aften_have_inttypes)
check_include_file(byteswap.h _aften_have_byteswap)
# CMAKE_C_BYTE_ORDER (CMake >= 3.20) instead of deprecated TestBigEndian
if(CMAKE_C_BYTE_ORDER STREQUAL "BIG_ENDIAN")
    set(_aften_big_endian TRUE)
else()
    set(_aften_big_endian FALSE)
endif()

# PUBLIC: encode.cpp сверяет kMaxEncoderThreads с этим значением.
target_compile_definitions(aften PUBLIC MAX_NUM_THREADS=32)
if(_aften_have_inttypes)
    target_compile_definitions(aften PRIVATE HAVE_INTTYPES_H)
endif()
if(_aften_have_byteswap)
    target_compile_definitions(aften PRIVATE HAVE_BYTESWAP_H)
endif()
if(_aften_big_endian)
    target_compile_definitions(aften PRIVATE WORDS_BIGENDIAN)
endif()

# --- x86 SIMD detection ---------------------------------------------
if(CMAKE_SYSTEM_PROCESSOR MATCHES "(x86_64|AMD64|amd64|i[3-6]86|x86)")
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-msse2")
    check_c_source_compiles("
        #include <emmintrin.h>
        int main(void){__m128 x=_mm_setzero_ps();(void)x;return 0;}
    " _aften_have_sse2)
    unset(CMAKE_REQUIRED_FLAGS)
    if(NOT _aften_have_sse2 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(_aften_have_sse2 TRUE)  # x64 MSVC baseline
    endif()
    if(_aften_have_sse2)
        target_compile_definitions(aften PRIVATE
            HAVE_MMX HAVE_SSE HAVE_SSE2 HAVE_SSE3)
        if(NOT MSVC)
            set_source_files_properties(
                "${_aften_dir}/sse_window.c"
                "${_aften_dir}/sse_mdct.c"
                "${_aften_dir}/sse3_mdct.c"
                "${_aften_dir}/sse_exponent.c"
                PROPERTIES COMPILE_OPTIONS "-msse2")
        set_source_files_properties(
            "${_aften_dir}/sse3_mdct.c"
            PROPERTIES COMPILE_OPTIONS "-msse2;-msse3")
        endif()
    endif()
endif()


# --- x86 AVX/FMA detection (extends the SSE2 block above) -----------------
if(_aften_have_sse2)
    include(CheckCSourceCompiles)
    if(MSVC)
        # MSVC: /arch:AVX on avx_window.c only. Baseline stays x86-64.
        target_compile_definitions(aften PRIVATE HAVE_AVX)
        set_source_files_properties(
            "${_aften_dir}/avx_window.c"
            PROPERTIES COMPILE_OPTIONS "/arch:AVX")
    else()
        set(CMAKE_REQUIRED_FLAGS "-mavx")
        check_c_source_compiles("
            #include <immintrin.h>
            int main(void){__m256 x=_mm256_setzero_ps();(void)x;return 0;}
        " _aften_have_avx)
        unset(CMAKE_REQUIRED_FLAGS)
        if(_aften_have_avx)
            target_compile_definitions(aften PRIVATE HAVE_AVX)
            set_source_files_properties(
                "${_aften_dir}/avx_window.c"
                PROPERTIES COMPILE_OPTIONS "-mavx")
        endif()
    endif()
endif()

# --- LTO / optimizations (inherit from parent) -----------------------------
# Единое правило с родительским проектом: опция, а не тип сборки.
if(AC3SYNCER_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _aften_ipo_ok OUTPUT _aften_ipo_msg)
    if(_aften_ipo_ok)
        set_property(TARGET aften PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "libaften: LTO not supported (${_aften_ipo_msg})")
    endif()
endif()

set_property(TARGET aften PROPERTY POSITION_INDEPENDENT_CODE ON)

# --- Deterministic floating point ------------------------------------------
# The SSE2 MDCT post-rotation must match the scalar reference bit for
# bit. FMA contraction (implied by -march=x86-64-v3) would change the
# rounding of a*b+c*d in the scalar path only.
if(NOT MSVC)
    target_compile_options(aften PRIVATE -ffp-contract=off)
endif()

# pcm.c нормализует byte order через memcpy, после чего кернелы читают тот
# же буфер как int16/int32/float/double в зависимости от формата источника.
# Флаг снимает остаточные предположения strict aliasing в байтовом пути.
if(NOT MSVC)
# The typed reads live in pcm/convert.c (float*/double*/int32_t* over a
# buffer whose effective type was set by memcpy from uint32_t/uint64_t
# in pcm.c). a52enc.c (fmt_convert_from_*) and util.c (channel remap) read the
# same caller buffer through typed pointers, so they need the flag too: with -O3 + LTO the mismatch is a real aliasing
# hazard for f32/f64 sources.
set_source_files_properties(
"${_aften_dir}/pcm/pcm.c"
"${_aften_dir}/pcm/convert.c"
    "${_aften_dir}/a52enc.c"
    "${_aften_dir}/util.c"
    PROPERTIES COMPILE_OPTIONS "-fno-strict-aliasing")
endif()

# --- Third-party code: silence warnings ------------------------------------
if(MSVC)
    target_compile_options(aften PRIVATE /W0 /utf-8)
else()
    target_compile_options(aften PRIVATE -w)
endif()

# --- Source-list completeness ----------------------------------------------
# Not part of the aften library: include-only TU and the
# standalone af10 front-end (it carries main()).
set(_aften_not_in_library
    "${_aften_dir}/exponent_common.c"
    "${_aften_dir}/af10.c")
foreach(_src IN LISTS _aften_sources)
if(NOT EXISTS "${_src}")
message(FATAL_ERROR "libaften: source not found: ${_src}")
endif()
endforeach()
file(GLOB _aften_on_disk "${_aften_dir}/*.c" "${_aften_dir}/pcm/*.c")
foreach(_src IN LISTS _aften_on_disk)
    if(_src IN_LIST _aften_not_in_library)
        continue()
    endif()
    if(NOT _src IN_LIST _aften_sources)
        message(FATAL_ERROR "libaften: source not in target: ${_src}")
    endif()
endforeach()