// ============================================================================
//  mp3packercpp — AVX2 kernels for Huffman coding
//  ---------------------------------------------------------------------------
//  This translation unit implements the four AVX2 kernels declared in
//  `simd/huffman_avx2.hpp`:
//
//      compute_region_cost_avx2()
//      compute_region_cost_avx2_batch()
//      huffman_decode_big_values_avx2()
//      huffman_encode_big_values_avx2()
//
//  Build configuration
//  -------------------
//  This file is compiled with `-mavx2 -mfma` via per-source COMPILE_OPTIONS
//  in CMakeLists.txt. The entry points are additionally annotated with
//  `MP3PACKER_TARGET_AVX2` (= `__attribute__((target("avx2,fma")))`) so
//  that the project can be built without global AVX2 flags and still
//  compile this file (though it would be excluded at link time via
//  `HEADER_FILE_ONLY`).
//
//  Runtime safety
//  --------------
//  The kernels are only called when `simd::detect_isa() >= simd::Isa::Avx2` (cascading dispatch)
//  (see `huffman_avx2.hpp` for the dispatch wrappers that enforce this).
//  On CPUs with AVX-512, the AVX-512 kernels in `huffman_avx512.cpp` are
//  preferred and this file is not consulted.
//
//  Algorithm summary
//  -----------------
//  The cost-estimation kernel processes 8 QuantPairs per iteration using
//  256-bit registers. The structure of each iteration is:
//
//      1. Load 16 int16 (8 QuantPairs) = 256 bits.
//      2. Split into two 128-bit halves; each half holds 4 pairs.
//      3. Convert each half int16 → int32 via `vpmovsxwd`
//         → two __m256i registers with 4 pairs each.
//      4. Deinterleave each register: [x0,y0,...,x3,y3] → [x0..x3,y0..y3]
//         via `vpermd`.
//      5. Combine the low halves (x's) into one __m256i of 8 int32.
//         Combine the high halves (y's) similarly.
//      6. Compute |x| and |y| via `vpabsd`.
//      7. Range-check via `vpcmpgtd` + `vpmovmskb` (no mask registers).
//      8. Compute flat index = |x| * (max_y + 1) + |y| via `vpmulld` +
//         `vpaddd`.
//      9. Gather encode entries via `vpgatherdd` (no mask; idx for all
//         8 lanes is valid because we already checked bounds).
//     10. Extract length + linbits.
//     11. Sum length + linbits + sign bits.
//     12. Horizontal reduce via `vphaddd` (two stages).
//
//  The batch kernel evaluates up to 4 tables sequentially per pair-set
//  load (AVX2 has only 16 vector registers, so 4 is the practical limit
//  before spilling).
//
//  References
//  ----------
//    - Intel 64 and IA-32 Architectures Optimization Reference Manual
//    - Intel Intrinsics Guide (https://software.intel.com/sites/landingpage/IntrinsicsGuide/)
//    - ISO/IEC 11172-3, Table B.7 (Huffman tables)
//
//  License: MIT
// ============================================================================

#include "simd/huffman_avx2.hpp"

// ---------------------------------------------------------------------------
//  Compile-time guard
// ---------------------------------------------------------------------------
//
//  In the CMake build, this file is excluded when AVX2 is not enabled
//  (via `set_source_files_properties(... HEADER_FILE_ONLY TRUE)`). The
//  guard below catches misuse when the file is included directly.
//

#if !MP3PACKER_HAS_AVX2_KERNELS
#  error "huffman_avx2.cpp requires MP3PACKER_HAS_AVX2_KERNELS"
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

// ---------------------------------------------------------------------------
//  Horizontal sum for __m256i (8 × int32)
// ---------------------------------------------------------------------------
//
//  AVX2 has no `_mm256_reduce_add_epi32` — that intrinsic is AVX-512-only.
//  We implement it manually:
//
//    1. Split v into two 128-bit halves.
//    2. Add them: low + high → 4 × int32.
//    3. `_mm_hadd_epi32(a, a)` twice to sum 4 → 2 → 1.
//    4. Extract the low 32-bit lane.
//
//  Total cost: ~6 cycles latency. This is called once per 8 pairs, so its
//  cost is amortized well.
//

