// ============================================================================
//  mp3packercpp — Bit reservoir constraint solver implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the out-of-line members of
//  BitReservoirSolver declared in `bit_reservoir.hpp`:
//
//      compute_prefix_sums()   — running sums of surplus / need bits
//      forward_pass()          — the core O(n) solver
//      verify_round_trip()     — invariant checker (Debug / tests only)
//      solve(input, output)    — full pipeline (validate → prefix → solve → verify)
//      solve(input)            — convenience overload returning a vector
//
//  It also implements the free functions:
//
//      solve_reservoir()
//      theoretical_minimum_size()
//
//  Algorithm summary
//  -----------------
//  See the header for the full derivation. In brief:
//
//      pool[0]     = 0
//      for i in 0..n-1:
//          borrow[i] = max(0, ceil((need[i] - cap[i]) / 8) * 8)
//          if borrow[i] > kMaxMainDataBegin * 8: error
//          if borrow[i] > pool[i]:               error
//          pool[i+1] = clamp(pool[i] + cap[i] - need[i],
//                            soft_limit, next-frame caps)
//          if forces_flush[i]:        pool[i+1] = 0
//
//  Performance notes
//  -----------------
//  * The core forward pass is O(n) with a small constant. It is *not*
//    vectorizable in the usual sense because pool[i+1] depends on pool[i]
//    (a genuine data dependency).
//
//  * The prefix-sum phase IS vectorizable. We provide a hand-written AVX2
//    kernel using the standard Hillis-Steele in-vector scan + cross-lane
//    carry propagation, dispatched at runtime.
//
//  * All member functions are `noexcept` per the header contract; no
//    exceptions cross the API boundary.
//
//  License: MIT
// ============================================================================

#include "core/bit_reservoir.hpp"
#include "core/types.hpp"   // kMaxFrameBytes
#include "core/frame_packer.hpp"
#include "core/mpeg_tables.hpp"
#include "simd/dispatch.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <span>
#include <vector>
#include <thread>

// ---------------------------------------------------------------------------
//  Intrinsics availability — target attributes live in
//  simd/target_attrs.hpp so that this file and the Huffman SIMD
//  kernels share one definition of MP3PACKER_TARGET_AVX2.
// ---------------------------------------------------------------------------
#include "simd/target_attrs.hpp"

// Intrinsics availability is decided by simd/dispatch.hpp
// (MP3PACKER_HAS_X86_INTRINSICS) — one definition, no per-TU
// duplication.
#if MP3PACKER_HAS_X86_INTRINSICS
#  include <immintrin.h>
#endif

namespace mp3packer::core {

// ============================================================================
//  Anonymous namespace: SIMD and scalar helpers
// ============================================================================

namespace {

// ---------------------------------------------------------------------------
//  Scalar prefix sum (reference implementation)
// ---------------------------------------------------------------------------
void prefix_sum_u32_scalar(const std::uint32_t* in,
                           std::uint32_t*       out,
                           std::size_t          n,
                           std::uint32_t        carry) noexcept
{
    for (std::size_t i = 0; i < n; ++i) {
        carry = saturating_add_u32(carry, in[i]);
                out[i] = carry;
    }
}

// ---------------------------------------------------------------------------
//  AVX2 prefix sum
// ---------------------------------------------------------------------------
#if MP3PACKER_HAS_X86_INTRINSICS

// ---------------------------------------------------------------------------
//  Saturating unsigned 32-bit lane add (AVX2 has NO _mm256_adds_epu32).
// ---------------------------------------------------------------------------
MP3PACKER_TARGET_AVX2
inline __m256i
adds_epu32(__m256i a, __m256i b) noexcept
{
    const __m256i sum  = _mm256_add_epi32(a, b);
    const __m256i bias = _mm256_set1_epi32(static_cast<int>(0x80000000u));
    const __m256i ovf  = _mm256_cmpgt_epi32(
        _mm256_xor_si256(a, bias), _mm256_xor_si256(sum, bias));
    return _mm256_or_si256(sum, ovf);
}

MP3PACKER_TARGET_AVX2
void prefix_sum_u32_avx2(const std::uint32_t* in,
                         std::uint32_t*       out,
                         std::size_t          n,
                         std::uint32_t        carry) noexcept
{
    const __m256i lane_mask = _mm256_setr_epi32(0, 0, 0, 0, -1, -1, -1, -1);

    std::size_t i = 0;
    std::uint32_t running = carry;

    for (; i + 8 <= n; i += 8) {
        __m256i v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(in + i));

        {
            const __m256i t = _mm256_slli_si256(v, 4);
            v = adds_epu32(v, t);
        }
        {
            const __m256i t = _mm256_slli_si256(v, 8);
            v = adds_epu32(v, t);
        }

        {
            __m256i last_lane0 = _mm256_permute2x128_si256(v, v, 0x00);
            last_lane0 = _mm256_shuffle_epi32(last_lane0, 0xFF);
            v = adds_epu32(v, _mm256_and_si256(last_lane0, lane_mask));
        }

        v = adds_epu32(
            v, _mm256_set1_epi32(static_cast<int>(running)));

        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), v);

