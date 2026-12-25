// libFuzzer: oracle — dispatched SIMD cost must equal the scalar kernel.
// License: MIT
#include "core/huffman.hpp"
#include "simd/huffman_dispatch.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    using namespace mp3packer;
    if (size < 5) return 0;
    const std::uint8_t t = static_cast<std::uint8_t>(data[0] % 32u);
    const std::size_t  n = std::min<std::size_t>((size - 1) / 4, 64);
    std::vector<core::QuantPair> pairs(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t o = 1 + i * 4;
        const auto x = static_cast<std::int16_t>(
            static_cast<std::uint16_t>(data[o]) |
            (static_cast<std::uint16_t>(data[o + 1]) << 8));
        const auto y = static_cast<std::int16_t>(
            static_cast<std::uint16_t>(data[o + 2]) |
            (static_cast<std::uint16_t>(data[o + 3]) << 8));
        pairs[i] = core::QuantPair{x, y};
    }
    const auto& tbl  = core::get_huffman_table(t);
    const auto  fast = mp3packer::simd::dispatch::compute_region_cost(
        std::span<const core::QuantPair>{pairs}, tbl);
    const auto slow = core::compute_region_cost_scalar(
        std::span<const core::QuantPair>{pairs}, tbl);
    if (fast != slow) __builtin_trap();   // SIMD/scalar divergence oracle
    return 0;
}