// ============================================================================
//  simd/target_attrs.hpp — single source of truth for target-attribute macros.
//  ---------------------------------------------------------------------------
//  MP3PACKER_TARGET_{SSE41,AVX2,AVX512} annotate the ISA kernels so that one
//  translation unit can mix baseline and SIMD code without global -m flags.
//
//  Two macro families live here:
//
//    MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(UPPER, lower)
//        Emits the decode/encode forwarders for one ISA. These are
//        NOT SIMD kernels: no SIMD bitstream codec exists anywhere
//        in the project, because Huffman bit emission is inherently
//        sequential. All six generated functions delegate to the
//        batched multi-symbol core implementation and exist purely
//        as the plug-in seam for a future multi-symbol kernel.
//        Defined only when the compiler supports target attributes
//        (the .cpp kernels are excluded from the build otherwise).
//
//    MP3PACKER_DEFINE_SIMD_FALLBACKS(lower, BATCH_TABLES)
//        Emits the scalar fallbacks used by huffman_{sse41,avx2,avx512}.hpp
//        when that ISA's kernels are NOT compiled in. Defined
//        unconditionally: the fallback path must also exist on toolchains
//        without target attributes (e.g. MSVC).
//
//  Both macros are expanded inside `namespace mp3packer::simd`.
//
//  License: MIT
// ============================================================================
#pragma once
#ifndef MP3PACKER_SIMD_TARGET_ATTRS_HPP
#define MP3PACKER_SIMD_TARGET_ATTRS_HPP

#include <algorithm> // std::min (fallback batch clamp)
#include <cstddef>   // std::size_t
#include <cstdint>
#include <expected>  // std::expected (forwarder signatures)
#include <limits>    // std::numeric_limits
#include <span>      // std::span
#include "core/types.hpp"  // MP3PACKER_SIMD_SEAM
// NOTE: the macros below expand inside namespace mp3packer::simd and
// reference core::QuantPair / BitReader / BitWriter. The includer must
// have core/huffman.hpp visible first (every huffman_*.hpp does).

#if defined(__GNUC__) || defined(__clang__)
#  define MP3PACKER_HAS_TARGET_ATTR 1
#else
#  define MP3PACKER_HAS_TARGET_ATTR 0
#endif

#if MP3PACKER_HAS_TARGET_ATTR
#  define MP3PACKER_TARGET_SSE41  __attribute__((target("sse4.1,ssse3")))
#  define MP3PACKER_TARGET_AVX2   __attribute__((target("avx2,fma")))
#  define MP3PACKER_TARGET_AVX512 \
     __attribute__((target("avx512f,avx512dq,avx512bw,avx512vl,fma")))
#else
#  define MP3PACKER_TARGET_SSE41
#  define MP3PACKER_TARGET_AVX2
#  define MP3PACKER_TARGET_AVX512
#endif

// ---------------------------------------------------------------------------
//  ISA forwarders (kernels compiled in)
// ---------------------------------------------------------------------------
#if MP3PACKER_HAS_TARGET_ATTR
#  define MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(UPPER, lower)           \
    MP3PACKER_SIMD_SEAM MP3PACKER_TARGET_##UPPER                          \
    std::expected<std::size_t, core::HuffmanError>                        \
    huffman_decode_big_values_##lower(                                    \
        core::BitReader& reader,                                          \
        std::uint8_t table_index,                                         \
        std::size_t num_pairs,                                            \
        std::span<core::QuantPair> out) noexcept {                        \
        return core::decode_big_values_batched(                           \
            reader, table_index, num_pairs, out);                         \
    }                                                                     \
    MP3PACKER_SIMD_SEAM MP3PACKER_TARGET_##UPPER                          \
    std::expected<std::size_t, core::HuffmanError>                        \
    huffman_encode_big_values_##lower(                                    \
        core::BitWriter& writer,                                          \
        std::uint8_t table_index,                                         \
        std::span<const core::QuantPair> pairs) noexcept {                \
        return core::encode_big_values_batched(                           \
            writer, table_index, pairs);                                  \
    }
#endif

