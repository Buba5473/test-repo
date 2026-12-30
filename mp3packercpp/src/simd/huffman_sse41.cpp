// ============================================================================
//  mp3packercpp — SSE4.1 kernels for Huffman coding
//  ---------------------------------------------------------------------------
//  This translation unit implements the four SSE4.1 kernels declared in
//  `simd/huffman_sse41.hpp`:
//
//      compute_region_cost_sse41()
//      compute_region_cost_sse41_batch()
//      huffman_decode_big_values_sse41()
//      huffman_encode_big_values_sse41()
//
//  Build configuration
//  -------------------
//  This file is compiled with `-msse4.1 -mno-avx` via per-source COMPILE_OPTIONS
//  in CMakeLists.txt. The entry points are additionally annotated with
//  `MP3PACKER_TARGET_SSE41` (= `__attribute__((target("sse4.1,ssse3")))`)
//  so that the project can be built without global SSE4.1 flags.
//
//  Runtime safety
//  --------------
//  The kernels are only called when `simd::detect_isa() >= simd::Isa::Sse41` (cascading dispatch).
//  On CPUs with AVX2 or AVX-512, the AVX2 / AVX-512 kernels are preferred
//  and this file is not consulted.
//
//  Algorithm summary
//  -----------------
//  The cost-estimation kernel processes 4 QuantPairs per iteration using
//  128-bit registers. The structure of each iteration:
//
//      1. Load 8 int16 (4 QuantPairs = 16 bytes) = one XMM register.
//      2. Sign-extend low  4 int16 → int32 [x0,y0,x1,y1]  (SSE4.1 `pmovsxwd`).
//      3. Sign-extend high 4 int16 → int32 [x2,y2,x3,y3]  (`psrldq` + `pmovsxwd`).
//      4. Deinterleave each register via `_mm_shuffle_epi32`:
//           [x0,y0,x1,y1] → [x0,x1,y0,y1]
//           [x2,y2,x3,y3] → [x2,x3,y2,y3]
//      5. Combine via `_mm_unpacklo_epi64` / `_mm_unpackhi_epi64`:
//           vx = [x0,x1,x2,x3]
//           vy = [y0,y1,y2,y3]
//      6. Absolute values via `_mm_abs_epi32` (SSSE3).
//      7. Range check via `_mm_cmpgt_epi32` + `_mm_movemask_ps`.
//      8. Flat index = |x| * (max_y + 1) + |y| via `_mm_mullo_epi32` (SSE4.1).
//      9. Store indices to a stack array and perform 4 scalar lookups.
//         **SSE4.1 has no gather instruction.** This is the fundamental
//         limitation of the SSE4.1 path — see the header for details.
//     10. Accumulate per-lane costs.
//
//  Why SSE4.1 still wins over scalar
//  ---------------------------------
//  Even with scalar lookups, SSE4.1 provides:
//    * A single 128-bit load per 4 pairs (vs. 8 individual loads).
//    * Parallel sign-extension and deinterleave.
//    * Parallel abs / range-check / index-mul.
//    * Compile-time-known fixed layout for the scalar lookup loop.
//
//  In practice the SSE4.1 kernel achieves ~2–3× over fully scalar code,
//  which is significant given the size of MP3 libraries in the wild.
//
//  Batch kernel
//  ------------
//  The batch kernel evaluates up to 2 tables against the same pair set,
//  *sharing* the expensive pair-processing steps (load, sign-extend,
//  deinterleave, abs, sign-bit computation) across tables. SSE4.1 has only
//  16 XMM registers and no YMM/ZMM aliases, so the table count is limited
//  to 2 — larger batches spill registers and lose the SIMD advantage.
//
//  References
//  ----------
//    - Intel 64 and IA-32 Architectures Optimization Reference Manual
//    - Intel Intrinsics Guide (https://software.intel.com/sites/landingpage/IntrinsicsGuide/)
//    - ISO/IEC 11172-3, Table B.7 (Huffman tables)
//
//  License: MIT
// ============================================================================

#include "simd/huffman_sse41.hpp"

// ---------------------------------------------------------------------------
//  Compile-time guard
// ---------------------------------------------------------------------------

#if !MP3PACKER_HAS_SSE41_KERNELS
#  error "huffman_sse41.cpp requires MP3PACKER_HAS_SSE41_KERNELS"
#endif

