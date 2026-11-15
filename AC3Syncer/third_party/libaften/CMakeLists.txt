# ---------------------------------------------------------------------------
# libaften — статическая сборка AC-3 энкодера (LGPL-2.1-or-later).
#
# Компилируется только encoder core, без SIMD и без потоков: они нужны для
# генерации «тихих» фреймов в --repair, где производительность не критична.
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

# --- Threading ------------------------------------------------------
if(WIN32)
    target_compile_definitions(aften PRIVATE HAVE_WINDOWS_THREADS)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(aften PUBLIC Threads::Threads)
    target_compile_definitions(aften PRIVATE HAVE_POSIX_THREADS)
    include(CheckSymbolExists)
    check_symbol_exists(get_nprocs "sys/sysinfo.h" _aften_have_get_nprocs)
    if(_aften_have_get_nprocs)
        target_compile_definitions(aften PRIVATE HAVE_GET_NPROCS)
    endif()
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
check_include_file(inttypes.h _aften_have_inttypes)
check_include_file(byteswap.h _aften_have_byteswap)
include(TestBigEndian)
test_big_endian(_aften_big_endian)

target_compile_definitions(aften PRIVATE MAX_NUM_THREADS=32)
if(_aften_have_inttypes)
    target_compile_definitions(aften PRIVATE HAVE_INTTYPES_H)
endif()
if(_aften_have_byteswap)
    target_compile_definitions(aften PRIVATE HAVE_BYTESWAP_H)
endif()
if(_aften_big_endian)
    target_compile_definitions(aften PRIVATE WORDS_BIGENDIAN)
endif()

# === AFTEN_SIMD_DETECTED ===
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
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _aften_ipo_ok OUTPUT _aften_ipo_msg)
    if(_aften_ipo_ok)
        set_property(TARGET aften PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "libaften: LTO not supported (${_aften_ipo_msg})")
    endif()
endif()

set_property(TARGET aften PROPERTY POSITION_INDEPENDENT_CODE ON)

# --- Third-party code: silence warnings ------------------------------------
if(MSVC)
    target_compile_options(aften PRIVATE /W0 /utf-8)
else()
    target_compile_options(aften PRIVATE -w)
endif()

# --- Sanity check ----------------------------------------------------------
foreach(_src IN LISTS _aften_sources)
    if(NOT EXISTS "${_src}")
        message(FATAL_ERROR "libaften: source not found: ${_src}")
    endif()
endforeach()

