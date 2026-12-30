# ============================================================================
#  cmake/BuildAsan.cmake — AddressSanitizer / UndefinedBehaviorSanitizer
#  via the TOOLCHAIN-PROVIDED runtimes. No LLVM checkout, no runtime build.
#  ---------------------------------------------------------------------------
#  При MP3PACKER_ENABLE_ASAN=ON / MP3PACKER_ENABLE_UBSAN=ON модуль:
#    * проверяет, что компилятор и его рантайм санитайзеров реально работают
#      (пробная программа компилируется, линкуется и запускается);
#    * добавляет -fsanitize=... к целям проекта.
#
#  Где живут рантаймы:
#    * Linux (GCC):   libasan / libubsan из пакета g++;
#    * Linux (Clang): встроенный compiler-rt из пакета clang;
#    * macOS (Clang): встроенный рантайм тулчейна;
#    * Windows MSYS2 CLANG64: пакет mingw-w64-clang-x86_64-compiler-rt
#      (динамический libclang_rt.asan_dynamic-x86_64.dll; модуль копирует
#      его рядом с исполняемыми файлами, чтобы ctest работал без PATH);
#    * Windows MSYS2 UCRT64 (GCC): санитайзеры не поддерживаются.
#
#  Совместимость: MP3PACKER_ASAN_LLVM_TAG и MP3PACKER_ASAN_REQUIRE_PINNED
#  больше не используются (сборка из исходников LLVM удалена). Если они
#  заданы, выводится предупреждение, но конфигурация не падает.
#
#  Использование:
#    cmake -S . -B build-asan -G Ninja \
#      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
#      -DMP3PACKER_ENABLE_ASAN=ON -DMP3PACKER_ENABLE_UBSAN=ON
#    cmake --build build-asan --parallel
#    ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
#      ./build-asan/bin/mp3packer --self-test --depth full
#
#  License: MIT
# ============================================================================

option(MP3PACKER_ENABLE_ASAN
  "Instrument targets with AddressSanitizer (toolchain runtime)" OFF)
option(MP3PACKER_ENABLE_UBSAN
  "Instrument targets with UndefinedBehaviorSanitizer (toolchain runtime)" OFF)
option(MP3PACKER_ENABLE_TSAN
  "Instrument targets with ThreadSanitizer (toolchain runtime)" OFF)

# TSan and ASan map the same shadow address space and cannot be combined.
if(MP3PACKER_ENABLE_TSAN AND MP3PACKER_ENABLE_ASAN)
  message(FATAL_ERROR
    "MP3PACKER_ENABLE_TSAN and MP3PACKER_ENABLE_ASAN are mutually "
    "exclusive; configure two separate build directories.")
endif()
if(MP3PACKER_ENABLE_TSAN AND WIN32)
  message(FATAL_ERROR "ThreadSanitizer is not available on Windows.")
endif()

# Deprecated knobs from the removed LLVM-source build: accept but ignore.
if(DEFINED MP3PACKER_ASAN_LLVM_TAG)
  message(WARNING
    "MP3PACKER_ASAN_LLVM_TAG is ignored: sanitizers now come from the "
    "toolchain / MSYS2 packages, not from LLVM sources.")
endif()
if(DEFINED MP3PACKER_ASAN_REQUIRE_PINNED)
  message(WARNING
    "MP3PACKER_ASAN_REQUIRE_PINNED is ignored: there is no fetched "
    "dependency left to pin.")
endif()

set(MP3PACKER_ASAN_STATUS "OFF")
set(MP3PACKER_UBSAN_STATUS "OFF")
set(MP3PACKER_TSAN_STATUS "OFF")

