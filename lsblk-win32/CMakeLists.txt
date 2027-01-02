cmake_minimum_required(VERSION 3.24)
project(lsblk_win32 LANGUAGES C RC)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# LTO-флаг зависит от компилятора: GCC -> -flto=auto, Clang -> -flto=thin
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
  set(UL_LTO_FLAG "-flto=auto")
elseif(CMAKE_C_COMPILER_ID STREQUAL "Clang")
  set(UL_LTO_FLAG "-flto=thin")
else()
  set(UL_LTO_FLAG "")
endif()

set(UL_REF   "v2.42.4"     CACHE STRING "Тег/ветка util-linux")
set(CPU_ARCH "x86-64-v2"   CACHE STRING "-march: generic|x86-64-v2|x86-64-v3|native")
set(_ul_archs generic x86-64 x86-64-v2 x86-64-v3 x86-64-v4 native)
if(NOT CPU_ARCH IN_LIST _ul_archs)
  message(FATAL_ERROR "CPU_ARCH must be one of: ${_ul_archs}")
endif()
# generic = baseline x86-64 (no -march); v2+ (default) needs SSE4.2/POPCNT CPU.
option(WITH_WMI "Опрос Storage Spaces через WMI (ROOT\\Microsoft\\Windows\\Storage)" ON)

# ---- Опциональная debug-сборка ----
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(_trace_default ON)
else()
  set(_trace_default OFF)
endif()
option(WITH_TRACE "Нативная трассировка TR() (env LSBLK_DEBUG)" ${_trace_default})
option(WITH_UBSAN "UBSan для нашего кода (если тулчейн линкует runtime)" OFF)
option(WITH_ASAN "AddressSanitizer (только Clang/CLANG64)" OFF)

if(NOT WIN32 OR NOT MINGW)
  message(FATAL_ERROR "Проект собирается только в MSYS2 UCRT64 / MinGW-w64")
endif()

include(FetchContent)
include(CheckSymbolExists)

# Кэш исходников переживает очистку build-каталога (чистая пересборка офлайн).
set(UL_CACHE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps-cache" CACHE PATH
    "Persistent FetchContent cache (survives build dir wipe)")
set(FETCHCONTENT_BASE_DIR "${UL_CACHE_DIR}")

find_package(Git REQUIRED)
find_program(BISON_EXE NAMES bison REQUIRED)
find_program(FLEX_EXE  NAMES flex  REQUIRED)

# ---------- 1. Исходники upstream ----------
FetchContent_Declare(util_linux
  GIT_REPOSITORY https://github.com/util-linux/util-linux.git
  GIT_TAG        "${UL_REF}"
  GIT_SHALLOW    TRUE
  GIT_PROGRESS   TRUE
  UPDATE_DISCONNECTED TRUE)
FetchContent_MakeAvailable(util_linux)

set(UL  "${util_linux_SOURCE_DIR}")
set(GEN "${CMAKE_BINARY_DIR}/gen")
file(MAKE_DIRECTORY "${GEN}")

# libsmartcols переезжает между релизами — ищем каталог, а не хардкодим путь
if(EXISTS "${UL}/libsmartcols/src/smartcolsP.h")
  set(SC "${UL}/libsmartcols/src")
else()
  message(FATAL_ERROR "В ${UL_REF} не найден libsmartcols/src")
endif()

# ---------- 2. Генерация парсера фильтров (bison/flex) ----------
add_custom_command(
  OUTPUT "${GEN}/filter-parser.c" "${GEN}/filter-parser.h"
  COMMAND "${BISON_EXE}" -o "${GEN}/filter-parser.c"
          "--defines=${GEN}/filter-parser.h" "${SC}/filter-parser.y"
  DEPENDS "${SC}/filter-parser.y" VERBATIM)