        running = static_cast<std::uint32_t>(_mm256_extract_epi32(v, 7));
    }

    for (; i < n; ++i) {
        running = saturating_add_u32(running, in[i]);
        out[i] = running;
    }
}

MP3PACKER_TARGET_AVX2
void add_constant_u32_avx2(std::uint32_t* data, std::size_t n,
                           std::uint32_t add) noexcept
{
    const __m256i vadd = _mm256_set1_epi32(static_cast<int>(add));
    std::size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i v = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(data + i));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i),
                            adds_epu32(v, vadd));
    }
    for (; i < n; ++i) data[i] = saturating_add_u32(data[i], add);
}

#endif // MP3PACKER_HAS_X86_INTRINSICS

// ---------------------------------------------------------------------------
//  Runtime-dispatched prefix sum
// ---------------------------------------------------------------------------

void prefix_sum_u32(const std::uint32_t* in,
                    std::uint32_t*       out,
                    std::size_t          n,
                    std::uint32_t        carry,
                    bool                 use_simd) noexcept
{
#if MP3PACKER_HAS_X86_INTRINSICS
    if (n >= 64 && use_simd) {
        const simd::Isa isa = simd::detail::dispatch_isa();
        if ((isa == simd::Isa::Avx2 || isa == simd::Isa::Avx512)
                && MP3PACKER_COMPILED_AVX2) {
            prefix_sum_u32_avx2(in, out, n, carry);
            return;
        }
    }
#endif
    prefix_sum_u32_scalar(in, out, n, carry);
}

// Runtime-dispatched saturating constant add (phase 3).
void add_constant_u32(std::uint32_t* data, std::size_t n,
                      std::uint32_t add, bool use_simd) noexcept
{
    if (add == 0u) return;
#if MP3PACKER_HAS_X86_INTRINSICS
    if (n >= 64 && use_simd) {
        const simd::Isa isa = simd::detail::dispatch_isa();
        if ((isa == simd::Isa::Avx2 || isa == simd::Isa::Avx512)
            && MP3PACKER_COMPILED_AVX2) {
            add_constant_u32_avx2(data, n, add);
            return;
        }
    }
#endif
    for (std::size_t i = 0; i < n; ++i)
        data[i] = saturating_add_u32(data[i], add);
}

