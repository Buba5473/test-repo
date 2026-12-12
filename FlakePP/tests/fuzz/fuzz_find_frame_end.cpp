// Flake++ — tests/fuzz/fuzz_find_frame_end.cpp
// libFuzzer entry point for frame::find_frame_end.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/frame.hpp"
#include "flakepp/core.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                       std::size_t size) {
    if (size < 2 || size > (1u << 20)) return 0;

    // find_frame_end() must never throw and must never return an
    // offset past `size`. Exercise every supported bit depth at
    // a few start offsets.
    for (int bps : {8, 12, 16, 20, 24, 32}) {
        const std::size_t limit = (size < 32) ? size : 32;
        for (std::size_t start = 0; start < limit; ++start) {
            const std::size_t end = flakepp::frame::find_frame_end(
                data, size, start, bps);
            if (end != flakepp::frame::npos && end > size) {
                __builtin_trap();
            }
        }
    }
    return 0;
}
