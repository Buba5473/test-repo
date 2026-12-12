// Flake++ — tests/fuzz/fuzz_decode_stream.cpp
// libFuzzer entry point for decode::decode_stream.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/decode.hpp"
#include "flakepp/core.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                       std::size_t size) {
    if (size < 4 || size > (1u << 22)) return 0;

    // decode_stream() is documented to return an empty stream on
    // malformed input; it may throw FlakeError for sub-parsers,
    // but must never throw a generic std::exception.
    std::span<const flakepp::u8> span(data, size);
    try {
        auto ds = flakepp::decode::decode_stream(span);
        (void)ds;
    } catch (const flakepp::FlakeError&) {
    } catch (const std::exception&) {
        __builtin_trap();
    }
    return 0;
}
