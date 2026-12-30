// ============================================================================
//  mp3packercpp — AVX-512 kernels for Huffman coding
//  ---------------------------------------------------------------------------
//  This translation unit implements the four AVX-512 kernels declared in
//  `simd/huffman_avx512.hpp`:
//
//      compute_region_cost_avx512()
//      compute_region_cost_avx512_batch()
//      huffman_decode_big_values_avx512()
//      huffman_encode_big_values_avx512()
//
//  Build configuration
//  -------------------
//  This file is compiled with `-mavx512f -mavx512dq -mavx512bw -mavx512vl
//  -mfma` via per-source COMPILE_OPTIONS in CMakeLists.txt.
//  The entry points are additionally annotated with
//  `MP3PACKER_TARGET_AVX512` (= `__attribute__((target(...)))`) so that
//  the project can be built without AVX-512 flags and still compile this
//  file (though it would be skipped at link time via HEADER_FILE_ONLY).
//
//  Runtime safety
//  --------------
//  The kernels are only called when `simd::detect_isa() >= simd::Isa::Avx512` (cascading dispatch).
//  See `huffman_avx512.hpp` for the dispatch wrappers that enforce this.
//
//  Algorithm summary
//  -----------------
//  The cost-estimation kernel (`compute_region_cost_avx512`) is the hot
//  path of Huffman recompression: it evaluates the total number of bits
//  required to encode a set of (x, y) pairs with a given table. This
//  operation is performed up to 32 times per `big_values` region (brute
//  force), so SIMD acceleration yields a large speedup.
//
//  Structure of each iteration (16 pairs per step, full ZMM width):
//
//      1. Load 16 QuantPairs (32 int16 = 512 bits) — one zmm register.
//      2. Sign-extend each 256-bit half to 16 int32 (`vpmovsxwd`).
//      3. Deinterleave each half, then recombine into two full-width
//         registers: vx = [x0..x15], vy = [y0..y15].
//      4. Compute |x| and |y| via `vpabsd`.
//      5. Range-check against the table's max_x/max_y (all 16 lanes).
//      6. Compute flat index = |x| * (max_y + 1) + |y|.
//      7. Gather encode entries via `vpgatherdd` (one 32-bit word per lane).
//      8. Extract length + linbits.
//      9. Sum length + linbits + sign bits across all 16 lanes.
//     10. Reduce and accumulate.
//
//  The batch kernel evaluates up to 8 tables against the same pair set,
//  sharing the pair-load and sign-bit computation across tables. This
//  gives a ~30–40% speedup over calling the single-table kernel 8 times.
//
//  References
//  ----------
//    - Intel 64 and IA-32 Architectures Optimization Reference Manual
//    - Intel Intrinsics Guide (https://software.intel.com/sites/landingpage/IntrinsicsGuide/)
//    - ISO/IEC 11172-3, Table B.7 (Huffman tables)
//
//  License: MIT
// ============================================================================

#include "simd/huffman_avx512.hpp"

// ---------------------------------------------------------------------------
//  Compile-time guard
// ---------------------------------------------------------------------------
//
//  In the CMake build, this file is excluded when AVX-512 is not enabled
//  (via `set_source_files_properties(... HEADER_FILE_ONLY TRUE)`). The
//  guard below catches misuse when the file is included directly.
//

#if !MP3PACKER_HAS_AVX512_KERNELS
#  error "huffman_avx512.cpp requires MP3PACKER_HAS_AVX512_KERNELS"
#endif

// ---------------------------------------------------------------------------
//  Intrinsics
// ---------------------------------------------------------------------------
//
//  <immintrin.h> pulls in all x86 SIMD headers. We must include it *after*
//  the target-attribute macro is defined, since GCC/Clang use it to gate
//  which intrinsics are visible.
//

