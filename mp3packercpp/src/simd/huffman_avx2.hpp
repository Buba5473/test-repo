// ============================================================================
//  mp3packercpp — AVX2 kernels for Huffman cost estimation
//  ---------------------------------------------------------------------------
//  This header declares the AVX2-accelerated routines used by the Huffman
//  recompressor. The implementations live in `huffman_avx2.cpp` and are
//  compiled with `-mavx2 -mfma`, but are only *called* at runtime when
//  `simd::detect_isa()` returns `simd::Isa::Avx2` (or `Isa::Avx512`, in
//  which case AVX-512 kernels are preferred — see `huffman_avx512.hpp`).
//
//  Relationship to the AVX-512 module
//  ----------------------------------
//  AVX2 kernels are the *fallback* for CPUs that support AVX2 but not
//  AVX-512 (e.g., Haswell through Coffee Lake on Intel; Zen 1/2/3 on AMD).
//  They expose the same API surface as the AVX-512 kernels, and the
//  dispatch layer in this header chooses the appropriate implementation
//  at runtime.
//
//  The AVX2 kernels are ~2× slower than AVX-512 for the same workload
//  (half the vector width, no masked gather, no reduce intrinsic), but
//  they are still ~5–8× faster than the scalar path.
//
//  Scope
//  -----
//  Only the "hot" Huffman kernels are declared here, mirroring the AVX-512
//  header:
//
//    1. `compute_region_cost_avx2`          — single-table cost kernel
//    2. `compute_region_cost_avx2_batch`    — multi-table batch kernel
//    3. `huffman_decode_big_values_avx2`    — bitstream decoder
//    4. `huffman_encode_big_values_avx2`    — bitstream encoder
//
//  Why a separate header
//  ---------------------
//  Same rationale as the AVX-512 header: keeping `<immintrin.h>` and
//  target-attribute boilerplate out of `huffman.hpp` and `huffman.cpp`.
//
//  Calling convention
//  ------------------
//  All kernels use plain `extern "C++"` linkage with `std::span`
//  parameters. They are annotated with
//  `__attribute__((target("avx2,fma")))` on GCC/Clang so that a single
//  translation unit can mix baseline and AVX2 code without global `-mavx2`
//  flags.
//
//  Safety contract
//  ---------------
//  Identical to the AVX-512 module:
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

#ifndef MP3PACKER_SIMD_HUFFMAN_AVX2_HPP
#define MP3PACKER_SIMD_HUFFMAN_AVX2_HPP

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

#if !defined(MP3PACKER_BUILD_SIMD_AVX2)
#  if defined(MP3PACKER_ENABLE_AVX2) && MP3PACKER_ENABLE_AVX2
#    define MP3PACKER_BUILD_SIMD_AVX2 1
#  else
#    define MP3PACKER_BUILD_SIMD_AVX2 0
#  endif
#endif

#if MP3PACKER_HAS_TARGET_ATTR && MP3PACKER_BUILD_SIMD_AVX2
#  define MP3PACKER_HAS_AVX2_KERNELS 1
#else
#  define MP3PACKER_HAS_AVX2_KERNELS 0
#endif

namespace mp3packer::simd {

// ============================================================================
//  Constants
// ============================================================================

inline constexpr usize kAvx2BatchPairs  = 8;
inline constexpr usize kAvx2MinPairs    = 8;
inline constexpr usize kAvx2BatchTables = 4;

// ============================================================================
//  Kernel declarations
// ============================================================================

#if MP3PACKER_HAS_AVX2_KERNELS

[[nodiscard]] MP3PACKER_TARGET_AVX2
std::size_t compute_region_cost_avx2(
    std::span<const core::QuantPair> pairs,
    const core::HuffmanTable&        table) noexcept;

[[nodiscard]] MP3PACKER_TARGET_AVX2
std::uint8_t compute_region_cost_avx2_batch(
    std::span<const core::QuantPair>     pairs,
    std::span<const core::HuffmanTable*> tables,
    std::span<std::size_t>               out_costs) noexcept;

[[nodiscard]] MP3PACKER_TARGET_AVX2
std::expected<std::size_t, core::HuffmanError>
huffman_decode_big_values_avx2(
    core::BitReader&               reader,
    std::uint8_t                   table_index,
    std::size_t                    num_pairs,
    std::span<core::QuantPair>     out) noexcept;

[[nodiscard]] MP3PACKER_TARGET_AVX2
std::expected<std::size_t, core::HuffmanError>
huffman_encode_big_values_avx2(
    core::BitWriter&                 writer,
    std::uint8_t                     table_index,
    std::span<const core::QuantPair> pairs) noexcept;

#endif // MP3PACKER_HAS_AVX2_KERNELS

// ============================================================================
//  Scalar fallbacks
// ============================================================================

#if !MP3PACKER_HAS_AVX2_KERNELS
MP3PACKER_DEFINE_SIMD_FALLBACKS(avx2, kAvx2BatchTables)
#endif // !MP3PACKER_HAS_AVX2_KERNELS

// ============================================================================
//  Runtime dispatch helpers
// ============================================================================

MP3PACKER_DEFINE_HUFFMAN_DISPATCH(avx2, Avx2, kAvx2MinPairs, avx2, kAvx2MinPairs)

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kAvx2BatchPairs == 8,
    "AVX2 batch size must be 8 (pairs) for 256-bit vectorization");

static_assert(kAvx2MinPairs >= kAvx2BatchPairs,
    "Min-pairs threshold must be at least one full batch");

static_assert(kAvx2BatchTables >= 1 && kAvx2BatchTables <= 8,
    "AVX2 batch table count must fit in the register file");

static_assert(sizeof(core::QuantPair) == 4,
    "QuantPair must be 4 bytes for efficient SIMD packing");

static_assert(std::is_trivially_copyable_v<core::QuantPair>);

} // namespace mp3packer::simd

#endif // MP3PACKER_SIMD_HUFFMAN_AVX2_HPP