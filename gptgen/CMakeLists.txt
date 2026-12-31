cmake_minimum_required(VERSION 3.25)
project(gptgen VERSION 1.3.8 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

# MinGW: the project invariant is "no non-native DLLs". A dynamic build
# resolves libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll from
# whichever directory wins on PATH - observed loading an unrelated toolchain's
# copies from C:\Utils. Static is therefore the default here; pass
# -DBUILD_STATIC=OFF (or build-msys2.sh --no-static) for runtime diagnostics.
if(MINGW)
  set(GPTGEN_STATIC_DEFAULT ON)
else()
  set(GPTGEN_STATIC_DEFAULT OFF)
endif()
option(BUILD_STATIC "Build a fully static executable" ${GPTGEN_STATIC_DEFAULT})
option(USE_ASAN "Enable Address Sanitizer" OFF)
option(USE_UBSAN "Enable Undefined Behavior Sanitizer" OFF)
option(GPTGEN_WERROR "Treat warnings as errors in every configuration (CI)" OFF)
option(GPTGEN_NATIVE_IO "Windows: WinAPI instead of CRT for tty detection and flushing" OFF)
if(GPTGEN_WERROR)
    if(MSVC)
        add_compile_options(/WX)
    else()
        add_compile_options(-Werror)
    endif()
endif()
if(BUILD_STATIC AND USE_ASAN)
    message(FATAL_ERROR "BUILD_STATIC cannot be combined with USE_ASAN. On MinGW BUILD_STATIC defaults to ON: pass -DBUILD_STATIC=OFF explicitly.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# C++23 library floor: std::print, std::expected, std::byteswap.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "gptgen 1.3.8 needs GCC >= 14 (found ${CMAKE_CXX_COMPILER_VERSION}).")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 18)
    message(FATAL_ERROR "gptgen 1.3.8 needs Clang >= 18 with libc++ 18.")
elseif(MSVC AND MSVC_VERSION LESS 1940)
    message(FATAL_ERROR "gptgen 1.3.8 needs MSVC >= 19.40 (Visual Studio 17.10).")
endif()

# Probe the standard library, not just the compiler version: Clang 18 with an
# older libstdc++ passes the version floor but lacks <print>/<expected>.
# Stage 1 is compile-only (STATIC_LIBRARY try-compile): headers + constexpr.
# Stage 2 links; on some libstdc++ builds std::print/std::format symbols live
# in libstdc++exp, so that library is linked when the plain link probe fails.
include(CheckCXXSourceCompiles)
if(NOT CMAKE_CXX23_STANDARD_COMPILE_OPTION AND NOT MSVC)
    set(CMAKE_CXX23_STANDARD_COMPILE_OPTION "-std=c++23")   # defensive: an empty flag would make the probe dishonest
endif()
set(GPTGEN_CXX23_PROBE "
#include <bit>
#include <expected>
#include <print>
int main() {
  std::expected<int, int> e{1};
  std::print(\"{}\", std::byteswap<unsigned int>(1u) + static_cast<unsigned int>(e.value()));
  return 0;
}")
set(CMAKE_REQUIRED_FLAGS "${CMAKE_CXX23_STANDARD_COMPILE_OPTION}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
check_cxx_source_compiles("${GPTGEN_CXX23_PROBE}" GPTGEN_HAVE_CXX23_HEADERS)
unset(CMAKE_TRY_COMPILE_TARGET_TYPE)
if(NOT GPTGEN_HAVE_CXX23_HEADERS)
message(FATAL_ERROR "The C++23 standard library is incomplete: <print>, <expected> and std::byteswap are required (Clang needs libc++ 18).")
endif()
check_cxx_source_compiles("${GPTGEN_CXX23_PROBE}" GPTGEN_CXX23_LINKS)
set(GPTGEN_CXX23_EXTRA_LIBS "")
if(NOT GPTGEN_CXX23_LINKS)
set(CMAKE_REQUIRED_LIBRARIES "stdc++exp")
check_cxx_source_compiles("${GPTGEN_CXX23_PROBE}" GPTGEN_CXX23_LINKS_WITH_EXP)
unset(CMAKE_REQUIRED_LIBRARIES)
if(GPTGEN_CXX23_LINKS_WITH_EXP)
set(GPTGEN_CXX23_EXTRA_LIBS "stdc++exp")
else()
message(FATAL_ERROR "The C++23 library probe fails to link even with libstdc++exp; inspect CMakeFiles/CMakeError.log.")
endif()
endif()
unset(CMAKE_REQUIRED_FLAGS)

if(NOT WIN32)
    add_compile_definitions(_FILE_OFFSET_BITS=64)
endif()
    if(WIN32)
      # gptgen_core.hpp includes windows.h: without NOMINMAX its min/max macros
      # break every std::min call site, and the WinAPI needs the wide entry points.
      add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE
                        _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000000)
      if(GPTGEN_NATIVE_IO)
        add_compile_definitions(GPTGEN_NATIVE_IO)
      endif()
    endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "^(Apple)?Clang$" OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wall -Wextra -Wpedantic)
    # One generator expression per flag: independent of how the toolchain
    # expands list-valued expressions.
    add_compile_options("$<$<CONFIG:Debug>:-Werror>"
                        "$<$<CONFIG:Debug>:-O0>" "$<$<CONFIG:Debug>:-ggdb>"
                        "$<$<CONFIG:Debug>:-DDEBUG>")
    add_compile_options("$<$<CONFIG:MinSizeRel>:-Os>")
    add_compile_options("$<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-fstack-protector-strong>"
    "$<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-U_FORTIFY_SOURCE>"
    "$<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-D_FORTIFY_SOURCE=2>")
    add_compile_options("$<$<CONFIG:RelWithDebInfo>:-ggdb>")
endif()
# Full RELRO and a position-independent executable: the tool runs as root
# against raw media, so the cheap load-time hardening is worth having. Static
# builds keep their own link model.
if(NOT WIN32 AND NOT APPLE AND NOT BUILD_STATIC
   AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
  add_compile_options(-fPIE)
  add_link_options(-pie -Wl,-z,relro,-z,now)
endif()
if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_compile_options(/W4 /permissive- /Zc:__cplusplus)
add_compile_options(/utf-8)
    add_compile_options(/guard:cf)
    add_link_options(/guard:cf)
    add_compile_options("$<$<CONFIG:Debug>:/WX>")
endif()

if(USE_ASAN)
    if(MSVC)
        add_compile_options(/fsanitize=address)
        add_link_options(/fsanitize=address)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer -fno-sanitize-recover=all)
        add_link_options(-fsanitize=address)
    endif()
endif()

if(USE_UBSAN AND NOT MSVC)
add_compile_options(-fsanitize=undefined -fno-sanitize-recover=all)
add_link_options(-fsanitize=undefined)
endif()
if(BUILD_STATIC)
    if(MSVC)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    elseif(APPLE)
        message(WARNING "Fully static builds are not supported on macOS; ignoring -static.")
    else()
        add_link_options("-static")
    endif()
endif()

add_library(gptgen_core STATIC "gptgen_core.cpp")
target_include_directories(gptgen_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(gptgen_core PUBLIC ${GPTGEN_CXX23_EXTRA_LIBS})
target_compile_definitions(gptgen_core PUBLIC GPTGEN_VERSION="${PROJECT_VERSION}")
add_executable(gptgen "gptgen.cpp")
target_link_libraries(gptgen PRIVATE gptgen_core)
option(GPTGEN_FUZZ "Build the libFuzzer target for the on-disk parsers (Clang only)" OFF)
if(GPTGEN_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "GPTGEN_FUZZ needs Clang: -fsanitize=fuzzer is not available elsewhere.")
  endif()
  add_executable(fuzz_parsers "fuzz_parsers.cpp")
  target_link_libraries(fuzz_parsers PRIVATE gptgen_core)
  target_compile_options(fuzz_parsers PRIVATE -fsanitize=fuzzer,address -fno-omit-frame-pointer)
  target_link_options(fuzz_parsers PRIVATE -fsanitize=fuzzer,address)
endif()
if(WIN32)
    target_link_libraries(gptgen_core PUBLIC bcrypt shell32)
endif()
# The same gate build-msys2.sh runs, so a plain 'cmake --build' cannot ship a
# binary that loads a foreign runtime. One policy, one implementation.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(WIN32 AND NOT USE_ASAN AND NOT Python3_Interpreter_FOUND)
    message(WARNING "PE-import gate skipped: python3 not found; the native-DLL policy is not enforced for this build")
endif()
if(WIN32 AND NOT USE_ASAN)
  if(Python3_Interpreter_FOUND)
    set(_gate_args "")
    if(NOT BUILD_STATIC)
        set(_gate_args "--allow-dynamic")
    endif()
    add_custom_command(TARGET gptgen POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/helpers/check_imports.py
        $<TARGET_FILE:gptgen> ${_gate_args}
        COMMENT "Checking PE imports for non-native runtime DLLs" VERBATIM)
  endif()
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(unit_tests "unit_tests.cpp")
    target_link_libraries(unit_tests PRIVATE gptgen_core)
    if(MSVC)
        target_compile_options(unit_tests PRIVATE /UNDEBUG)
    else()
        target_compile_options(unit_tests PRIVATE -UNDEBUG)
    endif()
    add_test(NAME unit_tests COMMAND unit_tests)
    set_tests_properties(unit_tests PROPERTIES TIMEOUT 120)
    if(Python3_Interpreter_FOUND)
      add_test(NAME consistency
               COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/helpers/check_consistency.py
                       --root ${CMAKE_CURRENT_SOURCE_DIR})
      set_tests_properties(consistency PROPERTIES TIMEOUT 60)
    endif()
    if(NOT WIN32)
        add_test(NAME integration_tests
            COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test.sh $<TARGET_FILE:gptgen> ${PROJECT_VERSION}
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(integration_tests PROPERTIES TIMEOUT 600)
    endif()
endif()

if(WIN32)
    install(TARGETS gptgen DESTINATION bin)
else()
    install(TARGETS gptgen DESTINATION sbin)
endif()