// ---------------------------------------------------------------------------
//  Intrinsics
// ---------------------------------------------------------------------------
//
//  <immintrin.h> pulls in all x86 SIMD headers. It must be included *after*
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
//  Horizontal sum for __m128i (4 × int32)
// ---------------------------------------------------------------------------
//
//  SSE4.1 has no `_mm_reduce_add_epi32` (that's AVX-512-only), and no
//  `_mm256_reduce_add_epi32` (AVX2-only). We use the classic `_mm_hadd_epi32`
//  (SSSE3) twice:
//
//      [a0, a1, a2, a3] → hadd → [a0+a1, a2+a3, a0+a1, a2+a3]
//                       → hadd → [sum, sum, sum, sum]
//
//  Then extract the low 32-bit lane.
//

[[nodiscard]] inline std::uint32_t
hsum_epi32(__m128i v) noexcept
{
    __m128i s = _mm_add_epi32(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 0, 3, 2)));
        s = _mm_add_epi32(s, _mm_shuffle_epi32(s, _MM_SHUFFLE(2, 3, 0, 1)));
        return static_cast<std::uint32_t>(_mm_cvtsi128_si32(s));
}
// ---------------------------------------------------------------------------
//  AoS -> SoA helper
// ---------------------------------------------------------------------------
//
//  4 QuantPairs come from one 128-bit load: the low int16 half of
//  each 32-bit lane is x, the high half is y. Two shifts recover
//  both (see load_deinterleave_4pairs below); no shuffle/unpack
//  stage exists.
//
struct DeinterleavedXY {
    __m128i x;
    __m128i y;
};


// ---------------------------------------------------------------------------
//  Load + sign-extend + deinterleave for 4 pairs
// ---------------------------------------------------------------------------
//
//  Encapsulates steps 1–5 of the per-iteration pipeline:
//
//      raw16 = load 16 bytes (4 QuantPairs, 8 int16)
//      xy_lo = sign-extend low  4 int16 → int32  [x0,y0,x1,y1]
//      xy_hi = sign-extend high 4 int16 → int32  [x2,y2,x3,y3]
//      (vx, vy) = deinterleave(xy_lo, xy_hi)
//
//  We assume `pairs_ptr` points to at least 4 valid QuantPair entries.
//  `_mm_loadu_si128` handles unaligned access.
//

[[nodiscard]] inline DeinterleavedXY
load_deinterleave_4pairs(const core::QuantPair* pairs_ptr) noexcept
{
    const __m128i raw16 = _mm_loadu_si128(
        reinterpret_cast<const __m128i*>(pairs_ptr));

    // sign-extend halves via shifts (no shuffle/unpack).
        DeinterleavedXY out;
        out.x = _mm_srai_epi32(_mm_slli_epi32(raw16, 16), 16);
        out.y = _mm_srai_epi32(raw16, 16);
        return out;
}

// ---------------------------------------------------------------------------
//  Range check (signed)
// ---------------------------------------------------------------------------
//
//  After `_mm_abs_epi32` all values are non-negative, so signed comparison
//  is correct. `_mm_cmpgt_epi32` produces 0xFFFFFFFF per offending lane;
//  `_mm_movemask_ps` (viewed as floats) collects the sign bits of each
//  32-bit lane into a 4-bit mask.
//
//  Returns true iff every lane is in range.
//

[[nodiscard]] inline bool
range_ok(__m128i ax, __m128i ay,
         __m128i vmax_x, __m128i vmax_y) noexcept
{
    const __m128i x_bad = _mm_cmpgt_epi32(ax, vmax_x);
    const __m128i y_bad = _mm_cmpgt_epi32(ay, vmax_y);
    const __m128i any_bad = _mm_or_si128(x_bad, y_bad);
    return _mm_movemask_ps(_mm_castsi128_ps(any_bad)) == 0;
}

// ---------------------------------------------------------------------------
//  Sign-bit computation
// ---------------------------------------------------------------------------
//
//  sign(v) = 1 if v != 0, else 0. After `_mm_abs_epi32`, all values are
//  non-negative, so `_mm_cmpgt_epi32(v, 0)` returns 0xFFFFFFFF for non-zero
//  lanes. Mask with 1 to get 0/1 per lane.
//

[[nodiscard]] inline __m128i
sign_bits(__m128i v) noexcept
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i one  = _mm_set1_epi32(1);
    return _mm_and_si128(_mm_cmpgt_epi32(v, zero), one);
}

// ---------------------------------------------------------------------------
//  Scalar gather for 4 lanes
// ---------------------------------------------------------------------------
//
//  SSE4.1 has no gather instruction, so we spill the index vector to a
//  stack array and perform 4 scalar lookups. This is the fundamental cost
//  of the SSE4.1 path.
//
//  Given the index vector (4 × int32), we compute per-lane:
//      length_i   = table.encode[idx_i].length
//      linbits_i  = table.encode[idx_i].linbits
//
//  Returns `ok = false` if any lane has an invalid (length == 0) entry.
//
//  On success, `length` and `linbits` are `__m128i` with 4 × int32 lanes,
//  each holding the corresponding uint8 value (zero-extended).
//