#include <immintrin.h>

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace mp3packer::simd {

// ============================================================================
//  Anonymous namespace: internal helpers
// ============================================================================

namespace {

// kImpossibleCost now lives in simd/target_attrs.hpp.

/// Mask selecting all 16 lanes of a __mmask16.
/// The kernels operate on 16 pairs (full ZMM width) per iteration.
constexpr __mmask16 kFull16 = 0xFFFF;



/// Extract `length` and `linbits` fields from a gathered encode entry.
///
/// `HuffmanEncodeEntry` layout (8 bytes):
///     offset 0: uint32 code
///     offset 4: uint8  length
///     offset 5: uint8  linbits
///     offset 6: uint16 padding
///
/// When reinterpreted as `int[2]`, the second int contains
/// `length | (linbits << 8) | (padding << 16)`.
///
// gcc считает, что у __m512i есть «атрибуты», теряющиеся
// при подстановке в шаблон std::pair. Это косметика — тип
// валиден, атрибуты на самом деле не нужны. Отключаем
// предупреждение локально.
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wignored-attributes"
#endif

[[nodiscard]] inline std::pair<__m512i, __m512i>
split_len_linbits(__m512i vlen) noexcept
{
    const __m512i byte_mask = _mm512_set1_epi32(0xFF);
    const __m512i vlength  = _mm512_and_si512(vlen, byte_mask);
    const __m512i vlinbits = _mm512_and_si512(
        _mm512_srli_epi32(vlen, 8), byte_mask);
    return {vlength, vlinbits};
}

#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic pop
#endif

/// Compute the per-lane flat index for a Huffman encode table:
///     idx = |x| * (max_y + 1) + |y|
[[nodiscard]] inline __m512i
compute_index(__m512i ax, __m512i ay, __m512i vmul,
              __m512i vmax_x, __m512i vmax_y) noexcept
{
    return _mm512_add_epi32(
        _mm512_mullo_epi32(_mm512_min_epi32(ax, vmax_x), vmul),
        _mm512_min_epi32(ay, vmax_y));
}

/// Cost lookup from two register-resident u16 tables (grid <= 64).
/// ONE implementation shared by the single-table and batch kernels.
[[nodiscard]] inline __m512i
permute_cost_lookup(__m512i lo, __m512i hi, __m512i idx) noexcept
{
    return _mm512_and_si512(_mm512_permutex2var_epi16(lo, idx, hi),
                            _mm512_set1_epi32(0xFFFF));
}

/// Reduce all 16 lanes of a masked sum vector into a scalar.
/// The caller must have zeroed all unused lanes before calling.
[[nodiscard]] inline std::uint32_t
reduce_sum(__m512i v) noexcept
{
    return static_cast<std::uint32_t>(_mm512_reduce_add_epi32(v));
}

} // anonymous namespace

// ============================================================================
//  Kernel 1: compute_region_cost_avx512
// ============================================================================
//
//  Single-table cost estimation. Processes 16 pairs per iteration
//  using the full 512-bit register width (all 16 lanes).
//
//  Returns the total number of bits required to encode `pairs`, or
//  `kImpossibleCost` if any pair cannot be represented.
//

MP3PACKER_TARGET_AVX512
std::size_t
compute_region_cost_avx512(
    std::span<const core::QuantPair> pairs,
    const core::HuffmanTable&        table) noexcept
{
    const std::size_t n = pairs.size();
    if (table.encode.empty()) return kImpossibleCost;
    if (n == 0) return 0;
    if (n > core::kMaxBigValues) return kImpossibleCost;

    const std::size_t grid =
        (static_cast<std::size_t>(table.max_x) + 1u) *
        (static_cast<std::size_t>(table.max_y) + 1u);
    // GDS/Downfall-mitigated gather is slow on Intel; Zen 4/5 gather is
    // microcoded. For grid <= 64 the whole cost table (u16 length|linbits)
    // fits in two ZMM registers: permutex2var_epi16 needs only AVX512BW.
    const bool use_permute = grid <= 64;
    __m512i cost_lo = _mm512_setzero_si512();
    __m512i cost_hi = _mm512_setzero_si512();
    if (use_permute) {
        alignas(64) std::uint16_t c16[64] = {};
        core::detail::pack_cost_table(table, c16, grid);
        cost_lo = _mm512_loadu_si512(c16);
        cost_hi = _mm512_loadu_si512(c16 + 32);
    }

    const __m512i vmax_x = _mm512_set1_epi32(static_cast<int>(table.max_x));
    const __m512i vmax_y = _mm512_set1_epi32(static_cast<int>(table.max_y));
    const __m512i vmul   = _mm512_set1_epi32(static_cast<int>(table.max_y) + 1);
    const __m512i vext   = _mm512_set1_epi32(
        table.linbits > 0 ? ((1 << table.linbits) - 1) : 0);
    const __m512i vlim_x = _mm512_add_epi32(vmax_x, vext);
    const __m512i vlim_y = _mm512_add_epi32(vmax_y, vext);
    const __m512i vzero  = _mm512_setzero_si512();
    const __m512i vone   = _mm512_set1_epi32(1);
    const __m512i byte_mask = _mm512_set1_epi32(0xFF);
    const int* gather_base =
        reinterpret_cast<const int*>(table.encode.data());

    auto lookup = [&](__m512i idx, __mmask16 active) -> __m512i {
        if (use_permute) return permute_cost_lookup(cost_lo, cost_hi, idx);
        const __m512i len_off =
            _mm512_add_epi32(_mm512_slli_epi32(idx, 1), vone);
        return _mm512_mask_i32gather_epi32(vzero, active, len_off, gather_base, 4);
    };

    __m512i acc = _mm512_setzero_si512();
    std::size_t i = 0;
    auto block = [&](__m512i raw16, __mmask16 active) -> bool {
        const __m512i vx = _mm512_srai_epi32(_mm512_slli_epi32(raw16, 16), 16);
        const __m512i vy = _mm512_srai_epi32(raw16, 16);
        const __m512i ax = _mm512_abs_epi32(vx);
        const __m512i ay = _mm512_abs_epi32(vy);
        const __mmask16 x_ok = _mm512_mask_cmp_epu32_mask(
            active, ax, vlim_x, _MM_CMPINT_LE);
        const __mmask16 y_ok = _mm512_mask_cmp_epu32_mask(
            active, ay, vlim_y, _MM_CMPINT_LE);
        if (x_ok != active || y_ok != active) return false;
        const __m512i idx = compute_index(ax, ay, vmul, vmax_x, vmax_y);
        const __m512i packed = lookup(idx, active);
        const __m512i vlength  = _mm512_and_si512(packed, byte_mask);
        const __m512i vlinbits = _mm512_and_si512(
            _mm512_srli_epi32(packed, 8), byte_mask);
        if (_mm512_mask_cmpeq_epi32_mask(active, vlength, vzero) != 0)
            return false;
        const __mmask16 x_nz = _mm512_mask_cmp_epi32_mask(
            active, ax, vzero, _MM_CMPINT_NE);
        const __mmask16 y_nz = _mm512_mask_cmp_epi32_mask(
            active, ay, vzero, _MM_CMPINT_NE);
        const __m512i sum = _mm512_add_epi32(
            _mm512_add_epi32(vlength, vlinbits),
            _mm512_add_epi32(_mm512_maskz_mov_epi32(x_nz, vone),
                             _mm512_maskz_mov_epi32(y_nz, vone)));
        acc = _mm512_add_epi32(acc, _mm512_maskz_mov_epi32(active, sum));
        return true;
    };

    for (; i + 16 <= n; i += 16) {
        const __m512i raw16 = _mm512_loadu_si512(
            reinterpret_cast<const __m512i*>(pairs.data() + i));
        if (!block(raw16, kFull16)) return kImpossibleCost;
    }
    if (i < n) {
        const __mmask16 tail = static_cast<__mmask16>((1u << (n - i)) - 1u);
        const __m512i raw16 = _mm512_maskz_loadu_epi32(
            tail, reinterpret_cast<const int*>(pairs.data() + i));
        if (!block(raw16, tail)) return kImpossibleCost;
    }
    return static_cast<std::size_t>(reduce_sum(acc));
}


// ============================================================================
//  Kernel 2: compute_region_cost_avx512_batch
// ============================================================================
//
//  Evaluates up to 8 tables simultaneously against the same pair set.
//  Shares the pair load, deinterleave, abs, and sign-bit computation
//  across tables.
//
//  Returns the index of the cheapest table, or `core::kInvalidTable` if
//  all candidates are invalid.
//

MP3PACKER_TARGET_AVX512
std::uint8_t
compute_region_cost_avx512_batch(
    std::span<const core::QuantPair>     pairs,
    std::span<const core::HuffmanTable*> tables,
    std::span<std::size_t>               out_costs) noexcept
{
    const std::size_t n = pairs.size();
    const std::size_t m = std::min<std::size_t>(
        {tables.size(), out_costs.size(), kAvx512BatchTables});
    if (m == 0) return core::kInvalidTable;
    if (n == 0) {
        core::detail::init_batch_costs(tables.first(m), out_costs.first(m));
        return core::detail::select_best_batch(out_costs.first(m));
    }
    if (n > core::kMaxBigValues) {
        for (std::size_t t = 0; t < m; ++t) out_costs[t] = kImpossibleCost;
        return core::kInvalidTable;
    }
    core::detail::init_batch_costs(tables.first(m), out_costs.first(m));
    __m512i vmax_x[8]{}, vmax_y[8]{}, vmul[8]{}, vlim_x[8]{}, vlim_y[8]{};
    const int* gbase[8] = {nullptr};
    // vpgatherdd is microcoded on GDS-mitigated Intel and on Zen 4/5.
    // The batch kernel IS the recompressor hot loop (brute_force).
    alignas(64) std::uint16_t cost_tbl[8][64] = {};
    bool use_permute[8] = {};
    __m512i tclo[8]{}, tchi[8]{};   // hoisted permute tables (24/32 ZMM used)
    for (std::size_t t = 0; t < m; ++t) {
        const auto* tbl = tables[t];
        if (tbl == nullptr || tbl->encode.empty()) continue;
        vmax_x[t] = _mm512_set1_epi32(static_cast<int>(tbl->max_x));
        vmax_y[t] = _mm512_set1_epi32(static_cast<int>(tbl->max_y));
        vmul[t]   = _mm512_set1_epi32(static_cast<int>(tbl->max_y) + 1);
        const __m512i e = _mm512_set1_epi32(
            tbl->linbits > 0 ? ((1 << tbl->linbits) - 1) : 0);
        vlim_x[t] = _mm512_add_epi32(vmax_x[t], e);
        vlim_y[t] = _mm512_add_epi32(vmax_y[t], e);
        gbase[t]  = reinterpret_cast<const int*>(tbl->encode.data());
            const std::size_t grid =
                (static_cast<std::size_t>(tbl->max_x) + 1u)
                * (static_cast<std::size_t>(tbl->max_y) + 1u);
            if (grid <= 64) {
                use_permute[t] = true;
                core::detail::pack_cost_table(*tbl, cost_tbl[t], grid);
                tclo[t] = _mm512_load_si512(cost_tbl[t]);
                tchi[t] = _mm512_load_si512(cost_tbl[t] + 32);
            }
    }
    __m512i acc[8]{};
    for (std::size_t t = 0; t < 8; ++t) acc[t] = _mm512_setzero_si512();
    const __m512i vzero = _mm512_setzero_si512();
    const __m512i vone  = _mm512_set1_epi32(1);
    std::size_t i = 0;
    // O(1) liveness: bit t clears when table t becomes impossible.
    std::uint8_t alive = 0;
    for (std::size_t t = 0; t < m; ++t) {
        if (out_costs[t] != kImpossibleCost)
            alive |= static_cast<std::uint8_t>(1u << t);
    }
    auto eval = [&](__m512i raw16, __mmask16 active) {
        // AoS->SoA via shifts (no permutexvar/insert).
        const __m512i vx = _mm512_srai_epi32(_mm512_slli_epi32(raw16, 16), 16);
        const __m512i vy = _mm512_srai_epi32(raw16, 16);
        const __m512i ax = _mm512_abs_epi32(vx);
        const __m512i ay = _mm512_abs_epi32(vy);
        const __mmask16 x_nz = _mm512_mask_cmp_epi32_mask(
            active, ax, vzero, _MM_CMPINT_NE);
        const __mmask16 y_nz = _mm512_mask_cmp_epi32_mask(
            active, ay, vzero, _MM_CMPINT_NE);
        const __m512i signs = _mm512_add_epi32(
            _mm512_maskz_mov_epi32(x_nz, vone),
            _mm512_maskz_mov_epi32(y_nz, vone));
        for (std::size_t t = 0; t < m; ++t) {
// nullptr / empty-encode tables were marked impossible at init.
if (out_costs[t] == kImpossibleCost) continue;
const __mmask16 x_ok = _mm512_mask_cmp_epu32_mask(
                active, ax, vlim_x[t], _MM_CMPINT_LE);
            const __mmask16 y_ok = _mm512_mask_cmp_epu32_mask(
                active, ay, vlim_y[t], _MM_CMPINT_LE);
            if (x_ok != active || y_ok != active) {
out_costs[t] = kImpossibleCost;
            alive &= static_cast<std::uint8_t>(~(1u << t));
continue;
}
            const __m512i idx = compute_index(ax, ay, vmul[t],
                                              vmax_x[t], vmax_y[t]);
            __m512i vlen;
            if (use_permute[t]) {
                vlen = permute_cost_lookup(tclo[t], tchi[t], idx);
            } else {
                const __m512i len_off = _mm512_add_epi32(
                    _mm512_slli_epi32(idx, 1), vone);
                vlen = _mm512_mask_i32gather_epi32(
                    vzero, active, len_off, gbase[t], 4);
            }
            auto [vlength, vlinbits] = split_len_linbits(vlen);
            const __mmask16 bad = _mm512_mask_cmpeq_epi32_mask(
                active, vlength, vzero);
            if (bad != 0) {
out_costs[t] = kImpossibleCost;
            alive &= static_cast<std::uint8_t>(~(1u << t));
continue;
}
            acc[t] = _mm512_add_epi32(acc[t],
                _mm512_add_epi32(_mm512_add_epi32(vlength, vlinbits), signs));
        }
    };
    for (; i + 16 <= n && alive != 0; i += 16) {
        eval(_mm512_loadu_si512(
            reinterpret_cast<const __m512i*>(pairs.data() + i)),
            kFull16);
    }
    // Masked tail: a partial 16-lane block instead of a scalar
    // per-pair loop. Keeps 8..15-pair regions on the vector path.
    if (i < n && alive != 0) {
        const __mmask16 tail =
            static_cast<__mmask16>((1u << (n - i)) - 1u);
        eval(_mm512_maskz_loadu_epi32(tail,
            reinterpret_cast<const int*>(pairs.data() + i)), tail);
        i = n;
    }
    for (std::size_t t = 0; t < m; ++t) {
if (out_costs[t] == kImpossibleCost) continue;
out_costs[t] += static_cast<std::size_t>(reduce_sum(acc[t]));
}
    return core::detail::select_best_batch(out_costs.first(m));
}

// ============================================================================
//  Kernel 3: huffman_decode_big_values_avx512
// ============================================================================
//
//  Decode the `big_values` region using the Huffman table identified by
//  `table_index`.
//
//  Note on SIMD applicability
//  --------------------------
//  Bit-level Huffman decoding is fundamentally *sequential*: the length
//  of each code determines where the next code begins. General-purpose
//  SIMD cannot accelerate the sequential scan. Real speedups require
//  either:
//
//    * A specialized bit-reader that fetches 64+ bits at once and decodes
//      multiple short codes (≤ 6 bits each) per iteration via table
//      lookup — this needs a "multi-symbol" Huffman table that is not
//      part of the ISO standard.
//
//    * Speculative decoding of several candidate codes and selection
//      of the correct one — expensive and only wins for very regular
//      bit patterns.
//
//  Neither technique is applicable to the general MP3 case, where codes
//  vary widely in length. This implementation therefore delegates to the
//  scalar bit-reader, which is already highly optimized (see
//  `huffman.cpp::decode_pair`).
//
//  The function exists to provide a uniform API surface: callers use
//  `simd::dispatch::huffman_decode_big_values(...)` and the dispatch
//  layer transparently picks the best implementation for the CPU.
//

MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(AVX512, avx512)

// ============================================================================
//  Kernel 4: huffman_encode_big_values_avx512
// ============================================================================
//
//  Encode the `big_values` region using the given Huffman table.
//
//  As with decoding, bit-level encoding is inherently sequential: each
//  code must be written to the bitstream before the next can begin.
//  SIMD offers no benefit for the emission phase itself.
//
//  SIMD *is* used for the cost pre-pass — the caller can call
//  `compute_region_cost_avx512` first to determine the exact size of
//  the output buffer, avoiding reallocation.
//
//  The function is provided for API uniformity and simply delegates to
//  the scalar encoder.
//

// huffman_encode_big_values_avx512 is generated by
// MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(AVX512, avx512) above.

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kFull16 == 0xFFFF, "kFull16 must select all 16 lanes");
static_assert(sizeof(core::QuantPair) == 4,
    "QuantPair must be 4 bytes for int16-pair loading");

} // namespace mp3packer::simd