[[nodiscard]] inline std::uint32_t
hsum_epi32(__m256i v) noexcept
{
    const __m128i lo = _mm256_castsi256_si128(v);
    const __m128i hi = _mm256_extracti128_si256(v, 1);
    __m128i s = _mm_add_epi32(lo, hi);
        s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(1, 0, 3, 2)));
        s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(2, 3, 0, 1)));
        return static_cast<std::uint32_t>(_mm_cvtsi128_si32(s));
}


// Cost lookup from two register-resident u16 tables (grid <= 32).
// ONE implementation shared by the single-table and batch kernels.
[[nodiscard]] inline __m256i
permute_cost_lookup(__m256i lo, __m256i hi, __m256i idx,
                    __m256i vone) noexcept
{
    const __m256i half = _mm256_srli_epi32(idx, 1);
    const __m256i sel_lo = _mm256_permutevar8x32_epi32(lo, half);
    const __m256i sel_hi = _mm256_permutevar8x32_epi32(hi, half);
    const __m256i pick_hi = _mm256_cmpgt_epi32(idx, _mm256_set1_epi32(15));
    const __m256i sel = _mm256_blendv_epi8(sel_lo, sel_hi, pick_hi);
    const __m256i shift = _mm256_slli_epi32(_mm256_and_si256(idx, vone), 4);
    return _mm256_and_si256(_mm256_srlv_epi32(sel, shift),
                            _mm256_set1_epi32(0xFFFF));
}

// ---------------------------------------------------------------------------
//  Range check (signed)
// ---------------------------------------------------------------------------
//
//  AVX2 has no mask registers, so we emulate the range check with
//  `vpcmpgtd` + `vpmovmskb`:
//
//    bad = (ax > max_x) | (ay > max_y)
//
//  After `vpabsd` all values are non-negative, so signed comparison is
//  correct. Returns true iff every lane is in range.
//

[[nodiscard]] inline bool
range_ok(__m256i ax, __m256i ay,
         __m256i vmax_x, __m256i vmax_y) noexcept
{
    const __m256i x_bad = _mm256_cmpgt_epi32(ax, vmax_x);
    const __m256i y_bad = _mm256_cmpgt_epi32(ay, vmax_y);
    const __m256i any_bad = _mm256_or_si256(x_bad, y_bad);
    return _mm256_movemask_epi8(any_bad) == 0;
}

// ---------------------------------------------------------------------------
//  Invalid-entry check
// ---------------------------------------------------------------------------
//
//  A `length == 0` in the gathered encode entry means the pair cannot be
//  represented by this table (the entry is unused / reserved).
//

[[nodiscard]] inline bool
has_invalid_entry(__m256i vlength) noexcept
{
    const __m256i zero = _mm256_setzero_si256();
    const __m256i eq_zero = _mm256_cmpeq_epi32(vlength, zero);
    return _mm256_movemask_epi8(eq_zero) != 0;
}

// ---------------------------------------------------------------------------
//  Sign-bit computation
// ---------------------------------------------------------------------------
//
//  sign(v) = 1 if v != 0, else 0. We use `vpcmpgtd(v, 0)` which returns
//  0xFFFFFFFF for lanes where v > 0 (all values are non-negative after
//  abs), then mask with 1.
//

[[nodiscard]] inline __m256i
sign_bits(__m256i v) noexcept
{
    const __m256i zero = _mm256_setzero_si256();
    const __m256i one  = _mm256_set1_epi32(1);
    return _mm256_and_si256(_mm256_cmpgt_epi32(v, zero), one);
}

} // anonymous namespace

// ============================================================================
//  Kernel 1: compute_region_cost_avx2
// ============================================================================
//
//  Single-table cost estimation. Processes 8 pairs per iteration using
//  256-bit registers.
//
//  Returns the total number of bits required to encode `pairs`, or
//  `kImpossibleCost` if any pair cannot be represented.
//