struct GatheredLenLinbits {
    __m128i length;    // 4 × int32, each holding the uint8 length
    __m128i linbits;   // 4 × int32, each holding the uint8 linbits
    bool    ok;
};

[[nodiscard]] inline GatheredLenLinbits
scalar_gather_4(const core::HuffmanEncodeEntry* encode,
                __m128i                         idx_vec) noexcept
{
    alignas(16) std::uint32_t idx_arr[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(idx_arr), idx_vec);

    alignas(16) std::uint32_t len_arr[4]     = {0, 0, 0, 0};
    alignas(16) std::uint32_t linbits_arr[4] = {0, 0, 0, 0};

    for (int i = 0; i < 4; ++i) {
        const core::HuffmanEncodeEntry& e = encode[idx_arr[i]];
        if (e.length == 0) {
            return GatheredLenLinbits{
                _mm_setzero_si128(), _mm_setzero_si128(), false};
        }
        len_arr[i]     = e.length;
        linbits_arr[i] = e.linbits;
    }

    GatheredLenLinbits out;
    out.length  = _mm_load_si128(reinterpret_cast<const __m128i*>(len_arr));
    out.linbits = _mm_load_si128(reinterpret_cast<const __m128i*>(linbits_arr));
    out.ok      = true;
    return out;
}

} // anonymous namespace

// ============================================================================
//  Kernel 1: compute_region_cost_sse41
// ============================================================================
//
//  Single-table cost estimation. Processes 4 pairs per iteration.
//
//  Returns the total number of bits required to encode `pairs`, or
//  `kImpossibleCost` if any pair cannot be represented.
//