add_custom_command(
  OUTPUT "${GEN}/filter-scanner.c" "${GEN}/filter-scanner.h"
  COMMAND "${FLEX_EXE}" "--header-file=${GEN}/filter-scanner.h"
          "--outfile=${GEN}/filter-scanner.c" "${SC}/filter-scanner.l"
  DEPENDS "${SC}/filter-scanner.l" VERBATIM)

# ---------- 3. Мини-configure: реальные пробы вместо угадывания ----------
set(SYM_CHECKS
  "strndup:string.h:HAVE_STRNDUP"        "strnlen:string.h:HAVE_STRNLEN"
  "mempcpy:string.h:HAVE_MEMPCPY"        "reallocarray:stdlib.h:HAVE_REALLOCARRAY"
  "asprintf:stdio.h:HAVE_ASPRINTF"       "vasprintf:stdio.h:HAVE_VASPRINTF"
  "strtok_r:string.h:HAVE_STRTOK_R"      "wcwidth:wchar.h:HAVE_WCWIDTH"
  "strptime:time.h:HAVE_STRPTIME"        "timegm:time.h:HAVE_TIMEGM"
  "localtime_r:time.h:HAVE_LOCALTIME_R"  "usleep:unistd.h:HAVE_USLEEP"
  "getopt_long:getopt.h:HAVE_GETOPT_LONG"
    "fmemopen:stdio.h:HAVE_FMEMOPEN")

set(CFG "#pragma once\n/* Сгенерировано CMake: пробы тулчейна UCRT64 */\n")
set(CMAKE_REQUIRED_DEFINITIONS
  -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
  -D__USE_MINGW_ANSI_STDIO=0 -DPCRE2_STATIC)
set(CMAKE_REQUIRED_FLAGS "-std=gnu11")
foreach(e IN LISTS SYM_CHECKS)
  string(REPLACE ":" ";" t "${e}")
  list(GET t 0 fn) 
  list(GET t 1 hd)
  list(GET t 2 var)
  check_symbol_exists("${fn}" "${hd}" ${var})
  if(${var})
    string(APPEND CFG "#define ${var} 1\n")
  endif()