// -------------------------------------------------------------------
//  Threaded prefix sum (block scan + serial block-prefix + block add)
// -------------------------------------------------------------------
//
//  Three phases:
//    1. Per-block local scan, in parallel.
//    2. Serial prefix over block totals (nthreads entries).
//    3. Per-block offset add, in parallel (block 0 skipped).
//
//  Chosen over Hillis-Steele because it needs only O(nthreads)
//  cross-block communication and no double-buffering.
//
// ONE thread pool per call serves BOTH phases AND both arrays
// (surplus + need): 2 spawn/join cycles instead of 4. Worker bodies
// are allocation-free and touch disjoint ranges; join() supplies the
// happens-before edge between phases.
void prefix_sum_u32_threaded_pair(std::uint32_t* a,
                                  std::uint32_t* b,
                                  std::size_t    n,
                                  std::uint32_t  carry,
                                  std::size_t    nthreads,
                                  bool           use_simd) noexcept
{
    if (nthreads < 2 || n < 2) {
        prefix_sum_u32_scalar(a, a, n, carry);
        prefix_sum_u32_scalar(b, b, n, carry);
        return;
    }
    const std::size_t block = (n + nthreads - 1) / nthreads;
    std::vector<std::uint32_t> sums_a, sums_b;
    try { sums_a.assign(nthreads, 0); sums_b.assign(nthreads, 0); }
    catch (...) {
        prefix_sum_u32_scalar(a, a, n, carry);
        prefix_sum_u32_scalar(b, b, n, carry);
        return;
    }
    auto run_blocks = [&](auto&& body) noexcept -> bool {
        std::vector<std::thread> workers;
        try { workers.reserve(nthreads); } catch (...) { return false; }
        for (std::size_t bi = 0; bi < nthreads; ++bi) {
            const std::size_t start = bi * block;
            const std::size_t end   = std::min(start + block, n);
            if (start >= end) { sums_a[bi] = 0; sums_b[bi] = 0; continue; }
            bool spawned = false;
            try {
                workers.emplace_back([body, bi, start, end]() noexcept {
                    body(bi, start, end);
                });
                spawned = true;
            } catch (...) {}
            if (!spawned) body(bi, start, end);
        }
        for (auto& t : workers) if (t.joinable()) t.join();
        return true;
    };
    const bool ok1 = run_blocks(
        [&](std::size_t bi, std::size_t s, std::size_t e) noexcept {
            prefix_sum_u32(a + s, a + s, e - s, 0u, use_simd);
            prefix_sum_u32(b + s, b + s, e - s, 0u, use_simd);
            sums_a[bi] = (e > s) ? a[e - 1] : 0u;
            sums_b[bi] = (e > s) ? b[e - 1] : 0u;
        });
    if (!ok1) {
        prefix_sum_u32_scalar(a, a, n, carry);
        prefix_sum_u32_scalar(b, b, n, carry);
        return;
    }
    std::uint32_t run_a = carry, run_b = carry;
    for (std::size_t bi = 0; bi < nthreads; ++bi) {
        const std::uint32_t sa = sums_a[bi], sb = sums_b[bi];
        sums_a[bi] = run_a; sums_b[bi] = run_b;
        run_a = saturating_add_u32(run_a, sa);
        run_b = saturating_add_u32(run_b, sb);
    }
    auto add_offsets = [&](std::size_t bi, std::size_t s,
                           std::size_t e) noexcept {
        add_constant_u32(a + s, e - s, sums_a[bi], use_simd);
        add_constant_u32(b + s, e - s, sums_b[bi], use_simd);
    };
    const bool ok3 = run_blocks(add_offsets);
    if (!ok3) {
        // run_blocks() returns false only BEFORE any block ran.
        for (std::size_t bi = 0; bi < nthreads; ++bi) {
            const std::size_t start = bi * block;
            const std::size_t end   = std::min(start + block, n);
            add_offsets(bi, start, end);
        }
    }
}

// Minimum window size for the threaded path. Spawning two pools of
// workers costs tens of microseconds, while the single-threaded
// AVX2 scan covers a few hundred thousand entries in well under a
// millisecond. Only the top half of the diagnostic window range
// (kMaxWindowFrames == 262144) can amortise that cost.
// Per-thread work required to amortise one spawn. nthreads is capped at 8
// by the caller, so the effective threshold never exceeds 131072 (the
// self-test parity check stays non-vacuous) and drops on small hosts.
// Threshold constants + threaded_prefix_sum_threshold() moved to
// bit_reservoir.hpp so the self-test derives its window from them.

} // anonymous namespace

// ============================================================================
//  BitReservoirSolver::compute_prefix_sums
// ============================================================================

