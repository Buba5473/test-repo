// Flake++ — tests/fuzz/fuzz_intermediate_decode.cpp
// libFuzzer entry point for intermediate::decode.
// Modeled on Symphonia's fuzzing discipline: every container demuxer
// has a dedicated target.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/core.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                       std::size_t size) {
    if (size < 12 || size > (1u << 22)) return 0;

    std::span<const flakepp::u8> span(data, size);
    const auto fmt = flakepp::intermediate::detect(span);
    if (fmt == flakepp::intermediate::Format::Unknown) return 0;

    try {
        auto buf = flakepp::intermediate::decode(span);
        (void)buf;
    } catch (const flakepp::FlakeError&) {
        // expected on malformed input
    } catch (const std::exception&) {
        __builtin_trap();
    }
    return 0;
}