if(MP3PACKER_ENABLE_ASAN OR MP3PACKER_ENABLE_UBSAN OR MP3PACKER_ENABLE_TSAN)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR
      "Sanitizers require GCC or Clang "
      "(current compiler: ${CMAKE_CXX_COMPILER_ID}).")
  endif()
  if(WIN32 AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
      "Sanitizers on Windows require the MSYS2 CLANG64 environment "
      "(UCRT64/GCC does not ship sanitizer runtimes). Install "
      "mingw-w64-clang-x86_64-compiler-rt and use clang++.")
  endif()

  # single source of truth for sanitizer targets
  set(_mp3packer_san_targets
    mp3packercore mp3packer
    mp3packer_tests mp3packer_cli_tests mp3packer_golden
    mp3packer_fuzz_repack mp3packer_fuzz_frame_decode
    mp3packer_fuzz_huffman_vs_exhaustive mp3packer_fuzz_header_parse
    mp3packer_fuzz_huffman_decode mp3packer_fuzz_probe_frame
    mp3packer_fuzz_reservoir_solve mp3packer_fuzz_tags
    mp3packer_fuzz_cli_args
mp3packer_bench)

  set(_mp3packer_san_flags "")
  if(MP3PACKER_ENABLE_ASAN)
    list(APPEND _mp3packer_san_flags "address")
  endif()
  if(MP3PACKER_ENABLE_UBSAN)
    list(APPEND _mp3packer_san_flags "undefined")
  endif()
  if(MP3PACKER_ENABLE_TSAN)
    list(APPEND _mp3packer_san_flags "thread")
  endif()
  string(REPLACE ";" "," _mp3packer_san_list "${_mp3packer_san_flags}")

  # Configure-time probe: compile + link + RUN a trivial program with the
  # requested sanitizers. Catches a missing runtime (e.g. compiler-rt not
  # installed in CLANG64) here, not at link time of every target.
  include(CheckCXXSourceRuns)
  set(CMAKE_REQUIRED_FLAGS "-fsanitize=${_mp3packer_san_list}")
  set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=${_mp3packer_san_list}")
  check_cxx_source_runs(
    "#include <cstdio>\nint main(){int*p=new int(7);int v=*p;delete p;std::printf(\"%d\",v);return 0;}"
    MP3PACKER_SAN_RUNTIME_OK)
  unset(CMAKE_REQUIRED_FLAGS)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  if(NOT MP3PACKER_SAN_RUNTIME_OK)
    message(FATAL_ERROR
      "The toolchain cannot run -fsanitize=${_mp3packer_san_list}.\n"
      "MSYS2 CLANG64: pacman -S mingw-w64-clang-x86_64-compiler-rt\n"
      "Linux GCC:     install the libasan/libubsan packages of your g++\n"
      "Linux Clang:   install the clang compiler-rt package")
  endif()

  foreach(tgt IN LISTS _mp3packer_san_targets)
    if(TARGET ${tgt})
      target_compile_options(${tgt} PRIVATE
        -fsanitize=${_mp3packer_san_list} -fno-omit-frame-pointer)
      target_link_options(${tgt} PRIVATE
        -fsanitize=${_mp3packer_san_list})
    endif()
  endforeach()

  # Windows: copy the dynamic ASan runtime next to every executable so
  # tests run without relying on PATH.
  if(WIN32 AND MP3PACKER_ENABLE_ASAN)
    execute_process(
      COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libclang_rt.asan_dynamic-x86_64.dll
      OUTPUT_VARIABLE MP3PACKER_ASAN_RUNTIME_DLL
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT EXISTS "${MP3PACKER_ASAN_RUNTIME_DLL}")
      message(FATAL_ERROR
        "ASan runtime DLL not found via the compiler. Install it:\n"
        "  pacman -S mingw-w64-clang-x86_64-compiler-rt")
    endif()
    foreach(tgt IN LISTS _mp3packer_san_targets)
      if(TARGET ${tgt})
        get_target_property(_mp3packer_tgt_type ${tgt} TYPE)
        if(_mp3packer_tgt_type STREQUAL "EXECUTABLE")
          add_custom_command(TARGET ${tgt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "${MP3PACKER_ASAN_RUNTIME_DLL}"
              "$<TARGET_FILE_DIR:${tgt}>"
            COMMENT "Copying ASan runtime next to ${tgt}")
        endif()
      endif()
    endforeach()
    message(STATUS
      "mp3packercpp: ASan runtime -> ${MP3PACKER_ASAN_RUNTIME_DLL}")
  endif()

  if(MP3PACKER_ENABLE_ASAN)
    if(WIN32)
      set(MP3PACKER_ASAN_STATUS "ON (packaged compiler-rt, CLANG64)")
    else()
      set(MP3PACKER_ASAN_STATUS "ON (toolchain runtime)")
    endif()
  endif()
  if(MP3PACKER_ENABLE_UBSAN)
    set(MP3PACKER_UBSAN_STATUS "ON (toolchain runtime)")
  endif()
  if(MP3PACKER_ENABLE_TSAN)
    set(MP3PACKER_TSAN_STATUS "ON (toolchain runtime)")
  endif()
  message(STATUS
    "mp3packercpp: sanitizers enabled: ${_mp3packer_san_list}")
endif()