void BitReservoirSolver::compute_prefix_sums(
    std::span<const FrameInput> input) noexcept
{
    const std::size_t n = input.size();
    // u32 accumulation is only overflow-free within the window
    // (see static_assert in the header). Beyond it, skip the
    // diagnostic sums rather than wrap/saturate inconsistently
    // across scalar / AVX2 / threaded kernels.
    prefix_sums_ok_ = false;
    if (n > kMaxWindowFrames) {
        prefix_surplus_.clear();
        prefix_need_.clear();
        return;
    }
    try {
    if (prefix_surplus_.size() < n) prefix_surplus_.resize(n);
        if (prefix_need_.size()    < n) prefix_need_.resize(n);
    } catch (...) {
        // Observable, not silent: prefix_sums_available() and
        // last_stats().prefix_sum_failures expose the degradation.
        ++stats_.prefix_sum_failures;
        prefix_surplus_.clear();
        prefix_need_.clear();
        return;
    }
    prefix_sums_ok_ = true;

    for (std::size_t i = 0; i < n; ++i) {
        const FrameInput& f = input[i];
        // Per-frame bound for the u32 prefix accumulation (moved here
        // from solve(): the solver itself has no such limit).
        if (f.slot_bits.value > kMaxFrameBytes * 8u) {
            prefix_sums_ok_ = false;
            prefix_surplus_.clear();
            prefix_need_.clear();
            return;
        }
        // FrameInput::surplus_bits() keeps the clamp logic in exactly one place.
        prefix_surplus_[i] = f.surplus_bits().value;
        prefix_need_[i]    = f.main_data_bits.value;
    }

    // hardware_concurrency() may hit /sys (get_nprocs): query it only when
    // threading is actually requested, never on the scalar path.
    std::size_t nthreads = 1;
    bool threaded = cfg_.use_threads && n >= kThreadedPrefixSumMinFrames;
    if (threaded) {
        const std::size_t hw = std::thread::hardware_concurrency();
        nthreads = std::min<std::size_t>(hw == 0 ? 1 : hw, 8);
        threaded = n >= threaded_prefix_sum_threshold(nthreads);
    }
    if (threaded) {
prefix_sum_u32_threaded_pair(prefix_surplus_.data(),
prefix_need_.data(), n, 0u, nthreads,
cfg_.use_simd);
} else {
        prefix_sum_u32(prefix_surplus_.data(), prefix_surplus_.data(), n, 0u,
                       cfg_.use_simd);
        prefix_sum_u32(prefix_need_.data(),    prefix_need_.data(),    n, 0u,
                       cfg_.use_simd);
    }
}

// ============================================================================
//  BitReservoirSolver::forward_pass
// ============================================================================

std::expected<void, ReservoirError>
BitReservoirSolver::forward_pass(
    std::span<const FrameInput> input,
    std::span<FrameOutput>      output) noexcept
{
if (input.size() != output.size()) {
return std::unexpected(ReservoirError::InconsistentCapacity);
}
if (input.empty()) {
return std::unexpected(ReservoirError::EmptyInput);
}
const std::uint32_t soft_limit_bits = soft_limit_bits_.value;
// single shared walk (detail::reservoir_step).
std::uint32_t pool_bits = 0;
for (std::size_t i = 0; i < input.size(); ++i) {
    const FrameInput& f = input[i];
    const FrameInput* nxt = (i + 1 < input.size()) ? &input[i + 1] : nullptr;
    const auto s = detail::reservoir_step(
        f, nxt, pool_bits, soft_limit_bits,
        cfg_.maximize_carryover, cfg_.prefer_immediate_flush,
        cfg_.minimize_reservoir);
    if (!s.ok) {
        stats_.constraint_violations++;
        return std::unexpected(
            (s.need > s.cap) ? ReservoirError::ConstraintUnsatisfiable
                             : ReservoirError::NegativeReservoir);
    }
    FrameOutput& o = output[i];
    o.borrowed_bits        = BitCount{s.borrow};
    o.reservoir_after_bits = BitCount{s.carry};
    o.written_bits         = f.main_data_bits;
    o.padding_bits         = BitCount{s.padding};
    if (s.padding != 0) stats_.frames_padded++;
    if (cfg_.prefer_immediate_flush) stats_.frames_flushed++;
    stats_.total_borrowed_bits += BitCount{s.borrow};
    if (o.reservoir_after_bits > stats_.peak_reservoir_bits) {
        stats_.peak_reservoir_bits = o.reservoir_after_bits;
    }
    pool_bits = s.carry;
}
return {};
}