MP3PACKER_TARGET_AVX2
std::size_t
compute_region_cost_avx2(
    std::span<const core::QuantPair> pairs,
    const core::HuffmanTable&        table) noexcept
{
    const std::size_t n = pairs.size();

    // ---- Fast exits -------------------------------------------------------
    // Reject absent encode tables before the empty-input fast exit so
    // every ISA agrees with compute_region_cost_scalar().
    if (table.encode.empty()) {
        return kImpossibleCost;
    }
    if (n == 0) {
        return 0;
    }
    if (n > core::kMaxBigValues) {
        return kImpossibleCost;
    }

    // ---- Broadcast table constants ----------------------------------------
    const __m256i vmax_x    = _mm256_set1_epi32(static_cast<int>(table.max_x));
    const __m256i vmax_y    = _mm256_set1_epi32(static_cast<int>(table.max_y));
    const __m256i vmul      = _mm256_set1_epi32(
        static_cast<int>(table.max_y) + 1);
    const __m256i vext      = _mm256_set1_epi32(
        table.linbits > 0 ? ((1 << table.linbits) - 1) : 0);
    const __m256i vlim_x    = _mm256_add_epi32(vmax_x, vext);
    const __m256i vlim_y    = _mm256_add_epi32(vmax_y, vext);
    const __m256i vone      = _mm256_set1_epi32(1);
    const __m256i byte_mask = _mm256_set1_epi32(0xFF);
    // Base pointer for gathering encode entries: reinterpret the
    // HuffmanEncodeEntry array as an int array (each 8-byte entry = 2 ints).
    const int* gather_base =
        reinterpret_cast<const int*>(table.encode.data());
    // Register-resident cost table for small grids (tables 0,1,2,3,5,6):
    // 32 x u16 = 2 YMM; permutevar8x32 + srlv replaces GDS-slowed gather.
    const std::size_t grid =
        (static_cast<std::size_t>(table.max_x) + 1u) *
        (static_cast<std::size_t>(table.max_y) + 1u);
    const bool use_permute = grid <= 32;
    __m256i cost_lo = _mm256_setzero_si256();
    __m256i cost_hi = _mm256_setzero_si256();
    if (use_permute) {
        alignas(32) std::uint16_t c16[32] = {};
        core::detail::pack_cost_table(table, c16, grid);
        cost_lo = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(c16));
        cost_hi = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(c16 + 16));
    }
    std::size_t total_bits = 0;
    __m256i acc = _mm256_setzero_si256();
    std::size_t i = 0;

    // ---- Vectorized main loop (8 pairs per iteration) ---------------------
    for (; i + 8 <= n; i += 8) {
        // ---- 1. Load 16 int16 = 8 QuantPairs = 256 bits -------------------
        const __m256i raw16 = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(pairs.data() + i));

        // AoS->SoA via shifts (no permute/extract/insert).
        const __m256i vx = _mm256_srai_epi32(_mm256_slli_epi32(raw16, 16), 16);
        const __m256i vy = _mm256_srai_epi32(raw16, 16);

        // ---- 6. Absolute values ------------------------------------------
        const __m256i ax = _mm256_abs_epi32(vx);
        const __m256i ay = _mm256_abs_epi32(vy);

        // ---- 7. Range check ----------------------------------------------
        if (!range_ok(ax, ay, vlim_x, vlim_y)) {
            return kImpossibleCost;
        }

        // ---- 8. Compute flat index ---------------------------------------
        const __m256i idx = _mm256_add_epi32(
            _mm256_mullo_epi32(_mm256_min_epi32(ax, vmax_x), vmul),
            _mm256_min_epi32(ay, vmax_y));

        // ---- 9. Gather length+linbits field ------------------------------
        //   Each encode entry occupies 2 ints: [code][length|linbits|pad].
        //   We want the second int → offset = idx * 2 + 1.
        __m256i vpacked;
        if (use_permute) {
            vpacked = permute_cost_lookup(cost_lo, cost_hi, idx, vone);
        } else {
            const __m256i len_off = _mm256_add_epi32(_mm256_slli_epi32(idx, 1), vone);
            vpacked = _mm256_i32gather_epi32(gather_base, len_off, 4);
        }
        const __m256i vlength  = _mm256_and_si256(vpacked, byte_mask);
        const __m256i vlinbits = _mm256_and_si256(
            _mm256_srli_epi32(vpacked, 8), byte_mask);

        // ---- 11. Invalid entry check -------------------------------------
        if (has_invalid_entry(vlength)) {
            return kImpossibleCost;
        }

        // ---- 12. Sign bits -----------------------------------------------
        const __m256i x_sign = sign_bits(ax);
        const __m256i y_sign = sign_bits(ay);

        // ---- 13. Combine: length + linbits + x_sign + y_sign -------------
        const __m256i sum = _mm256_add_epi32(
            _mm256_add_epi32(vlength, vlinbits),
            _mm256_add_epi32(x_sign, y_sign));

        // ---- 14. Horizontal reduce ---------------------------------------
        acc = _mm256_add_epi32(acc, sum);
    }

    total_bits += hsum_epi32(acc);
    // ---- Scalar tail ------------------------------------------------------
    for (; i < n; ++i) {
        const std::size_t c = core::bit_cost(table, pairs[i]);
        if (c == kImpossibleCost) {
            return kImpossibleCost;
        }
        total_bits += c;
    }

    return total_bits;
}

