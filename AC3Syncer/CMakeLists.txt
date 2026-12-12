cmake_minimum_required(VERSION 3.20)

project(AC3Syncer
    VERSION 2.1.1
    DESCRIPTION "Fast AC3 framerate converter without re-encoding"
    LANGUAGES C
)

# C++ front-end is optional: af10-only builds need no C++ compiler.
option(AC3SYNCER_BUILD_MAIN "Build the C++ AC3Syncer front-end (OFF = af10-only)" ON)

# Install dirs must exist even when the C++ front-end is disabled:
# af10 installs into CMAKE_INSTALL_BINDIR.
include(GNUInstallDirs)

# ---------------------------------------------------------------------------
# Win32 VERSIONINFO: MSVC (rc.exe) always; MinGW (windres) when ar can drop
# the resource member from libwinpthread.a (see winpthread_nores below).
#
# На MinGW ресурс ДОБАВЛЯЕТСЯ, когда доступны ar и libwinpthread.a:
# цель winpthread_nores удаляет version.o из копии архива (ar d), иначе
# два ресурса type=VERSION/name=1/lang=409 дают ".rsrc merge failure:
# duplicate leaf". Если ar/архив недоступны — whole-archive без ресурса:
# статическая линковка приоритетнее метаданных в свойствах файла.
# ---------------------------------------------------------------------------
if(WIN32 AND NOT MINGW AND AC3SYNCER_BUILD_MAIN)
enable_language(RC)
endif()