// ============================================================================
//  BitReservoirSolver::verify_round_trip
// ============================================================================
//
//  All policies (hints, minimize_reservoir, prefer_immediate_flush,
//  maximize_carryover) are modelled below; the reconstruction must
//  mirror forward_pass() exactly or a legitimate difference would
//  be reported as a bug.
//
std::expected<void, ReservoirError>
BitReservoirSolver::verify_round_trip(
    std::span<const FrameInput>  input,
    std::span<const FrameOutput> output) const noexcept
{
    if (input.size() != output.size()) {
        return std::unexpected(ReservoirError::InconsistentCapacity);
    }
    std::uint32_t pool = 0;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const FrameInput&  f = input[i];
        const FrameOutput& o = output[i];
        if (o.written_bits.value != f.main_data_bits.value) {
            return std::unexpected(ReservoirError::InconsistentCapacity);
        }
        if (o.borrowed_bits.value >
            static_cast<std::uint32_t>(f.max_main_data_begin) * 8u) {
            return std::unexpected(ReservoirError::ConstraintUnsatisfiable);
        }
        if (!o.is_aligned()) {
            return std::unexpected(ReservoirError::AlignmentViolation);
        }
        const FrameInput* nxt =
            (i + 1 < input.size()) ? &input[i + 1] : nullptr;
        const auto s = detail::reservoir_step(
            f, nxt, pool, soft_limit_bits_.value,
            cfg_.maximize_carryover, cfg_.prefer_immediate_flush,
            cfg_.minimize_reservoir);
        if (!s.ok) {
            return std::unexpected(ReservoirError::NegativeReservoir);
        }
        if (o.borrowed_bits.value != s.borrow
            || o.reservoir_after_bits.value != s.carry
            || o.padding_bits.value != s.padding) {
            return std::unexpected(ReservoirError::InconsistentCapacity);
        }
        pool = s.carry;
    }

    return {};
}

// ============================================================================
//  BitReservoirSolver::solve (in-place, output preallocated)
// ============================================================================

std::expected<ReservoirStats, ReservoirError>
BitReservoirSolver::solve(
    std::span<const FrameInput> input,
    std::span<FrameOutput>      output) noexcept
{
    if (input.empty()) {
        return std::unexpected(ReservoirError::EmptyInput);
    }
    if (input.size() != output.size()) {
        return std::unexpected(ReservoirError::InconsistentCapacity);
    }
// NOTE: the per-frame slot bound now lives in compute_prefix_sums()
// (diagnostic-only). forward_pass() accounts in u32/i64 without a
// whole-file accumulation, so large synthetic slots are legal here.
    // No hard window limit: forward_pass() is a single O(n) sweep
    // with O(1) extra state, so arbitrarily long streams are
    // fine. kMaxWindowFrames only caps compute_prefix_sums(),
    // which is optional (see below).

    stats_ = ReservoirStats{};
    stats_.frames_processed = input.size();

    const auto t_start = std::chrono::steady_clock::now();

    // Prefix sums are diagnostic only: forward_pass() never reads
    // them. Callers that want the running totals (via
    // last_prefix_sums()) invoke compute_prefix_sums() explicitly.

    auto rc = forward_pass(input, output);
    if (!rc.has_value()) {
        return std::unexpected(rc.error());
    }

    if (cfg_.verify_round_trip) {
        // Diagnostic only: verify_round_trip() re-derives the accounting via
        // reservoir_step() and never reads these buffers, so a skipped or
        // failed allocation must not fail an otherwise valid solve.
        compute_prefix_sums(input);
        auto vrc = verify_round_trip(input, output);
        if (!vrc.has_value()) {
            return std::unexpected(vrc.error());
        }
    }

    const auto t_end = std::chrono::steady_clock::now();
    stats_.solve_time = std::chrono::duration_cast<std::chrono::microseconds>(
        t_end - t_start);

    last_stats_ = stats_;
    return stats_;
}

// ============================================================================
//  BitReservoirSolver::solve (convenience overload)
// ============================================================================

std::expected<std::vector<FrameOutput>, ReservoirError>
BitReservoirSolver::solve(std::span<const FrameInput> input) noexcept
{
    std::vector<FrameOutput> out;

    try {
        out.resize(input.size());
    } catch (...) {
        return std::unexpected(ReservoirError::OutOfMemory);
    }

    auto rc = solve(input, std::span<FrameOutput>{out});
    if (!rc.has_value()) {
        return std::unexpected(rc.error());
    }

    last_stats_ = *rc;
    return out;
}

// ============================================================================
//  BitReservoirSolver::can_satisfy
// ============================================================================
//
//  Necessary-condition feasibility check. Walks the frame list once,
//  maintaining the reservoir pool exactly as `forward_pass()` does
//  for the Balanced / default policy. Returns false on the first
//  unsatisfiable constraint (borrow > hard limit, or borrow > pool).
//
//  The check does NOT validate the maximize_carryover / padding
//  decisions — those are policy-specific and can be made feasible
//  by `forward_pass()` even when the naive greedy would not be.
//  A `true` return is therefore conservative: `solve()` may still
//  fail downstream for policy-specific reasons.
//

