// ============================================================================
//  mp3packercpp — Unified SIMD dispatch for Huffman kernels
//  ---------------------------------------------------------------------------
//  Single entry point `mp3packer::simd::dispatch::<fn>` that cascades
//  through the available ISAs at runtime:
//
//      AVX-512  ->  AVX2  ->  SSE4.1  ->  Scalar
//
//  The per-ISA implementations live in sub-namespaces:
//      simd::dispatch::avx512
//      simd::dispatch::avx2
//      simd::dispatch::sse41
//
//  Each sub-namespace is populated by the corresponding header
//  (huffman_avx512.hpp, huffman_avx2.hpp, huffman_sse41.hpp). This file
//  just includes them and defines the cascading entry points.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_SIMD_HUFFMAN_DISPATCH_HPP
#define MP3PACKER_SIMD_HUFFMAN_DISPATCH_HPP

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "core/huffman.hpp"
#include "simd/dispatch.hpp"
#include "simd/huffman_avx512.hpp"
#include "simd/huffman_avx2.hpp"
#include "simd/huffman_sse41.hpp"

namespace mp3packer::simd::dispatch {

namespace detail {
    [[nodiscard]] inline Isa current_isa() noexcept {
        return simd::detail::dispatch_isa();
    }
} // namespace detail

static_assert(simd::kImpossibleCost == core::kImpossibleCost,
              "cost sentinels must agree across core and SIMD");
// Pin the dispatcher's batch capacities to the per-ISA constants:
// two spellings of the same numbers must not drift apart.
static_assert(max_tables_per_batch(Isa::Avx512) == kAvx512BatchTables,
              "AVX-512 batch capacity must match the kernel constant");
static_assert(max_tables_per_batch(Isa::Avx2) == kAvx2BatchTables,
              "AVX2 batch capacity must match the kernel constant");
static_assert(max_tables_per_batch(Isa::Sse41) == kSse41BatchTables,
              "SSE4.1 batch capacity must match the kernel constant");

// ---------------------------------------------------------------------------
//  compute_region_cost
// ---------------------------------------------------------------------------

[[nodiscard]] inline std::size_t
compute_region_cost(std::span<const core::QuantPair> pairs,
                    const core::HuffmanTable&        table) noexcept
{
    // Unified contract: inputs larger than kMaxBigValues are rejected
    // identically on every ISA. The dispatcher enforces the limit
    // before ISA selection so all kernels agree on the boundary.
    if (pairs.size() > core::kMaxBigValues) {
        return std::numeric_limits<std::size_t>::max();
    }
    // Tables 4 and 14 have no encode data (0 is valid). Scalar bit_cost()
    // correctly returns kImpossibleCost, but SIMD kernels call
    // _mm*_i32gather_epi32 on a nullptr base -> SEGV. Reject
    // here so all ISA paths behave identically.
    if (table.encode.empty()) {
        return std::numeric_limits<std::size_t>::max();
    }
    // Linbits tables (16..31): the SIMD kernels handle the extended
    // range — index clamped to max_x/max_y, escape cost read from
    // HuffmanEncodeEntry::linbits (the same quantity bit_cost() uses).
    // Size-aware cascade: a 16-30-pair region on an AVX-512 host must not
    // fall to scalar just because it is below the AVX-512 vector width.
    const Isa isa = detail::current_isa();
    const std::size_t n = pairs.size();
#if MP3PACKER_COMPILED_AVX512
    if (isa == Isa::Avx512 && n >= kAvx512MinPairs)
        return compute_region_cost_avx512(pairs, table);
#endif
#if MP3PACKER_COMPILED_AVX2
    if (isa >= Isa::Avx2 && n >= kAvx2MinPairs)
        return compute_region_cost_avx2(pairs, table);
#endif
#if MP3PACKER_COMPILED_SSE41
    if (isa >= Isa::Sse41 && n >= kSse41MinPairs)
        return compute_region_cost_sse41(pairs, table);
#endif
    return core::compute_region_cost_scalar(pairs, table);
}

// ---------------------------------------------------------------------------
//  compute_region_cost_batch
// ---------------------------------------------------------------------------

[[nodiscard]] inline std::uint8_t
compute_region_cost_batch(std::span<const core::QuantPair>     pairs,
                          std::span<const core::HuffmanTable*> tables,
                          std::span<std::size_t>               out_costs) noexcept
{
    // Guard against silent table truncation: the per-ISA batch
    // kernels cap their internal loops at max_tables_per_batch(isa),
    // and silently drop the tail. Catch this at the call site.
    // Release-safe guard: the per-ISA kernels cap their internal
    // loops at max_tables_per_batch(isa) and silently drop the
    // tail. Refuse the call rather than return partial results.
    const std::size_t batch_limit =
        max_tables_per_batch(detail::current_isa());
    if (tables.size() > batch_limit) {
        constexpr std::size_t kImpossible = core::kImpossibleCost;
        for (std::size_t i = 0; i < out_costs.size(); ++i) {
            out_costs[i] = kImpossible;
        }
        return core::kInvalidTable;
    }

    // Mirror the guard in compute_region_cost: uniform rejection of
    // oversized inputs across all ISA paths.
    if (pairs.size() > core::kMaxBigValues) {
        constexpr std::size_t kImpossible = core::kImpossibleCost;
        for (std::size_t i = 0; i < out_costs.size(); ++i) {
            out_costs[i] = kImpossible;
        }
        return core::kInvalidTable;
    }
    // kernels initialise out_costs themselves; pre-mark removed.
    // Linbits tables: batch cost uses the SIMD kernels too — every
    // kernel extracts the per-entry escape cost from
    // HuffmanEncodeEntry::linbits, so mixed batches stay consistent
    // across ISAs (locked in by the --self-test invariants "simd_active"
// and "simd_cross", plus tests/fuzz/fuzz_huffman_vs_exhaustive.cpp).
    switch (detail::current_isa()) {
    case Isa::Avx512:
        return avx512::compute_region_cost_batch(pairs, tables, out_costs);
    case Isa::Avx2:
        return avx2::compute_region_cost_batch(pairs, tables, out_costs);
    case Isa::Sse41:
        return sse41::compute_region_cost_batch(pairs, tables, out_costs);
    case Isa::Scalar:
    default:
        return core::compute_region_cost_batch_scalar(
            pairs, tables, out_costs);
    }
}

// ---------------------------------------------------------------------------
//  huffman_decode_big_values
// ---------------------------------------------------------------------------
//
//  Bit-level Huffman decode is sequential by nature, so the per-ISA
//  forwarders currently delegate to core::decode_big_values_batched
//  (multi-symbol peek). parse.cpp DOES go through this dispatch via
//  core::decode_big_values(). A future ISA-specific multi-symbol
//  kernel can be plugged in without touching parse.cpp.

[[nodiscard]] inline std::expected<std::size_t, core::HuffmanError>
huffman_decode_big_values(core::BitReader&            reader,
                          std::uint8_t                table_index,
                          std::size_t                 num_pairs,
                          std::span<core::QuantPair>  out) noexcept
{
    switch (detail::current_isa()) {
    case Isa::Avx512:
        return avx512::huffman_decode_big_values(reader, table_index, num_pairs, out);
    case Isa::Avx2:
        return avx2::huffman_decode_big_values(reader, table_index, num_pairs, out);
    case Isa::Sse41:
        return sse41::huffman_decode_big_values(reader, table_index, num_pairs, out);
    case Isa::Scalar:
    default:
        return core::decode_big_values_batched(
            reader, table_index, num_pairs, out);
    }
}

// ---------------------------------------------------------------------------
//  huffman_encode_big_values
// ---------------------------------------------------------------------------
//
//  Bit-level Huffman encode is sequential; the per-ISA forwarders
//  delegate to core::encode_big_values_batched. frame_packer.cpp
//  reaches this dispatch via core::encode_big_values().

[[nodiscard]] inline std::expected<std::size_t, core::HuffmanError>
huffman_encode_big_values(core::BitWriter&                 writer,
                          std::uint8_t                     table_index,
                          std::span<const core::QuantPair> pairs) noexcept
{
    switch (detail::current_isa()) {
    case Isa::Avx512:
        return avx512::huffman_encode_big_values(writer, table_index, pairs);
    case Isa::Avx2:
        return avx2::huffman_encode_big_values(writer, table_index, pairs);
    case Isa::Sse41:
        return sse41::huffman_encode_big_values(writer, table_index, pairs);
    case Isa::Scalar:
    default:
        return core::encode_big_values_batched(
            writer, table_index, pairs);
    }
}

} // namespace mp3packer::simd::dispatch

#endif // MP3PACKER_SIMD_HUFFMAN_DISPATCH_HPP