MP3PACKER_TARGET_SSE41
std::size_t
compute_region_cost_sse41(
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
    const __m128i vmax_x = _mm_set1_epi32(static_cast<int>(table.max_x));
    const __m128i vmax_y = _mm_set1_epi32(static_cast<int>(table.max_y));
    const __m128i vmul   = _mm_set1_epi32(
        static_cast<int>(table.max_y) + 1);
    const __m128i vext   = _mm_set1_epi32(
        table.linbits > 0 ? ((1 << table.linbits) - 1) : 0);
    const __m128i vlim_x = _mm_add_epi32(vmax_x, vext);
    const __m128i vlim_y = _mm_add_epi32(vmax_y, vext);

    const core::HuffmanEncodeEntry* encode = table.encode.data();
    // Small grids (tables 0,1,2,3,5,6; linbits == 0): the whole cost
    // table fits one XMM; pshufb replaces the store-to-load gather.
    const std::size_t grid =
        (static_cast<std::size_t>(table.max_x) + 1u) *
        (static_cast<std::size_t>(table.max_y) + 1u);
    const bool use_permute = grid <= 16 && table.linbits == 0;
    __m128i vcost = _mm_setzero_si128();
    if (use_permute) {
        alignas(16) std::uint8_t c8[16] = {};
        for (std::size_t k = 0; k < grid; ++k) c8[k] = encode[k].length;
        vcost = _mm_load_si128(reinterpret_cast<const __m128i*>(c8));
    }
    const __m128i vbyte = _mm_set1_epi32(0xFF);
    std::size_t total_bits = 0;
    __m128i acc = _mm_setzero_si128();
    std::size_t i = 0;

    // ---- Vectorized main loop (4 pairs per iteration) ---------------------
    for (; i + 4 <= n; i += 4) {
        // ---- 1. Load, sign-extend, deinterleave (see helper) -------------
        const DeinterleavedXY dxy = load_deinterleave_4pairs(pairs.data() + i);
        const __m128i vx = dxy.x;
        const __m128i vy = dxy.y;

        // ---- 2. Absolute values ------------------------------------------
        const __m128i ax = _mm_abs_epi32(vx);
        const __m128i ay = _mm_abs_epi32(vy);

        // ---- 3. Range check ----------------------------------------------
        if (!range_ok(ax, ay, vlim_x, vlim_y)) {
            return kImpossibleCost;
        }

        // ---- 4. Compute flat index ---------------------------------------
        //   idx = |x| * (max_y + 1) + |y|
        const __m128i idx = _mm_add_epi32(
            _mm_mullo_epi32(_mm_min_epi32(ax, vmax_x), vmul),
            _mm_min_epi32(ay, vmax_y));

        // ---- 5. Scalar gather --------------------------------------------
        //   SSE4.1 has no gather. We spill the index vector to a stack
        //   array and do 4 scalar lookups. The compiler typically keeps
        //   these in L1 thanks to the small encode table.
        __m128i vlen, vlin;
        if (use_permute) {
            vlen = _mm_and_si128(_mm_shuffle_epi8(vcost, idx), vbyte);
            vlin = _mm_setzero_si128();
            const __m128i bad = _mm_cmpeq_epi32(vlen, _mm_setzero_si128());
            if (_mm_movemask_ps(_mm_castsi128_ps(bad)) != 0)
                return kImpossibleCost;
        } else {
            const GatheredLenLinbits g = scalar_gather_4(encode, idx);
            if (!g.ok) return kImpossibleCost;
            vlen = g.length; vlin = g.linbits;
        }

        // ---- 6. Sign bits ------------------------------------------------
        const __m128i x_sign = sign_bits(ax);
        const __m128i y_sign = sign_bits(ay);

        // ---- 7. Combine: length + linbits + x_sign + y_sign --------------
        const __m128i sum = _mm_add_epi32(
            _mm_add_epi32(vlen, vlin),
            _mm_add_epi32(x_sign, y_sign));

        // ---- 8. Horizontal reduce ----------------------------------------
        acc = _mm_add_epi32(acc, sum);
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
//  Kernel 2: compute_region_cost_sse41_batch
// ============================================================================
//
//  Evaluates up to 2 tables against the same pair set.
//
//  Unlike the AVX2 / AVX-512 batch kernels, we must be careful with
//  register pressure: SSE4.1 has only 16 XMM registers. Our register
//  budget per iteration of the inner table loop:
//
//      ax, ay, signs                         : 3 (shared across tables)
//      vmax_x, vmax_y, vmul (per table)      : 3
//      idx, gathered length / linbits        : 4-5
//      sum, accumulator (per table)          : 2
//      ------------------------------------------
//      Total                                 : ~12-13
//
//  The remaining 3-4 registers are available for the load / deinterleave
//
//  Returns the index of the cheapest table, or `core::kInvalidTable` if
//  all candidates are invalid.
//

MP3PACKER_TARGET_SSE41
std::uint8_t
compute_region_cost_sse41_batch(
    std::span<const core::QuantPair>     pairs,
    std::span<const core::HuffmanTable*> tables,
    std::span<std::size_t>               out_costs) noexcept
{
    const std::size_t m = std::min<std::size_t>(
        {tables.size(), out_costs.size(), kSse41BatchTables});

    // ---- Fast exits -------------------------------------------------------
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

    // Null / empty-encode tables are marked impossible by the shared
    // initialiser; the main loop skips them via out_costs[t].
    core::detail::init_batch_costs(tables.first(m), out_costs.first(m));

    // ---- Per-table vector accumulators -----------------------------------
    //  Each `acc[t]` holds 4 int32 lanes. We accumulate per-lane sums
    //  across iterations, then horizontal-reduce once at the end.
    //
    alignas(16) __m128i acc[kSse41BatchTables];
    for (std::size_t t = 0; t < kSse41BatchTables; ++t) {
        acc[t] = _mm_setzero_si128();
    }
    // Hoisted per-table constants (2 tables fit the XMM register file).
    __m128i tmax_x[kSse41BatchTables]{}, tmax_y[kSse41BatchTables]{};
    __m128i tmul[kSse41BatchTables]{}, tlim_x[kSse41BatchTables]{},
            tlim_y[kSse41BatchTables]{};
    for (std::size_t t = 0; t < m; ++t) {
        const auto* tbl = tables[t];
        if (tbl == nullptr || tbl->encode.empty()) continue;
        tmax_x[t] = _mm_set1_epi32(static_cast<int>(tbl->max_x));
        tmax_y[t] = _mm_set1_epi32(static_cast<int>(tbl->max_y));
        tmul[t]   = _mm_set1_epi32(static_cast<int>(tbl->max_y) + 1);
        const __m128i e = _mm_set1_epi32(
            tbl->linbits > 0 ? ((1 << tbl->linbits) - 1) : 0);
        tlim_x[t] = _mm_add_epi32(tmax_x[t], e);
        tlim_y[t] = _mm_add_epi32(tmax_y[t], e);
    }


    const std::size_t n = pairs.size();
    std::size_t i = 0;

    // ---- Vectorized main loop (4 pairs per iteration) ---------------------
    for (; i + 4 <= n; i += 4) {
        {   // stop as soon as every table is impossible.
                bool any_active = false;
                for (std::size_t t = 0; t < m; ++t)
                    if (out_costs[t] != kImpossibleCost) { any_active = true; break; }
                if (!any_active) break;
            }
        // ---- 1. Shared: load, sign-extend, deinterleave ------------------
        const DeinterleavedXY dxy = load_deinterleave_4pairs(pairs.data() + i);

        // ---- 2. Shared: abs + sign bits ----------------------------------
        const __m128i ax = _mm_abs_epi32(dxy.x);
        const __m128i ay = _mm_abs_epi32(dxy.y);
        const __m128i signs = _mm_add_epi32(sign_bits(ax), sign_bits(ay));

        // ---- 3. Per-table evaluation -------------------------------------
        for (std::size_t t = 0; t < m; ++t) {
            if (out_costs[t] == kImpossibleCost) {
                // Already invalid — skip for the rest of the run.
                continue;
            }

            const core::HuffmanTable* tbl = tables[t];

            if (tbl == nullptr || tbl->encode.empty()) continue;

            if (!range_ok(ax, ay, tlim_x[t], tlim_y[t])) {
                out_costs[t] = kImpossibleCost;
                continue;
            }
            const __m128i idx = _mm_add_epi32(
                _mm_mullo_epi32(_mm_min_epi32(ax, tmax_x[t]), tmul[t]),
                _mm_min_epi32(ay, tmax_y[t]));
            const GatheredLenLinbits g = scalar_gather_4(
                tbl->encode.data(), idx);
            if (!g.ok) {
                out_costs[t] = kImpossibleCost;
                continue;
            }

            // ---- Combine and accumulate ----------------------------------
            const __m128i sum = _mm_add_epi32(
                _mm_add_epi32(g.length, g.linbits), signs);

            acc[t] = _mm_add_epi32(acc[t], sum);
        }
    }

    // ---- Reduce vector accumulators into scalar out_costs ----------------
    for (std::size_t t = 0; t < m; ++t) {
        if (out_costs[t] == kImpossibleCost) continue;
        out_costs[t] += hsum_epi32(acc[t]);
    }

    // ---- Scalar tail ------------------------------------------------------
    for (; i < n; ++i) {
        for (std::size_t t = 0; t < m; ++t) {
            if (out_costs[t] == kImpossibleCost) continue;

            const std::size_t c = core::bit_cost(*tables[t], pairs[i]);
            if (c == kImpossibleCost) {
                out_costs[t] = kImpossibleCost;
            } else {
                out_costs[t] += c;
            }
        }
    }

    // ---- Find the cheapest table -----------------------------------------
    return core::detail::select_best_batch(out_costs.first(m));
}

// ============================================================================
//  Kernel 3: huffman_decode_big_values_sse41
// ============================================================================
//
//  Decode the `big_values` region using the Huffman table identified by
//  `table_index`.
//
//  Note on SIMD applicability
//  --------------------------
//  Bit-level Huffman decoding is fundamentally *sequential*: the length
//  of each code determines where the next code begins. SSE4.1 has no
//  gather and no useful multi-symbol lookup facility, so this kernel
//  delegates to the scalar bit-reader.
//
//  The function exists to provide a uniform API surface: callers use
//  `dispatch::sse41::huffman_decode_big_values(...)` and the dispatch
//  layer transparently picks the best implementation for the CPU.
//

MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(SSE41, sse41)

// ============================================================================
//  Kernel 4: huffman_encode_big_values_sse41
// ============================================================================
//
//  Encode the `big_values` region using the given Huffman table.
//
//  As with decoding, bit-level encoding is inherently sequential: each
//  code must be written to the bitstream before the next can begin.
//  SSE4.1 offers no benefit for the emission phase itself.
//
//  SIMD *is* used for the cost pre-pass — the caller can call
//  `compute_region_cost_sse41` first to determine the exact size of the
//  output buffer, avoiding reallocation.
//

// huffman_encode_big_values_sse41 is generated by
// MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS(SSE41, sse41) above.

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kSse41BatchPairs == 4,
    "SSE4.1 batch size must be 4 pairs per iteration (128 bits)");

static_assert(sizeof(core::QuantPair) == 4,
    "QuantPair must be 4 bytes for int16-pair loading");

static_assert(static_cast<int>(core::kMaxBigValues) < (1 << 9),
    "kMaxBigValues must fit in a 9-bit field (big_values is 9 bits)");

static_assert(kSse41BatchTables >= 1 && kSse41BatchTables <= 4,
    "SSE4.1 batch table count must fit in the register file");

} // namespace mp3packer::simd