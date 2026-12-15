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
//  The kernels are only called when `simd::detect_isa() == simd::Isa::Avx2`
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
        const __m256i len_off = _mm256_add_epi32(
            _mm256_slli_epi32(idx, 1), vone);

        const __m256i vlen = _mm256_i32gather_epi32(
            gather_base, len_off, 4);

        // ---- 10. Extract length and linbits ------------------------------
        const __m256i vlength  = _mm256_and_si256(vlen, byte_mask);
        const __m256i vlinbits = _mm256_and_si256(
            _mm256_srli_epi32(vlen, 8), byte_mask);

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

    // ---- Fast exits -------------------------------------------------------
    if (m == 0) {
        return core::kInvalidTable;
    }
    if (pairs.size() == 0) {
    for (std::size_t t = 0; t < m; ++t) {
        out_costs[t] = (tables[t] != nullptr && !tables[t]->encode.empty())
            ? 0 : kImpossibleCost;
    }
        for (std::size_t t = 0; t < m; ++t) {
            if (out_costs[t] == 0) return static_cast<std::uint8_t>(t);
        }
        return core::kInvalidTable;
    }
    if (pairs.size() > core::kMaxBigValues) {
        for (std::size_t t = 0; t < m; ++t) out_costs[t] = kImpossibleCost;
        return core::kInvalidTable;
    }

    // ---- Shared pair-processing pass: load/deinterleave/abs/sign -------
    //  Each pair is deinterleaved once; per table only the range-check,
    //  index-mul and gather are performed — this is the main win of
    //  the batch kernel over calling the single-table kernel N times.
    //
    const __m256i vone  = _mm256_set1_epi32(1);
    const __m256i byte_mask = _mm256_set1_epi32(0xFF);

    // Initialize out_costs so null / empty-encode tables are
    // rejected uniformly, matching AVX-512 and SSE4.1 kernels.
    for (std::size_t t = 0; t < m; ++t) {
        out_costs[t] = (tables[t] != nullptr
                        && !tables[t]->encode.empty())
                           ? 0 : kImpossibleCost;
    }

    __m256i acc[kAvx2BatchTables];
    for (std::size_t t = 0; t < kAvx2BatchTables; ++t) {
        acc[t] = _mm256_setzero_si256();
    }
    // Per-table constants hoisted out of the pair loop: they are
    // loop-invariant, and recomputing six broadcasts per table per
    // 8-pair block wasted issue slots and register pressure.
    __m256i tmax_x[kAvx2BatchTables]{}, tmax_y[kAvx2BatchTables]{};
    __m256i tmul[kAvx2BatchTables]{}, tlim_x[kAvx2BatchTables]{},
            tlim_y[kAvx2BatchTables]{};
    const int* tbase[kAvx2BatchTables] = {nullptr};
    for (std::size_t t = 0; t < m; ++t) {
        const auto* tbl = tables[t];
        if (tbl == nullptr || tbl->encode.empty()) continue;
        tmax_x[t] = _mm256_set1_epi32(static_cast<int>(tbl->max_x));
        tmax_y[t] = _mm256_set1_epi32(static_cast<int>(tbl->max_y));
        tmul[t]   = _mm256_set1_epi32(static_cast<int>(tbl->max_y) + 1);
        const __m256i e = _mm256_set1_epi32(
            tbl->linbits > 0 ? ((1 << tbl->linbits) - 1) : 0);
        tlim_x[t] = _mm256_add_epi32(tmax_x[t], e);
        tlim_y[t] = _mm256_add_epi32(tmax_y[t], e);
        tbase[t]  = reinterpret_cast<const int*>(tbl->encode.data());
    }


    std::size_t i = 0;
    const std::size_t n = pairs.size();

    for (; i + 8 <= n; i += 8) {
        {   // stop as soon as every table is impossible.
                bool any_active = false;
                for (std::size_t t = 0; t < m; ++t)
                    if (out_costs[t] != kImpossibleCost) { any_active = true; break; }
                if (!any_active) break;
            }
        // ---- Общий load + deinterleave + abs --------------------------
        const __m256i raw16 = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(pairs.data() + i));
        const __m256i vx =
            _mm256_srai_epi32(_mm256_slli_epi32(raw16, 16), 16);
        const __m256i vy = _mm256_srai_epi32(raw16, 16);
        const __m256i ax = _mm256_abs_epi32(vx);
        const __m256i ay = _mm256_abs_epi32(vy);
        const __m256i signs = _mm256_add_epi32(sign_bits(ax), sign_bits(ay));

        // ---- Per-table evaluation ------------------------------------
        for (std::size_t t = 0; t < m; ++t) {
            if (tables[t] == nullptr || tables[t]->encode.empty()) continue;
            if (out_costs[t] == kImpossibleCost) continue;

            if (!range_ok(ax, ay, tlim_x[t], tlim_y[t])) {
                out_costs[t] = kImpossibleCost;
                continue;
            }
            const __m256i idx = _mm256_add_epi32(
                _mm256_mullo_epi32(_mm256_min_epi32(ax, tmax_x[t]), tmul[t]),
                _mm256_min_epi32(ay, tmax_y[t]));
            const __m256i len_off = _mm256_add_epi32(
                _mm256_slli_epi32(idx, 1), vone);
            const __m256i vlen = _mm256_i32gather_epi32(
                tbase[t], len_off, 4);

            const __m256i vlength  = _mm256_and_si256(vlen, byte_mask);
            const __m256i vlinbits = _mm256_and_si256(
                _mm256_srli_epi32(vlen, 8), byte_mask);

            if (has_invalid_entry(vlength)) {
                out_costs[t] = kImpossibleCost;
                continue;
            }

            const __m256i sum = _mm256_add_epi32(
                _mm256_add_epi32(vlength, vlinbits), signs);
            acc[t] = _mm256_add_epi32(acc[t], sum);
        }
    }

    // ---- Scalar tail --------------------------------------------------
    for (; i < n; ++i) {
        for (std::size_t t = 0; t < m; ++t) {
            if (tables[t] == nullptr || tables[t]->encode.empty()) continue;
            if (out_costs[t] == kImpossibleCost) continue;
            const std::size_t c = core::bit_cost(*tables[t], pairs[i]);
            if (c == kImpossibleCost) out_costs[t] = kImpossibleCost;
            else out_costs[t] += c;
        }
    }

    // ---- Свёртка аккумуляторов ---------------------------------------
    for (std::size_t t = 0; t < m; ++t) {
        if (tables[t] == nullptr || tables[t]->encode.empty()) continue;
        if (out_costs[t] == kImpossibleCost) continue;
        out_costs[t] += hsum_epi32(acc[t]);
    }

    // ---- Find the cheapest table -------------------------------------
    std::uint8_t best_idx = core::kInvalidTable;
    std::size_t  best_cost = kImpossibleCost;
    for (std::size_t t = 0; t < m; ++t) {
        if (out_costs[t] < best_cost) {
            best_cost = out_costs[t];
            best_idx  = static_cast<std::uint8_t>(t);
        }
    }
    return best_idx;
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
//  `dispatch_avx2::huffman_decode_big_values(...)` and the dispatch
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