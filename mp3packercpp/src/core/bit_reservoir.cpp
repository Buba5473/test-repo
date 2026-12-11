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
void prefix_sum_u32_threaded(std::uint32_t* data,
                             std::size_t    n,
                             std::uint32_t  carry,
                             std::size_t    nthreads) noexcept
{
    if (nthreads < 2 || n < 2) {
        prefix_sum_u32_scalar(data, data, n, carry);
        return;
    }

    const std::size_t block = (n + nthreads - 1) / nthreads;
    // prefix_sum_u32_threaded — noexcept; защищаемся от bad_alloc
// через serial fallback, иначе std::terminate.
// NOTE: catch(...) is intentional here — we cannot propagate
// exceptions from a noexcept function. The scalar fallback
// preserves correctness at the cost of parallelism.
std::vector<std::uint32_t> block_sums;
try {
    block_sums.assign(nthreads, 0);
} catch (...) {
    // OOM during block_sums allocation: degrade to serial.
    prefix_sum_u32_scalar(data, data, n, carry);
    return;
}

    // Phase 1: local scans, parallel.
    {
        std::vector<std::thread> workers;
        try {
            workers.reserve(nthreads);
        } catch (...) {
            prefix_sum_u32_scalar(data, data, n, carry);
            return;
        }
        for (std::size_t b = 0; b < nthreads; ++b) {
            const std::size_t start = b * block;
            const std::size_t end   = std::min(start + block, n);
            if (start >= end) { block_sums[b] = 0; continue; }
            // Thread spawn can throw std::system_error;
            // fall back to serial execution for this block.
            bool spawned = false;
            try {
                workers.emplace_back([data, start, end,
                                      &block_sums, b]() noexcept {
                    std::uint32_t sum = 0;
                    for (std::size_t i = start; i < end; ++i) {
                        sum = saturating_add_u32(sum, data[i]);
                        data[i] = sum;
                    }
                    block_sums[b] = sum;
                });
                spawned = true;
            } catch (...) {}
            if (!spawned) {
                std::uint32_t sum = 0;
                for (std::size_t i = start; i < end; ++i) {
                    sum = saturating_add_u32(sum, data[i]);
                    data[i] = sum;
                }
                block_sums[b] = sum;
            }
        }
        for (auto& t : workers) if (t.joinable()) t.join();
    }

    // Phase 2: serial prefix over blocks (carry in from caller).
    std::uint32_t running = carry;
    for (std::size_t b = 0; b < nthreads; ++b) {
        const std::uint32_t bs = block_sums[b];
        block_sums[b] = running;
        running = saturating_add_u32(running, bs);
    }

    // Phase 3: add block prefixes (including block 0: its local scan
        // started at 0, so it needs the incoming carry added;
        // block_sums[0] == carry).
    {
        std::vector<std::thread> workers;
        try {
            workers.reserve(nthreads);
        } catch (...) {
            // Serial fallback for the offset-add phase.
            for (std::size_t b = 0; b < nthreads; ++b) {
                const std::size_t start = b * block;
                const std::size_t end   = std::min(start + block, n);
                const std::uint32_t off = block_sums[b];
                for (std::size_t i = start; i < end; ++i) data[i] = saturating_add_u32(data[i], off);
            }
            return;
        }
        for (std::size_t b = 0; b < nthreads; ++b) {
            const std::size_t start = b * block;
            const std::size_t end   = std::min(start + block, n);
            if (start >= end) continue;
            // Thread spawn can throw std::system_error;
            // fall back to serial execution for this block.
            bool spawned = false;
            try {
                workers.emplace_back([data, start, end,
                                      off = block_sums[b]]() noexcept {
                    for (std::size_t i = start; i < end; ++i) {
                        data[i] = saturating_add_u32(data[i], off);
                    }
                });
                spawned = true;
            } catch (...) {}
            if (!spawned) {
                const std::uint32_t off = block_sums[b];
                for (std::size_t i = start; i < end; ++i) {
                    data[i] = saturating_add_u32(data[i], off);
                }
            }
        }
        for (auto& t : workers) if (t.joinable()) t.join();
    }
}

// Minimum window size for the threaded path. Spawning two pools of
// workers costs tens of microseconds, while the single-threaded
// AVX2 scan covers a few hundred thousand entries in well under a
// millisecond. Only the top half of the diagnostic window range
// (kMaxWindowFrames == 262144) can amortise that cost.
inline constexpr std::size_t kThreadedPrefixSumMinFrames = 131072;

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
    if (n > kMaxWindowFrames) {
    prefix_surplus_.clear();
    prefix_need_.clear();
    return;
    }
    try {
    if (prefix_surplus_.size() < n) prefix_surplus_.resize(n);
        if (prefix_need_.size()    < n) prefix_need_.resize(n);
    } catch (...) {
        prefix_surplus_.clear();
        prefix_need_.clear();
        return;
    }

    for (std::size_t i = 0; i < n; ++i) {
        const FrameInput& f = input[i];
        // FrameInput::surplus_bits() — the method had
        // no callers after the reservoir solver was refactored
        // to read slot_bits/main_data_bits directly. Using it here
        // keeps the clamp logic in exactly one place.
        prefix_surplus_[i] = f.surplus_bits().value;
        prefix_need_[i]    = f.main_data_bits.value;
    }

    if (cfg_.use_threads && n >= kThreadedPrefixSumMinFrames) {
        const std::size_t hw = std::thread::hardware_concurrency();
        const std::size_t nthreads =
            std::min<std::size_t>(hw == 0 ? 1 : hw, 8);
        prefix_sum_u32_threaded(prefix_surplus_.data(), n, 0u, nthreads);
        prefix_sum_u32_threaded(prefix_need_.data(),    n, 0u, nthreads);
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
        return std::unexpected(ReservoirError::EmptyInput);  // Descriptive error
    }
    if (input.size() != output.size()) {
        return std::unexpected(ReservoirError::InconsistentCapacity);  // Descriptive error
    }
    // Validate slot_bits against the MPEG frame size limit.
    // The prefix-sum accumulation (uint32_t) is sized for
    // kMaxFrameBytes * 8 per frame; larger slot_bits would
    // overflow the running total even within a single window.
    for (const FrameInput& f : input) {
        if (f.slot_bits.value > kMaxFrameBytes * 8u) {
            return std::unexpected(ReservoirError::OverflowDetected);  // Descriptive error
        }
    }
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
        return std::unexpected(ReservoirError::OverflowDetected);  // Descriptive error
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
    return detail::reservoir_preflight(input, soft_limit_bits_.value).ok;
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
    constexpr std::uint64_t overhead_bits = (4ull + 32ull) * 8ull;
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
ByteCount
theoretical_minimum_size(std::span<const FrameInput> input,
MpegVersion version, ChannelMode mode) noexcept
{
if (input.empty()) return ByteCount{0};
std::uint64_t total_bits = 0;
for (const FrameInput& f : input) total_bits += f.main_data_bits.value;
const std::uint64_t side_info =
(version == MpegVersion::Mpeg1)
? ((mode == ChannelMode::Mono) ? 17ull : 32ull)
: ((mode == ChannelMode::Mono) ?  9ull : 17ull);
total_bits += input.size() * (4ull + side_info) * 8ull;
const std::uint64_t bytes = (total_bits + 7u) >> 3u;
return ByteCount{static_cast<std::uint32_t>(
std::min<std::uint64_t>(bytes,
std::numeric_limits<std::uint32_t>::max()))};
}
} // namespace mp3packer::core