// ============================================================================
//  Kernel 2: compute_region_cost_avx2_batch
// ============================================================================
//
//  Evaluates up to 4 tables against the same pair set. Each table is
//  processed in its own pass over the pairs — this keeps register
//  pressure manageable (AVX2 has only 16 vector registers).
//
//  Returns the index of the cheapest table, or `core::kInvalidTable` if
//  all candidates are invalid.
//

MP3PACKER_TARGET_AVX2
std::uint8_t
compute_region_cost_avx2_batch(
std::span<const core::QuantPair>     pairs,
std::span<const core::HuffmanTable*> tables,
std::span<std::size_t>               out_costs) noexcept
{
const std::size_t m = std::min<std::size_t>(
{tables.size(), out_costs.size(), kAvx2BatchTables});
if (m == 0) {
return core::kInvalidTable;
}
if (pairs.size() == 0) {
core::detail::init_batch_costs(tables.first(m), out_costs.first(m));
return core::detail::select_best_batch(out_costs.first(m));
}
if (pairs.size() > core::kMaxBigValues) {
for (std::size_t t = 0; t < m; ++t) out_costs[t] = kImpossibleCost;
return core::kInvalidTable;
}
core::detail::init_batch_costs(tables.first(m), out_costs.first(m));
const std::size_t n = pairs.size();
const __m256i vone      = _mm256_set1_epi32(1);
const __m256i byte_mask = _mm256_set1_epi32(0xFF);
// Tables are evaluated in groups of two (the SSE4.1 pattern):
// 2 cost tables (4 YMM) + 2 accumulators + 2x5 constants + the
// shared pair registers fit the 16-register AVX2 file, so the
// cost tables are loaded ONCE per group instead of every block.
constexpr std::size_t kGroup = 2;
for (std::size_t g = 0; g < m; g += kGroup) {
const std::size_t gn = std::min(kGroup, m - g);
__m256i tmax_x[kGroup]{}, tmax_y[kGroup]{}, tmul[kGroup]{};
__m256i tlim_x[kGroup]{}, tlim_y[kGroup]{};
__m256i clo[kGroup]{}, chi[kGroup]{};
bool use_permute[kGroup]{};
bool active[kGroup]{};
const int* tbase[kGroup] = {nullptr};
__m256i acc[kGroup]{};
for (std::size_t t = 0; t < gn; ++t) {
const auto* tbl = tables[g + t];
active[t] = (out_costs[g + t] != kImpossibleCost);
acc[t] = _mm256_setzero_si256();
if (!active[t]) continue;
tmax_x[t] = _mm256_set1_epi32(static_cast<int>(tbl->max_x));
tmax_y[t] = _mm256_set1_epi32(static_cast<int>(tbl->max_y));
tmul[t]   = _mm256_set1_epi32(static_cast<int>(tbl->max_y) + 1);
const __m256i e = _mm256_set1_epi32(
tbl->linbits > 0 ? ((1 << tbl->linbits) - 1) : 0);
tlim_x[t] = _mm256_add_epi32(tmax_x[t], e);
tlim_y[t] = _mm256_add_epi32(tmax_y[t], e);
tbase[t]  = reinterpret_cast<const int*>(tbl->encode.data());
const std::size_t grid =
(static_cast<std::size_t>(tbl->max_x) + 1u)
* (static_cast<std::size_t>(tbl->max_y) + 1u);
if (grid <= 32) {
use_permute[t] = true;
alignas(32) std::uint16_t c16[32] = {};
core::detail::pack_cost_table(*tbl, c16, grid);
clo[t] = _mm256_load_si256(reinterpret_cast<const __m256i*>(c16));
chi[t] = _mm256_load_si256(reinterpret_cast<const __m256i*>(c16 + 16));
}
}
std::size_t i = 0;
for (; i + 8 <= n; i += 8) {
bool any = false;
for (std::size_t t = 0; t < gn; ++t) any |= active[t];
if (!any) break;
const __m256i raw16 = _mm256_loadu_si256(
reinterpret_cast<const __m256i*>(pairs.data() + i));
const __m256i vx = _mm256_srai_epi32(_mm256_slli_epi32(raw16, 16), 16);
const __m256i vy = _mm256_srai_epi32(raw16, 16);
const __m256i ax = _mm256_abs_epi32(vx);
const __m256i ay = _mm256_abs_epi32(vy);
const __m256i signs = _mm256_add_epi32(sign_bits(ax), sign_bits(ay));
for (std::size_t t = 0; t < gn; ++t) {
if (!active[t]) continue;
if (!range_ok(ax, ay, tlim_x[t], tlim_y[t])) {
out_costs[g + t] = kImpossibleCost;
active[t] = false;
continue;
}
const __m256i idx = _mm256_add_epi32(
_mm256_mullo_epi32(_mm256_min_epi32(ax, tmax_x[t]), tmul[t]),
_mm256_min_epi32(ay, tmax_y[t]));
__m256i vlen;
if (use_permute[t]) {
vlen = permute_cost_lookup(clo[t], chi[t], idx, vone);
} else {
const __m256i len_off = _mm256_add_epi32(
_mm256_slli_epi32(idx, 1), vone);
vlen = _mm256_i32gather_epi32(tbase[t], len_off, 4);
}
const __m256i vlength  = _mm256_and_si256(vlen, byte_mask);
const __m256i vlinbits = _mm256_and_si256(
_mm256_srli_epi32(vlen, 8), byte_mask);
if (has_invalid_entry(vlength)) {
out_costs[g + t] = kImpossibleCost;
active[t] = false;
continue;
}
acc[t] = _mm256_add_epi32(acc[t], _mm256_add_epi32(
_mm256_add_epi32(vlength, vlinbits), signs));
}
}
for (; i < n; ++i) {
for (std::size_t t = 0; t < gn; ++t) {
if (!active[t]) continue;
const std::size_t c = core::bit_cost(*tables[g + t], pairs[i]);
if (c == kImpossibleCost) {
out_costs[g + t] = kImpossibleCost;
active[t] = false;
} else {
out_costs[g + t] += c;
}
}
}
for (std::size_t t = 0; t < gn; ++t) {
if (!active[t]) continue;
out_costs[g + t] += hsum_epi32(acc[t]);
}
}
return core::detail::select_best_batch(out_costs.first(m));
}

