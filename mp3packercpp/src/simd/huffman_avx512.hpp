// ============================================================================
//  mp3packercpp — AVX-512 kernels for Huffman cost estimation
//  ---------------------------------------------------------------------------
//  This header declares the AVX-512-accelerated routines used by the
//  Huffman recompressor. The implementations live in `huffman_avx512.cpp`
//  and are compiled with `-mavx512f -mavx512dq -mavx512bw -mavx512vl
//  -mfma`, but are only *called* at runtime when
//  `simd::detect_isa() == simd::Isa::Avx512`.
//
//  Scope
//  -----
//  Only the "hot" Huffman kernels are declared here. Everything else in
//  the Huffman module lives in `huffman.cpp` and uses the same code
//  regardless of the target ISA.
//
//  Kernels declared here
//  ---------------------
//    1. `compute_region_cost_avx512`   — the cost-estimation kernel used
//      by the recompressor to evaluate candidate Huffman tables.
//
//    2. `compute_region_cost_avx512_batch`  — variant that evaluates
//      multiple tables simultaneously (used by brute-force table search).
//
//    3. `huffman_decode_big_values_avx512`  — forwarder to the batched
//      core decoder (bit-level Huffman decode is sequential).
//
//    4. `huffman_encode_big_values_avx512`  — forwarder to the batched
//      core encoder. SIMD accelerates cost estimation, not bit emission.
//
//  Why a separate header
//  ---------------------
//  Separating the AVX-512 declarations keeps `<immintrin.h>` and the
//  target-attribute boilerplate out of `huffman.hpp` and `huffman.cpp`.
//  Only `huffman.cpp` and `huffman_avx512.cpp` include this header.
//
//  Calling convention
//  ------------------
//  All kernels use plain `extern "C++"` linkage with `std::span`
//  parameters. They are annotated with
//  `__attribute__((target("avx512f,avx512dq,avx512bw,avx512vl,fma")))`
//  on GCC/Clang so that a single translation unit can mix baseline and
//  AVX-512 code without global `-mavx512*` flags.
//
//  On compilers that do not support target attributes (MSVC), the header
//  still declares the functions, but `huffman_avx512.cpp` is excluded from
//  the build via `CMakeLists.txt` (`HEADER_FILE_ONLY`).
//
//  Safety contract
//  ---------------
//  * Every kernel is `noexcept`.
//  * Every kernel validates `pairs.size()` against `kMaxBigValues` before
//    touching memory, returning `kImpossibleCost` on out-of-range input.
//  * Kernels never read past `pairs.size()`; the tail (n % 16) is handled
//    with a scalar loop internally.
//  * Kernels never allocate.
//
//  References
//  ----------
//    - Intel 64 and IA-32 Architectures Optimization Reference Manual
//    - Intel Intrinsics Guide
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_SIMD_HUFFMAN_AVX512_HPP
#define MP3PACKER_SIMD_HUFFMAN_AVX512_HPP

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

#if !defined(MP3PACKER_BUILD_SIMD_AVX512)
#  if defined(MP3PACKER_ENABLE_AVX512) && MP3PACKER_ENABLE_AVX512
#    define MP3PACKER_BUILD_SIMD_AVX512 1
#  else
#    define MP3PACKER_BUILD_SIMD_AVX512 0
#  endif
#endif

#if MP3PACKER_HAS_TARGET_ATTR && MP3PACKER_BUILD_SIMD_AVX512
#  define MP3PACKER_HAS_AVX512_KERNELS 1
#else
#  define MP3PACKER_HAS_AVX512_KERNELS 0
#endif

namespace mp3packer::simd {

// ============================================================================
//  Constants
// ============================================================================

inline constexpr usize kAvx512BatchPairs = 16;
inline constexpr usize kAvx512MinPairs    = 8;
inline constexpr usize kAvx512BatchTables = 8;

// ============================================================================
//  Kernel declarations
// ============================================================================

#if MP3PACKER_HAS_AVX512_KERNELS

[[nodiscard]] MP3PACKER_TARGET_AVX512
std::size_t compute_region_cost_avx512(
    std::span<const core::QuantPair> pairs,
    const core::HuffmanTable&        table) noexcept;

[[nodiscard]] MP3PACKER_TARGET_AVX512
std::uint8_t compute_region_cost_avx512_batch(
    std::span<const core::QuantPair>     pairs,
    std::span<const core::HuffmanTable*> tables,
    std::span<std::size_t>               out_costs) noexcept;

[[nodiscard]] MP3PACKER_TARGET_AVX512
std::expected<std::size_t, core::HuffmanError>
huffman_decode_big_values_avx512(
    core::BitReader&               reader,
    std::uint8_t                   table_index,
    std::size_t                    num_pairs,
    std::span<core::QuantPair>     out) noexcept;

[[nodiscard]] MP3PACKER_TARGET_AVX512
std::expected<std::size_t, core::HuffmanError>
huffman_encode_big_values_avx512(
    core::BitWriter&                 writer,
    std::uint8_t                     table_index,
    std::span<const core::QuantPair> pairs) noexcept;

#endif // MP3PACKER_HAS_AVX512_KERNELS

// ============================================================================
//  Scalar fallbacks
// ============================================================================

#if !MP3PACKER_HAS_AVX512_KERNELS
MP3PACKER_DEFINE_SIMD_FALLBACKS(avx512, kAvx512BatchTables)
#endif // !MP3PACKER_HAS_AVX512_KERNELS

// ============================================================================
//  Runtime dispatch helpers
// ============================================================================

MP3PACKER_DEFINE_HUFFMAN_DISPATCH(avx512, Avx512, kAvx512MinPairs, avx512, kAvx512MinPairs)

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kAvx512BatchPairs == 16,
              "AVX-512 batch size must be 16 pairs (full ZMM width)");

static_assert(kAvx512MinPairs >= 8,
    "Min-pairs threshold must cover the masked-tail minimum");

static_assert(sizeof(core::QuantPair) == 4,
    "QuantPair must be 4 bytes for efficient SIMD packing");

static_assert(std::is_trivially_copyable_v<core::QuantPair>);

} // namespace mp3packer::simd

#endif // MP3PACKER_SIMD_HUFFMAN_AVX512_HPP