// ---------------------------------------------------------------------------
//  Scalar fallbacks (kernels NOT compiled in)
// ---------------------------------------------------------------------------
//  BATCH_TABLES clamps the batch to what the corresponding real kernel would
//  accept, so scalar and SIMD paths agree on the API boundary.
// ---------------------------------------------------------------------------
// BATCH_TABLES ограничивает размер пакета тем, что принимает соответствующее настоящее ядро.
// Скалярный запасной вариант молча усечёт через минимум — это соответствует поведению настоящих ядер,
// так что диспетчеризация прозрачна. Вызывающие, передающие больше записей, должны организовать цикл снаружи.
#define MP3PACKER_DEFINE_SIMD_FALLBACKS(lower, BATCH_TABLES)                    \
    [[nodiscard]] inline std::size_t                                          \
    compute_region_cost_##lower(                                              \
        std::span<const core::QuantPair> pairs,                               \
        const core::HuffmanTable&        table) noexcept                      \
    {                                                                         \
        return core::compute_region_cost_scalar(pairs, table);                \
    }                                                                         \
    [[nodiscard]] inline std::uint8_t                                         \
    compute_region_cost_##lower##_batch(                                      \
        std::span<const core::QuantPair>     pairs,                           \
        std::span<const core::HuffmanTable*> tables,                          \
        std::span<std::size_t>               out_costs) noexcept              \
    {                                                                         \
        const std::size_t n = std::min<std::size_t>(                          \
            {tables.size(), out_costs.size(), BATCH_TABLES});                 \
        return core::compute_region_cost_batch_scalar(                        \
            pairs, tables.subspan(0, n), out_costs.subspan(0, n));            \
    }                                                                         \
    [[nodiscard]] inline std::expected<std::size_t, core::HuffmanError>       \
    huffman_decode_big_values_##lower(                                        \
        core::BitReader&           reader,                                    \
        std::uint8_t               table_index,                               \
        std::size_t                num_pairs,                                 \
        std::span<core::QuantPair> out) noexcept                              \
    {                                                                         \
        return core::decode_big_values_batched(                               \
            reader, table_index, num_pairs, out);                             \
    }                                                                         \
    [[nodiscard]] inline std::expected<std::size_t, core::HuffmanError>       \
    huffman_encode_big_values_##lower(                                        \
        core::BitWriter&                 writer,                              \
        std::uint8_t                     table_index,                         \
        std::span<const core::QuantPair> pairs) noexcept                      \
    {                                                                         \
        return core::encode_big_values_batched(                               \
            writer, table_index, pairs);                                      \
    }

namespace mp3packer::simd {
/// SIMD-side alias of the cost-kernel sentinel. The canonical value
/// lives in core/huffman.hpp (core::kImpossibleCost); the two are
/// pinned equal by a static_assert in simd/huffman_dispatch.hpp.
inline constexpr std::size_t kImpossibleCost =
    std::numeric_limits<std::size_t>::max();
}  // namespace mp3packer::simd
// ONE generation of the four per-ISA dispatch wrappers.
// No #if needed: when kernels are absent, MP3PACKER_DEFINE_SIMD_FALLBACKS
// provides same-named scalar shims, and dispatch_isa() can never select
// an ISA the binary lacks.
#define MP3PACKER_DEFINE_HUFFMAN_DISPATCH(NS, ISAENUM, MINPAIRS, SUFFIX, BATCHMIN) \
namespace dispatch::NS {                                                        \
[[nodiscard]] inline std::size_t                                                \
compute_region_cost(std::span<const core::QuantPair> pairs,                     \
                    const core::HuffmanTable&        table) noexcept            \
{                                                                               \
    if (pairs.size() >= (MINPAIRS)                                              \
        && simd::detail::dispatch_isa() >= Isa::ISAENUM) {                      \
        return compute_region_cost_##SUFFIX(pairs, table);                      \
    }                                                                           \
    return core::compute_region_cost_scalar(pairs, table);                      \
}                                                                               \
[[nodiscard]] inline std::uint8_t                                               \
compute_region_cost_batch(std::span<const core::QuantPair>     pairs,           \
                          std::span<const core::HuffmanTable*> tables,          \
                          std::span<std::size_t>               out_costs) noexcept \
{                                                                               \
    if (pairs.size() >= (BATCHMIN) && tables.size() > 1                        \
        && simd::detail::dispatch_isa() >= Isa::ISAENUM) {                      \
        return compute_region_cost_##SUFFIX##_batch(pairs, tables, out_costs);  \
    }                                                                           \
    return core::compute_region_cost_batch_scalar(pairs, tables, out_costs);    \
}                                                                               \
[[nodiscard]] inline std::expected<std::size_t, core::HuffmanError>             \
huffman_decode_big_values(core::BitReader&           reader,                    \
                          std::uint8_t               table_index,               \
                          std::size_t                num_pairs,                 \
                          std::span<core::QuantPair> out) noexcept              \
{                                                                               \
    if (num_pairs >= (MINPAIRS)                                                 \
        && simd::detail::dispatch_isa() >= Isa::ISAENUM) {                      \
        return huffman_decode_big_values_##SUFFIX(reader, table_index, num_pairs, out); \
    }                                                                           \
    return core::decode_big_values_batched(reader, table_index, num_pairs, out);\
}                                                                               \
[[nodiscard]] inline std::expected<std::size_t, core::HuffmanError>             \
huffman_encode_big_values(core::BitWriter&                 writer,              \
                          std::uint8_t                     table_index,         \
                          std::span<const core::QuantPair> pairs) noexcept      \
{                                                                               \
    if (pairs.size() >= (MINPAIRS)                                              \
        && simd::detail::dispatch_isa() >= Isa::ISAENUM) {                      \
        return huffman_encode_big_values_##SUFFIX(writer, table_index, pairs);  \
    }                                                                           \
    return core::encode_big_values_batched(writer, table_index, pairs);         \
}                                                                               \
}  /* namespace dispatch::NS */
#endif // MP3PACKER_SIMD_TARGET_ATTRS_HPP