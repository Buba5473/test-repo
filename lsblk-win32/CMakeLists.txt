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
  "getopt_long:getopt.h:HAVE_GETOPT_LONG")

set(CFG "#pragma once\n/* Сгенерировано CMake: пробы тулчейна UCRT64 */\n")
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
  $<$<CONFIG:Release>:-O3> -march=${CPU_ARCH} -mtune=generic $<$<CONFIG:Release>:${UL_LTO_FLAG}>
  -ffunction-sections -fdata-sections -fno-ident -fmerge-all-constants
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
find_library(PCRE2_POSIX NAMES libpcre2-posix.a pcre2-posix REQUIRED)
find_library(PCRE2_8     NAMES libpcre2-8.a     pcre2-8     REQUIRED)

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
target_link_libraries(lsblk PRIVATE kernel32 cfgmgr32 advapi32)

# статический рантайм + удаление символов + требования Windows 10 + ASLR/NX
target_link_options(lsblk PRIVATE
  -static -static-libgcc $<$<CONFIG:Release>:${UL_LTO_FLAG}> $<$<CONFIG:Release>:-O3>
  -Wl,--gc-sections -Wl,--build-id=none $<$<C_COMPILER_ID:GNU>:-Wl,--disable-runtime-pseudo-reloc>
  -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va
  -Wl,--major-os-version,10 -Wl,--minor-os-version,0
  -Wl,--major-subsystem-version,10 -Wl,--minor-subsystem-version,0)

install(TARGETS lsblk RUNTIME DESTINATION bin)
