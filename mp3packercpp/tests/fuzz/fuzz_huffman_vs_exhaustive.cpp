// ============================================================================
//  libFuzzer harness: fast-path cost MUST agree with exhaustive scalar.
//  ---------------------------------------------------------------------------
//  Every fuzz input is split into (x,y) int16 pairs, then we compare
//  dispatch::compute_region_cost (SIMD if available) against
//  compute_region_cost_scalar for all non-empty tables. Any divergence
//  triggers __builtin_trap (a reportable crash).
//
//  A round-trip check (encode + decode with the same table) also runs,
//  catching table-selection bugs where the fast path picks a table that
//  cannot actually represent the input.
//
//  License: MIT
// ============================================================================

#include "core/huffman.hpp"
#include "simd/huffman_dispatch.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 4) return 0;
    const std::size_t n_pairs = std::min<std::size_t>(
        size / 2, kMaxBigValues);
    if (n_pairs == 0) return 0;

    std::vector<QuantPair> pairs;
    try {
        pairs.reserve(n_pairs);
    } catch (...) { return 0; }

    for (std::size_t i = 0; i < n_pairs; ++i) {
        pairs.push_back(QuantPair{
            static_cast<std::int16_t>(
                static_cast<std::int8_t>(data[i * 2])),
            static_cast<std::int16_t>(
                static_cast<std::int8_t>(data[i * 2 + 1]))});
    }

    // ---- 1. Fast vs scalar cost agreement ----
    for (std::uint8_t t = 0; t < 32; ++t) {
        const auto& table = get_huffman_table(t);
        if (table.encode.empty()) continue;
        const auto fast = mp3packer::simd::dispatch::compute_region_cost(
            pairs, table);
        const auto slow = compute_region_cost_scalar(pairs, table);
        if (fast != slow) __builtin_trap();
    }

    // ---- 2. Round-trip: encode + decode with each viable table ----
    std::vector<u8> buf;
    try {
        buf.resize(pairs.size() * 8 + 16);
    } catch (...) { return 0; }

    for (std::uint8_t t = 0; t < 32; ++t) {
        const auto& table = get_huffman_table(t);
        if (table.encode.empty()) continue;

        std::fill(buf.begin(), buf.end(), u8{0});
        BitWriter w{std::span<u8>{buf.data(), buf.size()}};
        auto enc = encode_big_values(w, t, pairs);
        if (!enc.has_value()) continue;
        w.flush();

        const std::size_t used = w.byte_position();
        BitReader r{std::span<const u8>{buf.data(), used}};
        auto dec = decode_big_values(r, t, pairs.size());
        if (!dec.has_value()) __builtin_trap();
        if (dec->size() != pairs.size()) __builtin_trap();
        for (std::size_t i = 0; i < pairs.size(); ++i) {
            if ((*dec)[i] != pairs[i]) __builtin_trap();
        }
    }

    return 0;
}