// ============================================================================
//  Kernel 3: huffman_decode_big_values_avx2
// ============================================================================
//
//  Decode the `big_values` region using the Huffman table identified by
//  `table_index`.
//
//  Note on SIMD applicability
//  --------------------------
//  Bit-level Huffman decoding is fundamentally *sequential*: the length
//  of each code determines where the next code begins. General-purpose
//  SIMD cannot accelerate the sequential scan. Real speedups require a
//  specialized multi-symbol Huffman table (not part of the ISO standard)
//  that decodes multiple short codes per lookup.
//
//  This implementation therefore delegates to the scalar bit-reader,
//  which is already highly optimized (see `huffman.cpp::decode_pair`).
//  The function exists to provide a uniform API surface: callers use
//  `dispatch::avx2::huffman_decode_big_values(...)` and the dispatch
//  layer transparently picks the best implementation for the CPU.
//

MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(AVX2, avx2)

// ============================================================================
//  Kernel 4: huffman_encode_big_values_avx2
// ============================================================================
//
//  Encode the `big_values` region using the given Huffman table.
//
//  As with decoding, bit-level encoding is inherently sequential: each
//  code must be written to the bitstream before the next can begin.
//  SIMD offers no benefit for the emission phase itself.
//
//  SIMD *is* used for the cost pre-pass — the caller can call
//  `compute_region_cost_avx2` first to determine the exact size of the
//  output buffer, avoiding reallocation.
//

// huffman_encode_big_values_avx2 is generated by
// MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(AVX2, avx2) above.

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kAvx2BatchPairs == 8,
    "AVX2 batch size must be 8 pairs per iteration");

static_assert(sizeof(core::QuantPair) == 4,
    "QuantPair must be 4 bytes for int16-pair loading");

static_assert(static_cast<int>(core::kMaxBigValues) < (1 << 9),
    "kMaxBigValues must fit in a 9-bit field (big_values is 9 bits)");

} // namespace mp3packer::simd