endforeach()
unset(CMAKE_REQUIRED_DEFINITIONS)
unset(CMAKE_REQUIRED_FLAGS)
# E: SDK/MinGW drift guard for the real discard-limits path
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_DEFINITIONS -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A000000)
check_c_source_compiles("
#include <windows.h>
#include <winioctl.h>
#include <ntddstor.h>
int main(void) {
  STORAGE_LB_PROVISIONING_DESCRIPTOR d;
  d.MaxUnmapLbaCount = 0;
  return (int) d.MaxUnmapLbaCount;
}" HAVE_LB_PROVISIONING)
unset(CMAKE_REQUIRED_DEFINITIONS)

string(APPEND CFG "
#define PACKAGE            \"util-linux\"
#define PACKAGE_NAME       \"util-linux\"
#define PACKAGE_VERSION    \"${UL_REF}\"
#define PACKAGE_STRING     \"util-linux ${UL_REF}\"
#define VERSION            \"${UL_REF}\"
#define LIBSMARTCOLS_VERSION \"${UL_REF}\"
#define HAVE_LOCALE_H 1
#define HAVE_WIDECHAR 1
#define HAVE_ERR_H 1                 /* наш compat/include/err.h */
#define HAVE_PROGRAM_INVOCATION_SHORT_NAME 1
#define HAVE_UNISTD_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_GETOPT_H 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_TLS 1
/* сознательно НЕ заданы: ENABLE_NLS, HAVE_LANGINFO_H, HAVE_SYS_IOCTL_H,
   HAVE_SYS_SYSMACROS_H, HAVE_STRNCHR — работают fallback-и upstream/наши */
")
file(WRITE "${GEN}/config.h" "${CFG}")

set(LIBSMARTCOLS_VERSION "${UL_REF}")
if(EXISTS "${SC}/libsmartcols.h.in")
  set(SCOLS_HIN "${SC}/libsmartcols.h.in")
elseif(EXISTS "${UL}/libsmartcols/libsmartcols.h.in")
  set(SCOLS_HIN "${UL}/libsmartcols/libsmartcols.h.in")
else()
  message(FATAL_ERROR "libsmartcols.h.in not found in ${SC} or ${UL}/libsmartcols (ref ${UL_REF})")
endif()
configure_file("${SCOLS_HIN}" "${GEN}/libsmartcols.h" @ONLY)

# ---------- 4. Общие флаги: глубокая оптимизация под amd64 ----------
add_library(ul_port INTERFACE)
target_include_directories(ul_port INTERFACE
  "${GEN}" "${CMAKE_CURRENT_SOURCE_DIR}/compat/include"
  "${UL}/include" "${SC}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(ul_port INTERFACE
  HAVE_CONFIG_H UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 PCRE2_STATIC __USE_MINGW_ANSI_STDIO=0)
target_compile_options(ul_port INTERFACE
  "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/ul_port.h"
  $<$<CONFIG:Release>:-O3> $<$<NOT:$<STREQUAL:${CPU_ARCH},generic>>:-march=${CPU_ARCH}> -mtune=generic $<$<CONFIG:Release>:${UL_LTO_FLAG}>
  -ffunction-sections -fdata-sections -fno-ident
  -fno-math-errno -fno-trapping-math $<$<CONFIG:Release>:-fomit-frame-pointer>
  "$<$<CONFIG:Debug>:-O0;-g3;-fno-omit-frame-pointer>"
  -fno-semantic-interposition)

# ---------- 5. Статический libsmartcols из upstream ----------
set(SCOLS_SOURCES
  "${SC}/iter.c" "${SC}/symbols.c" "${SC}/cell.c" "${SC}/column.c"
  "${SC}/line.c" "${SC}/table.c" "${SC}/print.c" "${SC}/print-api.c"
  "${SC}/version.c" "${SC}/calculate.c" "${SC}/grouping.c" "${SC}/walk.c"
  "${SC}/init.c" "${SC}/filter.c" "${SC}/filter-param.c" "${SC}/filter-expr.c"
  "${GEN}/filter-parser.c" "${GEN}/filter-scanner.c"
  # переносимая часть libcommon
  "${UL}/lib/buffer.c" "${UL}/lib/color-names.c" "${UL}/lib/debug.c"
  "${UL}/lib/encode.c" "${UL}/lib/jsonwrt.c" "${UL}/lib/mbsalign.c"
  "${UL}/lib/strutils.c" "${UL}/lib/c_strtod.c")

add_library(smartcols_static STATIC ${SCOLS_SOURCES})
target_link_libraries(smartcols_static PUBLIC ul_port)
# страховка от дрейфа upstream (GCC 14+ делает implicit-decl ошибкой)
target_compile_options(smartcols_static PRIVATE
  -w -Wno-implicit-function-declaration -Wno-int-conversion
  -Wno-incompatible-pointer-types)

# ---------- 6. Статический PCRE2 (POSIX regex) ----------
list(APPEND CMAKE_PREFIX_PATH "$ENV{MSYSTEM_PREFIX}")
# Portable PCRE2: prefer a CMake config package (vcpkg), fall back to
# find_library for the MSYS2 layout (which ships no PCRE2Config.cmake).
find_package(PCRE2 CONFIG QUIET)
if(NOT PCRE2_FOUND)
  find_package(unofficial-pcre2 CONFIG QUIET)
endif()
if(TARGET PCRE2::posix)
  set(PCRE2_POSIX PCRE2::posix)
  set(PCRE2_8 PCRE2::pcre2-8)
elseif(TARGET unofficial::pcre2::pcre2posix)
  set(PCRE2_POSIX unofficial::pcre2::pcre2posix)
  set(PCRE2_8 unofficial::pcre2::pcre2-8)
else()
  find_library(PCRE2_POSIX NAMES libpcre2-posix.a pcre2-posix pcre2-posix-static REQUIRED)
  find_library(PCRE2_8 NAMES libpcre2-8.a pcre2-8 pcre2-8-static REQUIRED)
endif()

# ---------- 7. Манифест и ресурс ----------
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/res/lsblk.manifest" LSBLK_MANIFEST)
file(WRITE "${GEN}/lsblk.rc" "1 24 \"${LSBLK_MANIFEST}\"\n")

# ---------- 8. Исполняемый файл ----------
add_executable(lsblk
  "${CMAKE_CURRENT_SOURCE_DIR}/compat/win32_port.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/w32_probe.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/w32_backend.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/lsblk.c"
  "${GEN}/lsblk.rc")
target_link_libraries(lsblk PRIVATE smartcols_static ul_port "${PCRE2_POSIX}" "${PCRE2_8}")
target_compile_options(lsblk PRIVATE -Wall -Wextra -Wno-unused-parameter -Wformat -Wformat-security)
target_compile_options(lsblk PRIVATE "$<$<CONFIG:Debug>:-fstack-protector-strong>")
if(HAVE_LB_PROVISIONING)
  target_compile_definitions(lsblk PRIVATE HAVE_LB_PROVISIONING=1)
endif()
if(WITH_TRACE)
  target_compile_definitions(lsblk PRIVATE UL_W32_TRACE=1)
endif()
if(WITH_UBSAN)
  if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "WITH_UBSAN поддерживается только с Clang (MSYS2 CLANG64).")
  endif()
  include(CheckCSourceCompiles)
  set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=undefined")
  check_c_source_compiles("int main(void){return 0;}" HAVE_UBSAN_RUNTIME)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  if(NOT HAVE_UBSAN_RUNTIME)
    message(FATAL_ERROR
      "WITH_UBSAN=ON, но тулчейн не линкует UBSan runtime. "
      "ASan для GCC/MinGW недоступен; UBSan зависит от сборки gcc.")
  endif()
  target_compile_options(lsblk PRIVATE -fsanitize=undefined -fno-sanitize-recover=all)
  target_link_options(lsblk PRIVATE -fsanitize=undefined)
endif()
if(WITH_ASAN)
  if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "WITH_ASAN поддерживается только с Clang (MSYS2 CLANG64).")
  endif()
  include(CheckCSourceCompiles)
  set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address" "-static")
  check_c_source_compiles("int main(void){return 0;}" HAVE_ASAN_RUNTIME)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  if(NOT HAVE_ASAN_RUNTIME)
    message(FATAL_ERROR
      "WITH_ASAN=ON, но тулчейн не линкует ASan runtime. "
      "Установите compiler-rt (pacman -S mingw-w64-clang-x86_64-compiler-rt).")
  endif()
  target_compile_options(lsblk PRIVATE -fsanitize=address -fno-omit-frame-pointer)
  target_link_options(lsblk PRIVATE -fsanitize=address)