# ---------------------------------------------------------------------------
# Стандарт языка
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# Тип сборки по умолчанию
# ---------------------------------------------------------------------------
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Опции
# ---------------------------------------------------------------------------
option(AC3SYNCER_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
option(AC3SYNCER_ENABLE_LTO        "Enable link-time optimization" ON)
# libaften FLOAT precision. PUBLIC: FLOAT changes the layout of
# every libaften struct, so consumers must see the same setting.
# SIMD kernels are float-only and compile to empty TUs here.
option(AC3SYNCER_DOUBLE            "libaften: double-precision FLOAT" OFF)
# Standalone encoder front-end for the bundled libaften fork.
option(AC3SYNCER_BUILD_AF10       "Build af10: standalone libaften encoder" OFF)

# ---------------------------------------------------------------------------
# Цель
# ---------------------------------------------------------------------------
if(AC3SYNCER_BUILD_MAIN)
add_executable(AC3Syncer
    src/main.cpp
    src/ac3.cpp
    src/cli.cpp
    src/converter.cpp
    src/crc.cpp
    src/silence.cpp
    src/i18n.cpp
    src/utf8.cpp
    src/encode.cpp
    src/selftest.cpp
)

# ---------------------------------------------------------------------
# Win32 VERSIONINFO-ресурс (см. выше enable_language(RC))
# ---------------------------------------------------------------------
if(WIN32 AND NOT MINGW)
configure_file(
${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in
${CMAKE_CURRENT_BINARY_DIR}/version.rc
@ONLY
)
target_sources(AC3Syncer PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
endif()


target_include_directories(AC3Syncer
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# ---------------------------------------------------------------------------
# Предупреждения компилятора
# ---------------------------------------------------------------------------
if (MSVC)
    target_compile_options(AC3Syncer PRIVATE
        /W4
        /permissive-
        /utf-8
        /Zc:__cplusplus
    )
    if (AC3SYNCER_WARNINGS_AS_ERRORS)
        target_compile_options(AC3Syncer PRIVATE /WX)
    endif()
else()
    target_compile_options(AC3Syncer PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wsign-conversion
        -Wshadow
        -Wold-style-cast
        -Wcast-qual
        -Wcast-align
        -Wnon-virtual-dtor
        -Woverloaded-virtual
        -Wdouble-promotion
        -Wformat=2
        -Wundef
        -Wnull-dereference
    )
    if (AC3SYNCER_WARNINGS_AS_ERRORS)
        target_compile_options(AC3Syncer PRIVATE -Werror)
    endif()
endif()

# ---------------------------------------------------------------------------
# LTO
# ---------------------------------------------------------------------------
if (AC3SYNCER_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_msg)
    if (_ipo_ok)
        set_property(TARGET AC3Syncer PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    else()
        message(STATUS "LTO not supported: ${_ipo_msg}")
    endif()
endif()

# ---------------------------------------------------------------------------
# Версия проекта, доступная из C++ через AC3SYNCER_VERSION
# ---------------------------------------------------------------------------
target_compile_definitions(AC3Syncer PRIVATE
    AC3SYNCER_VERSION="${PROJECT_VERSION}"
)

# ---------------------------------------------------------------------------
# Установка
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
# CommandLineToArgvW (UTF-16 argv на Windows) живёт в shell32.
if(WIN32)
    target_link_libraries(AC3Syncer PRIVATE shell32)
    # Single source for the Win32 target version (SRWLOCK needs
    # >= 0x0600); build_ucrt64.sh no longer sets it separately.
    target_compile_definitions(AC3Syncer PRIVATE
        _WIN32_WINNT=0x0A00 WINVER=0x0A00)
endif()

install(TARGETS AC3Syncer
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES LICENSE README.md NOTICE DESTINATION ${CMAKE_INSTALL_DOCDIR})

# ---------------------------------------------------------------------------
# Tests. --selftest is a regression suite: channel remap in every sample
# format, silence templates + CRC, 44.1 kHz alternation, VBR framing,
# band filters, threaded priming/flush, PCM seek/position, A/52 tables.
# ---------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    add_test(NAME selftest COMMAND AC3Syncer --selftest)
    add_test(NAME help     COMMAND AC3Syncer --help)
    add_test(NAME version  COMMAND AC3Syncer --version)
    add_test(NAME cli_missing_from COMMAND AC3Syncer --lang en in.ac3 out.ac3)
set_tests_properties(cli_missing_from PROPERTIES
  PASS_REGULAR_EXPRESSION "required")
    add_test(NAME cli_conflict COMMAND AC3Syncer --lang en --info --encode a b)
set_tests_properties(cli_conflict PROPERTIES
  PASS_REGULAR_EXPRESSION "cannot be combined")

# Гранулярные прогоны: падение одного кейса изолируется, CI параллелится.
foreach(_case threaded convert CRC CLI filter encode)
  add_test(NAME selftest_${_case} COMMAND AC3Syncer --selftest=${_case})
endforeach()
# Коды возврата — часть контракта CLI; PASS_REGULAR_EXPRESSION их не проверяет.
add_test(NAME cli_exit_missing_from COMMAND ${CMAKE_COMMAND}
  -DEXE=$<TARGET_FILE:AC3Syncer> -DEXPECT=2 "-DARGS=--lang;en;in.ac3;out.ac3"
  -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/expect_exit.cmake)
add_test(NAME cli_exit_version COMMAND ${CMAKE_COMMAND}
  -DEXE=$<TARGET_FILE:AC3Syncer> -DEXPECT=0 "-DARGS=--version"
-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/expect_exit.cmake)
# Runtime error (missing input) must return 1, not 2.
add_test(NAME cli_exit_runtime COMMAND ${CMAKE_COMMAND}
-DEXE=$<TARGET_FILE:AC3Syncer> -DEXPECT=1 "-DARGS=--info;__no_such_file__.ac3"
-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/expect_exit.cmake)
endif()
endif()   # AC3SYNCER_BUILD_MAIN

# ---------------------------------------------------------------------------
# libaften — статическая сборка AC-3 энкодера (LGPL-2.1-or-later).
# Используется только для динамической генерации тихих фреймов
# в режиме --repair (см. src/silence.cpp).
# ---------------------------------------------------------------------------
add_subdirectory(third_party/libaften EXCLUDE_FROM_ALL)
if(AC3SYNCER_BUILD_MAIN)
    target_link_libraries(AC3Syncer PRIVATE aften)
endif()
# AFTEN_STATIC comes from the aften target (PUBLIC).

# ---------------------------------------------------------------------------
# MinGW-w64: std::print/std::println (C++23) требуют libstdc++exp.a
# (__open_terminal, __write_to_terminal). Без неё линковка падает
# с undefined reference. См. GCC bug libstdc++/123183.
# ---------------------------------------------------------------------------
if(MINGW AND AC3SYNCER_BUILD_MAIN)
target_link_libraries(AC3Syncer PRIVATE stdc++exp)
endif()

# Static GCC runtime (libgcc/libstdc++).
# Без -static-libgcc libgcc_s_seh-1.dll остаётся динамической;
# build_ucrt64.sh проверяет это через ntldd и выдаёт WARN.
if(MINGW AND AC3SYNCER_BUILD_MAIN)
target_link_options(AC3Syncer PRIVATE
-static-libgcc
-static-libstdc++)
endif()

# Подавление ложных LTO-диагностик libaften на этапе линковки:
# target_compile_options покрывает только compile-фазу.
if(MINGW AND AC3SYNCER_ENABLE_LTO AND AC3SYNCER_BUILD_MAIN)
target_link_options(AC3Syncer PRIVATE
        -Wno-stringop-overflow
        -Wno-array-bounds)
endif()

# ---------------------------------------------------------------------------
# MinGW-w64: статически втянуть winpthread.a.
#
# --whole-archive обязателен: он включает ВСЕ члены архива независимо от
# позиции в строке линковки. Без него -lwinpthread (из target_link_options,
# то есть ДО объектов) не выбирает ни одного члена, pthread-символы
# появляются позже из libstdc++.a и закрываются динамическим -lwinpthread
# из spec-а GCC → exe импортирует libwinpthread-1.dll.
# Режим -Bstatic/-Bdynamic не влияет на libgcc/libstdc++ и системные DLL.
# ---------------------------------------------------------------------------
if(MINGW)
  execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=libwinpthread.a
                  OUTPUT_VARIABLE _wp_src OUTPUT_STRIP_TRAILING_WHITESPACE)
  find_program(_wp_ar NAMES ar)
  if(_wp_src AND _wp_ar AND EXISTS "${_wp_src}")
    set(_wp_dst "${CMAKE_CURRENT_BINARY_DIR}/libwinpthread_nores.a")
    # Section-stripping an archive member is NOT usable here: the
# resource-only member (version.o) becomes something ld rejects as
# "not an object". Delete the member instead - it carries no code,
# only RT_VERSION.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/strip_winpthread.cmake" [=[
if(NOT DEFINED AR OR NOT DEFINED ARCHIVE)
  message(FATAL_ERROR "strip_winpthread: AR/ARCHIVE required")
endif()
execute_process(COMMAND "${AR}" t "${ARCHIVE}"
                OUTPUT_VARIABLE _m RESULT_VARIABLE _rc
                OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "strip_winpthread: ar t failed (${_rc})")
endif()
string(REPLACE "\r" "" _m "${_m}")
string(REPLACE "\n" ";" _m "${_m}")
foreach(_e IN LISTS _m)
  if(_e MATCHES "version\\.o$" OR _e MATCHES "\\.res\\.o$")
    execute_process(COMMAND "${AR}" d "${ARCHIVE}" "${_e}" RESULT_VARIABLE _d)
    if(NOT _d EQUAL 0)
      message(FATAL_ERROR "strip_winpthread: ar d ${_e} failed (${_d})")
    endif()
    message(STATUS "strip_winpthread: removed ${_e}")
  endif()
endforeach()
execute_process(COMMAND "${AR}" s "${ARCHIVE}" RESULT_VARIABLE _s)
if(NOT _s EQUAL 0)
  message(FATAL_ERROR "strip_winpthread: ar s failed (${_s})")
endif()
]=])
    add_custom_command(OUTPUT "${_wp_dst}"
      COMMAND ${CMAKE_COMMAND} -E copy "${_wp_src}" "${_wp_dst}"
      COMMAND ${CMAKE_COMMAND} "-DAR=${_wp_ar}" "-DARCHIVE=${_wp_dst}"
              -P "${CMAKE_CURRENT_BINARY_DIR}/strip_winpthread.cmake"
      DEPENDS "${_wp_src}"
      COMMENT "Removing winpthread resource member (VERSIONINFO)")
    add_custom_target(winpthread_nores DEPENDS "${_wp_dst}")
    if(AC3SYNCER_BUILD_MAIN)
    add_dependencies(AC3Syncer winpthread_nores)
endif()
    if(AC3SYNCER_BUILD_MAIN)
enable_language(RC)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in
${CMAKE_CURRENT_BINARY_DIR}/version.rc @ONLY)
target_sources(AC3Syncer PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
endif()
      else()
    message(STATUS "ar/libwinpthread.a unavailable: whole-archive without VERSIONINFO")
      endif()
endif()
# ---------------------------------------------------------------------------
# Static winpthread wiring, shared by every executable (one implementation).
# ---------------------------------------------------------------------------
function(ac3syncer_static_winpthread tgt)
    if(NOT MINGW)
        return()
    endif()
    if(TARGET winpthread_nores)
        add_dependencies(${tgt} winpthread_nores)
        target_link_options(${tgt} PRIVATE
            -Wl,-Bstatic,--whole-archive "${_wp_dst}" -Wl,--no-whole-archive,-Bdynamic)
    else()
        target_link_options(${tgt} PRIVATE
            -Wl,-Bstatic,--whole-archive -lwinpthread -Wl,--no-whole-archive,-Bdynamic)
    endif()
endfunction()
if(AC3SYNCER_BUILD_MAIN)
    ac3syncer_static_winpthread(AC3Syncer)
endif()

# ---------------------------------------------------------------------------
# af10 — standalone A/52 encoder front-end (C, links only aften).
# ---------------------------------------------------------------------------
if(AC3SYNCER_BUILD_AF10)
    add_executable(af10 third_party/libaften/af10.c)
    target_link_libraries(af10 PRIVATE aften)
    if(MSVC)
        target_compile_options(af10 PRIVATE /W4 /utf-8)
        if(AC3SYNCER_WARNINGS_AS_ERRORS)
            target_compile_options(af10 PRIVATE /WX)
        endif()
    else()
        target_compile_options(af10 PRIVATE -Wall -Wextra)
        if(AC3SYNCER_WARNINGS_AS_ERRORS)
            target_compile_options(af10 PRIVATE -Werror)
        endif()
    endif()
    if(MINGW)
        target_link_options(af10 PRIVATE -static-libgcc)
        if(AC3SYNCER_ENABLE_LTO)
            target_link_options(af10 PRIVATE
                -Wno-stringop-overflow -Wno-array-bounds)
        endif()
    endif()
    ac3syncer_static_winpthread(af10)
    install(TARGETS af10 RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(NOT AC3SYNCER_BUILD_MAIN AND NOT AC3SYNCER_BUILD_AF10)
    message(FATAL_ERROR "Nothing to build: enable AC3SYNCER_BUILD_MAIN and/or AC3SYNCER_BUILD_AF10")
endif()
