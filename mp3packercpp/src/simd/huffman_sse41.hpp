// ============================================================================
//  mp3packercpp — SSE4.1 kernels for Huffman cost estimation
//  ---------------------------------------------------------------------------
//  This header declares the SSE4.1-accelerated routines used by the Huffman
//  recompressor. The implementations live in `huffman_sse41.cpp` and are
//  compiled with `-msse4.1 -mno-avx`, but are only *called* at runtime when
//  `simd::detect_isa()` returns `simd::Isa::Sse41`.
//
//  Relationship to the AVX2 / AVX-512 modules
//  ------------------------------------------
//  SSE4.1 is the *baseline* SIMD path — the oldest ISA supported by the
//  project (Intel Penryn 2007, AMD Bulldozer 2011). It is the fallback for:
//
//    * Nehalem, Westmere, Sandy Bridge, Ivy Bridge (Intel, 2008–2013)
//    * AMD Bulldozer, Piledriver, Steamroller, Excavator (2011–2016)
//    * Some older VMs / cloud instances that mask AVX in CPUID
//
//  The dispatch layer in `huffman.cpp` prefers AVX-512, then AVX2, then
//  SSE4.1, then scalar. This module is only consulted when the higher ISAs
//  are unavailable.
//
//  Key limitation: NO GATHER
//  -------------------------
//  SSE4.1 does **not** include a gather instruction. `_mm_i32gather_epi32`
//  was introduced in AVX2. This means the cost-estimation kernel cannot
//  vectorize the table lookup — it must extract each index from the vector
//  register and perform four scalar lookups.
//
//  What SSE4.1 *does* accelerate:
//    * Loading 4 QuantPairs (128 bits, one register).
//    * Sign-extension from int16 to int32 (`_mm_cvtepi16_epi32`).
//    * Deinterleaving x/y (`_mm_shuffle_epi32`, `_mm_unpacklo/hi_epi64`).
//    * Absolute value (`_mm_abs_epi32`, SSSE3).
//    * Range check (`_mm_cmpgt_epi32` + `_mm_movemask_ps`).
//    * Index computation (`_mm_mullo_epi32`, SSE4.1).
//    * Sum accumulation.
//
//  The scalar-gather portion is the dominant cost, so the SSE4.1 kernel
//  achieves roughly 2–3× over the fully scalar path (versus ~10× for
//  AVX-512). This is documented and expected.
//
//  Batch size
//  ----------
//  SSE4.1 has 128-bit registers (4 × int32 lanes). Four QuantPairs fit
//  exactly in one register after deinterleave into two registers
//  (x's and y's).
//
//  Implementation note: SSE4.1 has only 16 vector registers and no masked
//  gather, so batch-table evaluation is limited to **2 tables** before
//  spilling. We expose `compute_region_cost_sse41_batch` for parity with
//  the AVX2/AVX-512 APIs, but the batch size is smaller.
//
//  Safety contract
//  ---------------
//  Identical to the AVX2 / AVX-512 modules:
//    * Every kernel is `noexcept`.
//    * Input size is validated against `kMaxBigValues`.
//    * Kernels never allocate.
//    * Kernels never read past `pairs.size()`.
//
//  References
//  ----------
//    - Intel 64 and IA-32 Architectures Optimization Reference Manual
//    - Intel Intrinsics Guide
//    - ISO/IEC 11172-3, Table B.7 (Huffman tables)
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_SIMD_HUFFMAN_SSE41_HPP
#define MP3PACKER_SIMD_HUFFMAN_SSE41_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/huffman.hpp"
#include "core/types.hpp"
#include "simd/dispatch.hpp"

// ============================================================================
//  Feature detection — target attributes live in simd/target_attrs.hpp.
// ============================================================================

#include "simd/target_attrs.hpp"

#if !defined(MP3PACKER_BUILD_SIMD_SSE41)
#  if defined(MP3PACKER_ENABLE_SSE41) && MP3PACKER_ENABLE_SSE41
#    define MP3PACKER_BUILD_SIMD_SSE41 1
#  else
#    define MP3PACKER_BUILD_SIMD_SSE41 0
#  endif
#endif

#if MP3PACKER_HAS_TARGET_ATTR && MP3PACKER_BUILD_SIMD_SSE41
#  define MP3PACKER_HAS_SSE41_KERNELS 1
#else
#  define MP3PACKER_HAS_SSE41_KERNELS 0
#endif

namespace mp3packer::simd {

// ============================================================================
//  Constants
// ============================================================================

inline constexpr usize kSse41BatchPairs  = 4;
inline constexpr usize kSse41MinPairs    = 12;
inline constexpr usize kSse41BatchTables = 2;

// ============================================================================
//  Kernel declarations
// ============================================================================

#if MP3PACKER_HAS_SSE41_KERNELS

[[nodiscard]] MP3PACKER_TARGET_SSE41
std::size_t compute_region_cost_sse41(
    std::span<const core::QuantPair> pairs,
    const core::HuffmanTable&        table) noexcept;

[[nodiscard]] MP3PACKER_TARGET_SSE41
std::uint8_t compute_region_cost_sse41_batch(
    std::span<const core::QuantPair>     pairs,
    std::span<const core::HuffmanTable*> tables,
    std::span<std::size_t>               out_costs) noexcept;

[[nodiscard]] MP3PACKER_TARGET_SSE41
std::expected<std::size_t, core::HuffmanError>
huffman_decode_big_values_sse41(
    core::BitReader&               reader,
    std::uint8_t                   table_index,
    std::size_t                    num_pairs,
    std::span<core::QuantPair>     out) noexcept;

[[nodiscard]] MP3PACKER_TARGET_SSE41
std::expected<std::size_t, core::HuffmanError>
huffman_encode_big_values_sse41(
    core::BitWriter&                 writer,
    std::uint8_t                     table_index,
    std::span<const core::QuantPair> pairs) noexcept;

#endif // MP3PACKER_HAS_SSE41_KERNELS

// ============================================================================
//  Scalar fallbacks
// ============================================================================

#if !MP3PACKER_HAS_SSE41_KERNELS
MP3PACKER_DEFINE_SIMD_FALLBACKS(sse41, kSse41BatchTables)
#endif // !MP3PACKER_HAS_SSE41_KERNELS

// ============================================================================
//  Runtime dispatch helpers
// ============================================================================

MP3PACKER_DEFINE_HUFFMAN_DISPATCH(sse41, Sse41, kSse41MinPairs, sse41, (kSse41BatchPairs * 2))

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kSse41BatchPairs == 4,
    "SSE4.1 batch size must be 4 (pairs) for 128-bit vectorization");

static_assert(kSse41MinPairs >= kSse41BatchPairs,
    "Min-pairs threshold must be at least one full batch");

static_assert(kSse41BatchTables >= 1 && kSse41BatchTables <= 4,
    "SSE4.1 batch table count must fit in the register file");

static_assert(sizeof(core::QuantPair) == 4,
    "QuantPair must be 4 bytes for efficient SIMD packing");

static_assert(std::is_trivially_copyable_v<core::QuantPair>);

} // namespace mp3packer::simd

#endif // MP3PACKER_SIMD_HUFFMAN_SSE41_HPP