endif()

if(WITH_WMI)
  target_compile_definitions(lsblk PRIVATE WITH_WMI=1)
  target_link_libraries(lsblk PRIVATE ole32 oleaut32 wbemuuid)
endif()
target_link_libraries(lsblk PRIVATE kernel32 cfgmgr32 advapi32 shell32)

# статический рантайм + удаление символов + требования Windows 10 + ASLR/NX
target_link_options(lsblk PRIVATE
  -static -static-libgcc $<$<CONFIG:Release>:${UL_LTO_FLAG}> $<$<CONFIG:Release>:-O3>
  -Wl,--gc-sections -Wl,--build-id=none $<$<C_COMPILER_ID:GNU>:-Wl,--disable-runtime-pseudo-reloc>
  -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va
  -Wl,--major-os-version,10 -Wl,--minor-os-version,0
  -Wl,--major-subsystem-version,10 -Wl,--minor-subsystem-version,0)

# ---------- 9. EXPERIMENTAL / API-EXT: optional upstream libblkid ----------
# OFF by default: src/w32_probe.c already covers the common Linux signatures.
# ON adds the full upstream detector set, but libblkid needs the POSIX shims in
# compat/blkid_port.h (scoped to libblkid TUs only) and may require further
# iteration. The default build is completely unaffected by this block.
option(WITH_BLKID "EXPERIMENTAL: upstream libblkid as a second probe stage" OFF)
if(WITH_BLKID)
  message(WARNING
    "WITH_BLKID=ON is experimental: libblkid is built through compat/blkid_port.h "
    "shims and may need additional work. Use OFF for the supported configuration.")
  if(NOT EXISTS "${UL}/libblkid/src/blkid.h.in")
    message(FATAL_ERROR "WITH_BLKID: libblkid/src/blkid.h.in not found in ${UL}")
  endif()
  set(BLKID_VERSION "${UL_REF}")
  set(BLKID_VERSION_MAJOR 2)
  set(BLKID_VERSION_MINOR 42)
  set(BLKID_VERSION_REV 4)
  configure_file("${UL}/libblkid/src/blkid.h.in" "${GEN}/blkid.h" @ONLY)

  set(BLKID_CORE
    "${UL}/libblkid/src/init.c"     "${UL}/libblkid/src/probe.c"
    "${UL}/libblkid/src/read.c"     "${UL}/libblkid/src/verify.c"
    "${UL}/libblkid/src/config.c"   "${UL}/libblkid/src/evaluate.c"
    "${UL}/libblkid/src/resolve.c"  "${UL}/libblkid/src/save.c"
    "${UL}/libblkid/src/devno.c"    "${UL}/libblkid/src/devname.c"
    "${UL}/libblkid/src/dev.c"      "${UL}/libblkid/src/cache.c"
    "${UL}/libblkid/src/getsize.c")
  foreach(f IN LISTS BLKID_CORE)
    if(NOT EXISTS "${f}")
      message(FATAL_ERROR "WITH_BLKID: missing ${f} (upstream layout changed)")
    endif()
  endforeach()

  # GLOB is acceptable here (and only here): the detector set legitimately
  # drifts between upstream releases and this path is experimental.
  file(GLOB BLKID_SUPER "${UL}/libblkid/src/superblocks/*.c")
  file(GLOB BLKID_PARTS "${UL}/libblkid/src/partitions/*.c")
  file(GLOB BLKID_TOPO  "${UL}/libblkid/src/topology/*.c")

  set(BLKID_COMMON "")
  foreach(n blkdev crc32 crc32c crc64 md5 sha1 sha256 randutils xxhash
            path strv match mangle idcache timeutils)
    if(EXISTS "${UL}/lib/${n}.c")
      list(APPEND BLKID_COMMON "${UL}/lib/${n}.c")
    endif()
  endforeach()

  add_library(blkid_static STATIC
    ${BLKID_CORE} ${BLKID_SUPER} ${BLKID_PARTS} ${BLKID_TOPO} ${BLKID_COMMON})
  target_link_libraries(blkid_static PUBLIC ul_port)
  target_include_directories(blkid_static PRIVATE "${UL}/libblkid/src")
  # The macro layer is applied ONLY to these TUs, never to lsblk/backend.
  target_compile_options(blkid_static PRIVATE
    "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/compat/blkid_port.h"
    -w -Wno-implicit-function-declaration -Wno-int-conversion
    -Wno-incompatible-pointer-types)

  target_sources(lsblk PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/compat/posix_blk_fd.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/w32_blkid.c")
  target_compile_definitions(lsblk PRIVATE WITH_BLKID=1)
  target_link_libraries(lsblk PRIVATE blkid_static)
endif()

install(TARGETS lsblk RUNTIME DESTINATION bin)