bool
BitReservoirSolver::can_satisfy(std::span<const FrameInput> input) const noexcept
{
    // Delegates to the shared walk: find_reservoir_failure() reads the
    // very same accounting, so diagnostics cannot drift.
    return detail::reservoir_preflight(
        input, soft_limit_bits_.value,
        cfg_.maximize_carryover,
        cfg_.prefer_immediate_flush,
        cfg_.minimize_reservoir).ok;
}

// ============================================================================
//  Free functions
// ============================================================================

std::expected<std::vector<FrameOutput>, ReservoirError>
solve_reservoir(std::span<const FrameInput> input,
                ReservoirConfig             cfg)
{
    BitReservoirSolver solver{cfg};
    return solver.solve(input);
}

ByteCount theoretical_minimum_size(std::span<const FrameInput> input) noexcept
{
    if (input.empty()) {
        return ByteCount{0};
    }

    std::uint64_t total_bits = 0;
    for (const FrameInput& f : input) {
        total_bits += f.main_data_bits.value;
    }

    // Overhead estimate: 4-byte header + 32-byte side info (MPEG-1
    // stereo layout). Mono / LSF streams have smaller side info, so
    // this overload over-estimates their overhead; use the
    // geometry-aware overload for a tight bound. CRC is not included.
    const std::uint64_t overhead_bits =
            mpeg_tables::frame_overhead_bytes(MpegVersion::Mpeg1,
                                              ChannelMode::Stereo) * 8ull;
    total_bits += input.size() * static_cast<std::size_t>(overhead_bits);

    const std::uint64_t bytes = (total_bits + 7u) >> 3u;
    // ByteCount is u32-denominated: clamp instead of silently
// truncating when the theoretical minimum exceeds 4 GiB.
return ByteCount{static_cast<std::uint32_t>(
std::min<std::uint64_t>(
bytes, std::numeric_limits<std::uint32_t>::max()))};
}

// ============================================================================
//  Compile-time checks
// ============================================================================

// Compile-time invariants for kMaxMainDataBegin, kMaxWindowFrames and
// the prefix-sum overflow bound live in bit_reservoir.hpp; they are
// intentionally not duplicated in this translation unit.

// Geometry-aware overload (see declaration in bit_reservoir.hpp).
std::uint64_t
theoretical_minimum_bytes64_from_totals(std::uint64_t total_main_data_bits,
                                        usize frames,
                                        MpegVersion version,
                                        ChannelMode mode) noexcept
{
    if (frames == 0) return 0;
    // ONE overhead formula: mpeg_tables::frame_overhead_bytes().
    const std::uint64_t overhead =
        mpeg_tables::frame_overhead_bytes(version, mode);
    const std::uint64_t bits =
        total_main_data_bits + frames * overhead * 8ull;
    return (bits + 7u) >> 3u;
}
std::uint64_t
theoretical_minimum_bytes64(std::span<const FrameInput> input,
                            MpegVersion version, ChannelMode mode) noexcept
{
    if (input.empty()) return 0;
    std::uint64_t total = 0;
    for (const auto& f : input) total += f.main_data_bits.value;
    return theoretical_minimum_bytes64_from_totals(
        total, input.size(), version, mode);
}
ByteCount
theoretical_minimum_size_from_totals(std::uint64_t total_main_data_bits,
                                     usize frames,
                                     MpegVersion version,
                                     ChannelMode mode) noexcept
{
    const std::uint64_t bytes = theoretical_minimum_bytes64_from_totals(
        total_main_data_bits, frames, version, mode);
    return ByteCount{static_cast<std::uint32_t>(
        std::min<std::uint64_t>(bytes,
            std::numeric_limits<std::uint32_t>::max()))};
}

// Span overload: aggregates, then delegates to the shared bound.
ByteCount
theoretical_minimum_size(std::span<const FrameInput> input,
                         MpegVersion version, ChannelMode mode) noexcept
{
    if (input.empty()) return ByteCount{0};
    std::uint64_t total_bits = 0;
    for (const FrameInput& f : input) total_bits += f.main_data_bits.value;
    return theoretical_minimum_size_from_totals(
        total_bits, input.size(), version, mode);
}
} // namespace mp3packer::core