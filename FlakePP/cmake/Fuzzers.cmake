# Flake++ — cmake/Fuzzers.cmake
# libFuzzer target helper. Requires Clang and -fsanitize=fuzzer.
# SPDX-License-Identifier: GPL-3.0-or-later

include_guard(GLOBAL)

function(flakepp_add_fuzzer name source)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(WARNING
            "flakepp_add_fuzzer: ${name} skipped "
            "(libFuzzer requires Clang; have ${CMAKE_CXX_COMPILER_ID})")
        return()
    endif()

    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE flakepp_lib)
    target_include_directories(${name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_options(${name} PRIVATE
        -fsanitize=fuzzer,address,undefined
        -fno-omit-frame-pointer
        -g
        -O1)
    target_link_options(${name} PRIVATE
        -fsanitize=fuzzer,address,undefined)

    set(_corpus "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/corpus/${name}")
    if(EXISTS "${_corpus}")
        add_custom_command(TARGET ${name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E echo
                "Seed corpus: ${_corpus}")
    endif()
endfunction()
