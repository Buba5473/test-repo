cmake_minimum_required(VERSION 3.20)

project(AC3Syncer
    VERSION 2.1.1
    DESCRIPTION "Fast AC3 framerate converter without re-encoding"
    LANGUAGES C CXX
)

if(WIN32)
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

# ---------------------------------------------------------------------------
# Цель
# ---------------------------------------------------------------------------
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
)

# ---------------------------------------------------------------------
# Win32 VERSIONINFO-ресурс (см. выше enable_language(RC))
# ---------------------------------------------------------------------
if(WIN32)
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
install(TARGETS AC3Syncer
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# ---------------------------------------------------------------------------
# libaften — статическая сборка AC-3 энкодера (LGPL-2.1-or-later).
# Используется только для динамической генерации тихих фреймов
# в режиме --repair (см. src/silence.cpp).
# ---------------------------------------------------------------------------
add_subdirectory(third_party/libaften EXCLUDE_FROM_ALL)
target_link_libraries(AC3Syncer PRIVATE aften)

# ---------------------------------------------------------------------------
# MinGW-w64: std::print/std::println (C++23) требуют libstdc++exp.a
# (__open_terminal, __write_to_terminal). Без неё линковка падает
# с undefined reference. См. GCC bug libstdc++/123183.
# ---------------------------------------------------------------------------
if(MINGW)
    target_link_libraries(AC3Syncer PRIVATE stdc++exp)
    # wmain() требует -municode для корректного startup-кода
    # в MinGW. MSVC понимает wmain напрямую и флаг не нужен.
    target_link_options(AC3Syncer PRIVATE -municode)
endif()

# Static GCC runtime (libgcc/libstdc++).
# Без -static-libgcc libgcc_s_seh-1.dll остаётся динамической;
# build_ucrt64.sh проверяет это через ntldd и выдаёт WARN.
if(MINGW)
    target_link_options(AC3Syncer PRIVATE
        -static-libgcc
        -static-libstdc++)
endif()

# LTO warning suppression (link time).
# libaften: GCC 16 под LTO поднимает ложный
# -Wstringop-overflow в compute_exponent_strategy() на этапе
# линковки. target_compile_options в libaften/CMakeLists.txt
# покрывают только compile-фазу, не LTO codegen.
if(MINGW AND AC3SYNCER_ENABLE_LTO)
    target_link_options(AC3Syncer PRIVATE
        -Wno-stringop-overflow
        -Wno-array-bounds)
endif()

# ---------------------------------------------------------------------------
# MinGW-w64: статически втянуть winpthread.a. Обычный
# -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic в CMake не работает:
# -Bdynamic сбрасывает режим для libgcc/libstdc++, которые
# тянут libwinpthread динамически. --whole-archive решает проблему,
# не затрагивая системные Windows-библиотеки.
# ---------------------------------------------------------------------------
if(MINGW)
    target_link_options(AC3Syncer PRIVATE
        -Wl,-Bstatic,--whole-archive
        -lwinpthread
        -Wl,--no-whole-archive,-Bdynamic)
endif()

