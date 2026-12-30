// ============================================================================
//  mp3packercpp — Bit Reservoir Constraint Solver
//  ---------------------------------------------------------------------------
//  This header defines the core data structures and algorithms for solving
//  the MP3 bit-reservoir constraint problem in a lossless manner.
//
//  Background
//  ----------
//  MPEG-1/2 Layer III frames are emitted at a *fixed* size determined by the
//  stream bitrate. However, the actual number of bits required to encode a
//  frame's Huffman data varies significantly (silence → few bits, transients
//  → many bits). The "bit reservoir" (a.k.a. "bit pool") allows a frame to
//  borrow up to 511 bytes (main_data_begin field is 9 bits) from the pool
//  of previously unused bytes, provided that:
//
//      main_data_begin[i] <= min(511, cumulative_unused_before[i])
//
//  A lossless optimizer must find, for each frame, an assignment of
//  (main_data_begin, main_data_end) such that:
//
//    1. All frame data is preserved bit-exactly.
//    2. No constraint is violated.
//    3. The bit reservoir is used as aggressively as possible, freeing
//       bytes for recompression and eliminating padding frames.
//
//  The solver implemented here is a variant of the *Sliding Window
//  Reservoir* algorithm with SIMD-accelerated prefix sums and branchless
//  constraint checking.
//
//  Implementation split
//  --------------------
//  The following members are defined *inline* in this header because they
//  are trivial accessors or constructors:
//
//      - BitReservoirSolver(ReservoirConfig)     [constructor]
//      - last_stats(), config(), set_config()    [accessors]
//      - BitCount / ByteCount operators          [strong types]
//      - to_string(ReservoirError)               [error formatter]
//
//  The following members are declared here and defined in
//  `src/core/bit_reservoir.cpp`:
//
//      - compute_prefix_sums()                   [SIMD-accelerated]
//      - forward_pass()                          [core solver]
//      - verify_round_trip()                     [invariant checker]
//      - solve(span, span)                       [full pipeline]
//      - solve(span)                             [convenience overload]
//      - solve_reservoir()                       [free function]
//      - theoretical_minimum_size()              [free function]
//
//  This split keeps the header lightweight, reduces compile times, and
//  allows the implementation to use target-specific intrinsics (AVX2)
//  without leaking them into every translation unit that includes this
//  header.
//
//  References
//  ----------
//    - ISO/IEC 11172-3:1993, §2.4.3.4 (main_data_begin semantics)
//    - ISO/IEC 13818-3:1998, §2.4.3.4 (MPEG-2 LSF extension)
//    - Original mp3packer (OCaml) by Reed Wilson, bit reservoir solver
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_BIT_RESERVOIR_HPP
#define MP3PACKER_CORE_BIT_RESERVOIR_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <array>
#include <algorithm>
#include <bit>
#include <chrono>              // std::chrono::microseconds in ReservoirStats
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>              // scratch buffers (prefix_surplus_, prefix_need_)

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
// bit_reservoir.hpp is included by frame_packer.hpp BEFORE
// types.hpp in the include order, so we must pull in types.hpp
// ourselves — otherwise u8, usize, ByteCount, ByteView are
// undefined in this TU.
#include "core/placement.hpp"
#include "core/types.hpp"

namespace mp3packer::core {

// ============================================================================
//  Compile-time constants
// ============================================================================

/// MPEG-1/2 Layer III hard limit on `main_data_begin` (9-bit field).
inline constexpr std::uint16_t kMaxMainDataBegin = 511;

/// Hard reservoir ceiling in BITS. ONE spelling of kMaxMainDataBegin*8,
/// shared by the solver, the pre-flight walk and the failure diagnostics.
inline constexpr std::uint32_t kMaxReservoirBits =
    static_cast<std::uint32_t>(kMaxMainDataBegin) * 8u;

/// Upper bound for the diagnostic prefix-sum buffers, chosen so
/// the u32 accumulation cannot overflow. solve() itself has no
/// window limit (single O(n) sweep); compute_prefix_sums() is
/// skipped above this cap.
// 262144 frames ≈ 1.9 hours @ 44.1 kHz / 1152 spf;
// prefix-sum invariant:
//   262144 * (kMaxFrameBytes * 8) = 262144 * 11528
//   = ~3.02 G < UINT32_MAX (~4.29 G). The per-frame maximum is the
//   full frame size, NOT kMaxMainDataBegin*8 — see the static_assert
//   at the bottom of this header.
inline constexpr std::size_t kMaxWindowFrames = 262144;
/// Per-thread work required to amortise one worker spawn, plus the
/// absolute floor. ONE source: the solver AND the self-test parity check
/// both derive the effective threshold from these.
inline constexpr std::size_t kThreadedPrefixSumPerThread = 16384;
inline constexpr std::size_t kThreadedPrefixSumMinFrames = 32768;
[[nodiscard]] constexpr std::size_t
threaded_prefix_sum_threshold(std::size_t nthreads) noexcept
{
    const std::size_t scaled =
        kThreadedPrefixSumPerThread * (nthreads != 0 ? nthreads : 1);
    return scaled > kThreadedPrefixSumMinFrames
        ? scaled : kThreadedPrefixSumMinFrames;
}

// ============================================================================
//  Strong types
// ============================================================================

/// A count of bits (not bytes).
struct BitCount {
    std::uint32_t value{0};

    constexpr BitCount() = default;
    constexpr explicit BitCount(std::uint32_t v) noexcept : value(v) {}

    [[nodiscard]] constexpr auto operator<=>(const BitCount&) const noexcept = default;

    [[nodiscard]] constexpr BitCount operator+(BitCount o) const noexcept {
        return BitCount{value + o.value};
    }
    [[nodiscard]] MP3PACKER_API_EXTENSION constexpr BitCount
        operator-(BitCount o) const noexcept {
        return BitCount{value - o.value};
    }
    constexpr BitCount& operator+=(BitCount o) noexcept {
        value += o.value;
        return *this;
    }

    [[nodiscard]] constexpr std::uint32_t to_bytes_ceil() const noexcept {
        return (value + 7u) >> 3u;
    }
};

/// A count of bytes.
struct ByteCount {
    std::uint32_t value{0};

    constexpr ByteCount() = default;
    constexpr explicit ByteCount(std::uint32_t v) noexcept : value(v) {}

    [[nodiscard]] constexpr auto operator<=>(const ByteCount&) const noexcept = default;

    /// API extension: byte-denominated running totals for embedders; the
    /// in-tree pipeline aggregates through BitCount.
    [[nodiscard]] MP3PACKER_API_EXTENSION constexpr ByteCount
    operator+(ByteCount o) const noexcept {
        return ByteCount{value + o.value};
    }
    [[nodiscard]] constexpr ByteCount operator-(ByteCount o) const noexcept {
        return ByteCount{value - o.value};
    }
    constexpr ByteCount& operator+=(ByteCount o) noexcept {
        value += o.value;
        return *this;
    }

    /// Convert this byte count to a bit count (x8).
    /// Used in-tree by Mp3Optimizer::solve_reservoir_stream() and
    /// detail::build_reservoir_inputs() (vbr_cbr.hpp).
[[nodiscard]] constexpr BitCount to_bits() const noexcept {
        const auto [v, ok] = checked_mul_u32(value, 8u);
        return BitCount{ok ? v : std::numeric_limits<std::uint32_t>::max()};
    }
};

// ============================================================================
//  Error type
// ============================================================================

enum class ReservoirError : std::uint8_t {
    Ok = 0,
    EmptyInput,
    InconsistentCapacity,
    NegativeReservoir,       // solver produced a negative pool (bug)
    ConstraintUnsatisfiable, // no feasible assignment exists
    OverflowDetected,
    AlignmentViolation,      // borrowed bits not byte-aligned
    OutOfMemory,             // allocation failure
};

[[nodiscard]] constexpr std::string_view to_string(ReservoirError e) noexcept {
    switch (e) {
        case ReservoirError::Ok:                     return "ok";
        case ReservoirError::EmptyInput:             return "empty input";
        case ReservoirError::InconsistentCapacity:   return "frame capacity differs within window";
        case ReservoirError::NegativeReservoir:      return "bit reservoir became negative";
        case ReservoirError::ConstraintUnsatisfiable:return "constraints cannot be satisfied";
        case ReservoirError::OverflowDetected:       return "arithmetic overflow detected";
        case ReservoirError::AlignmentViolation:     return "bit alignment violation";
    case ReservoirError::OutOfMemory:          return "out of memory";
    }
    return "unknown";
}

// ============================================================================
//  Frame descriptors
// ============================================================================

/// Description of a single frame's data as seen by the reservoir solver.
/// This is *input* to the solver and does not include `main_data_begin`
/// (which is what the solver must compute).
struct FrameInput {
    /// Number of bits the frame's main_data occupies.
    BitCount main_data_bits{};

    /// Total capacity of the frame slot in bits (frame_size * 8).
    /// If `main_data_bits < slot_bits`, the surplus becomes reservoir.
    BitCount slot_bits{};

    /// Optional: original main_data_begin value from the file. Used only
    /// for diagnostics and for verifying round-trip fidelity in tests.
    std::uint16_t original_main_data_begin{0};
/// Version-specific main_data_begin field width in BYTES
/// (511 MPEG-1 / 255 MPEG-2 LSF). Defaults to 511 for external callers.
std::uint16_t max_main_data_begin{511};

    /// True if this frame is the last frame of a "bit reservoir group".
    /// A group boundary forces `main_data_begin == 0` on the next frame.
    bool forces_flush{false};

    /// Optional per-frame hint from `FrameDirective`:
    ///   > 0 — leave up to this many bytes in the reservoir
    ///         (delay padding, favour -R);
    ///   < 0 — flush up to this many bytes now
    ///         (add padding, favour -r);
    ///     0 — no preference (solver decides).
    /// Consumed under every non-flush policy. NOTE: when
    /// maximize_carryover is set the base already equals the full surplus,
    /// so a positive hint is neutral by construction — it only biases
    /// non-maximizing configurations (external ReservoirConfig users).
    std::int16_t reservoir_hint{0};

    /// Returns the surplus bits in this frame's slot
    /// (slot_bits - main_data_bits). Returns 0 when main_data_bits
    /// exceeds slot_bits (the frame borrows from the reservoir);
    /// callers interested in a deficit should compare the two
    /// fields directly.
    [[nodiscard]] constexpr BitCount surplus_bits() const noexcept {
        return BitCount{saturating_sub_u32(slot_bits.value,
main_data_bits.value)};
    }

    /// API extension (external use only): the reservoir solver compares
    /// slot/main_data bits directly. Exposed for callers that want a
    /// cheap "is this slot over-provisioned" check.
[[nodiscard]] MP3PACKER_API_EXTENSION constexpr bool is_padded() const noexcept {
        return (slot_bits.value / 8u) > ((main_data_bits.value + 7u) / 8u);
    }
};

/// Description of a frame's *output* after the solver has run.
struct FrameOutput {
    /// Bits borrowed from the reservoir to satisfy this frame's main data.
    /// Must be <= kMaxMainDataBegin bytes (511 * 8 = 4088 bits).
    BitCount borrowed_bits{};

    /// Bits left over in the reservoir after serving this frame.
    BitCount reservoir_after_bits{};

    /// Number of bits written for this frame (== main_data_bits).
    BitCount written_bits{};

    /// Padding bits emitted after the main data. Alignment-only
    /// padding is 0..7 bits; flush policies may pad the full surplus.
    BitCount padding_bits{};

    /// True if borrowed_bits is a whole number of bytes (ISO 11172-3
    /// mandates byte-aligned main_data_begin). Consulted by
    /// BitReservoirSolver::verify_round_trip(); also available to
    /// external callers as a cheap alignment probe.
    [[nodiscard]] constexpr bool is_aligned() const noexcept {
        return mp3packer::is_aligned(borrowed_bits.value, 8u);
    }
    /// Member-wise equality. The self-test compares solver outputs
    /// with std::equal; libstdc++ lowers that to memcmp for trivially
    /// copyable types, libc++ requires a real operator==.
    [[nodiscard]] constexpr bool
    operator==(const FrameOutput&) const noexcept = default;
};

// ============================================================================
//  Concepts
// ============================================================================

/// A random-access range whose elements are `FrameInput`.
///
/// Public API (external use only): not used by the in-tree pipeline (which works
/// with `std::span<FrameInput>` directly). Provided for external
/// callers and future generic reservoir APIs.
template <typename R>
concept FrameInputRange =
    std::ranges::random_access_range<R> &&
    std::same_as<std::ranges::range_value_t<R>, FrameInput>;

/// A random-access range whose elements are `FrameOutput`.
///
/// Public API (external use only): not used by the in-tree pipeline (which works
/// with `std::span<FrameOutput>` directly). Provided for external
/// callers and future generic reservoir APIs.
template <typename R>
concept FrameOutputRange =
    std::ranges::random_access_range<R> &&
    std::same_as<std::ranges::range_value_t<R>, FrameOutput>;

// PlacementPolicy now lives in `core/placement.hpp` — see that header
// for the rationale (breaks the bitrate_ctrl -> vbr_cbr -> bit_reservoir
// include chain).

// ============================================================================
//  Solver configuration
// ============================================================================

struct ReservoirConfig {
    /// If true, the solver tries to *maximize* the reservoir carry-over
    /// (which yields the smallest possible output file).
    bool maximize_carryover{true};

    /// If true, the solver flushes the reservoir as soon as possible
    /// (useful for streamable output; increases file size slightly).
    bool prefer_immediate_flush{false};

    /// If true, drain the reservoir to zero after every frame, no matter
    /// how small the current occupancy is. Equivalent to the `-z` variant
    /// of the original OCaml mp3packer's "minimize bit reservoir" mode.
    /// Unlike `prefer_immediate_flush`, this does not depend on the
    /// per-frame `forces_flush` hint.
    /// Exposed by the CLI as -z / --minimize-reservoir.
    bool minimize_reservoir{false};

    /// If true, verify_round_trip() re-derives the canonical pool
    /// accounting from the produced outputs and checks capacity /
    /// alignment / borrow invariants under EVERY policy (hints,
    /// minimize_reservoir, prefer_immediate_flush, maximize_carryover).
    bool verify_round_trip{false};

    /// If true, use SIMD prefix sums when available. If false, force the
/// scalar kernel — useful for A/B benchmarking or byte-identical output
/// on hosts with different SIMD levels.
bool use_simd{true};

    // NOTE: fill_reservoir is now handled at the orchestrator level
    // (Mp3Optimizer::apply_fill_reservoir), which has access to
    // FrameHeader::bitrate_idx. A solver-level "capacity" knob
    // could never work correctly: it must rewrite the actual
    // frame header to enlarge main_data_bytes().

    /// If true, run the prefix sums across worker threads
    /// (block scan + serial block-prefix + offset add). Fires only
    /// when the window has at least the effective threshold
    /// (kThreadedPrefixSumMinFrames = 32768, scaled per thread) — below that, thread-spawn overhead
    /// dominates and the SIMD/AVX2 single-threaded kernel wins.
    ///
    /// Enabled by the optimizer when threads > 1 and verify_round_trip
    /// is set (prefix sums are diagnostic, unused by forward_pass()).
    /// Exposed for callers that want to parallelise the diagnostic
    /// prefix-sum computation on large streams.
    bool use_threads{false};

    /// Soft limit on reservoir before forcing a flush, in bits.
    /// 0 means "use kMaxMainDataBegin * 8".
    /// API extension (external use only): defaults to 511 bytes.
    BitCount soft_reservoir_limit{};
};

// ============================================================================
//  Placement policy → ReservoirConfig
// ============================================================================
//
//  Single source of truth for mapping the high-level placement
//  policy onto the low-level ReservoirConfig flags. Called by
//  BitrateController::make_reservoir_config and by both VBR/CBR
//  converters.
//
[[nodiscard]] constexpr ReservoirConfig
make_reservoir_config(PlacementPolicy p) noexcept
{
    ReservoirConfig rc;
    switch (p) {
        case PlacementPolicy::Balanced:
            // Balanced and PushForward share the maximizing path. PushForward
            // additionally emits surplus hints, which are neutral while
            // maximize_carryover is set; its observable CLI effect is gating
            // --fill-reservoir. Both therefore yield identical bytes.
            rc.maximize_carryover     = true;
            rc.prefer_immediate_flush = false;
            break;
        case PlacementPolicy::PushForward:
            // PushForward = accumulate surplus in the reservoir and
            // let later frames borrow it. Fill-reservoir (bitrate-
            // raising) is a separate orchestrator pass; see
            // OptimizerConfig::enable_fill_reservoir.
            rc.maximize_carryover     = true;
            rc.prefer_immediate_flush = false;
            break;
        case PlacementPolicy::PushBackward:
            rc.maximize_carryover     = false;
            rc.prefer_immediate_flush = true;
            break;
    }
    return rc;
}

// ============================================================================
//  Per-frame reservoir hint from surplus
// ============================================================================
//
//  Given a frame's surplus capacity (in bytes), returns the value to
//  assign to FrameInput::reservoir_hint / FrameDirective::
//  reservoir_hint.
//
//    Positive  — leave up to N bytes in the reservoir (PushForward)
//    Negative  — flush up to N bytes into padding      (PushBackward)
//    Zero      — solver decides                        (Balanced)
//
//  The magnitude is clamped to kMaxMainDataBegin (511 bytes) — the
//  physical MP3 bit-reservoir limit. Values below zero are treated
//  as "no surplus" and produce 0.
//
[[nodiscard]] constexpr std::int16_t
compute_reservoir_hint_bytes(PlacementPolicy placement,
                             std::int64_t    surplus_bytes) noexcept
{
    if (surplus_bytes <= 0) return 0;
    constexpr std::int64_t kMax =
        static_cast<std::int64_t>(kMaxMainDataBegin);
    const std::int64_t clamped =
        (surplus_bytes > kMax) ? kMax : surplus_bytes;
    switch (placement) {
        case PlacementPolicy::Balanced:     return 0;
        case PlacementPolicy::PushForward:
            return static_cast<std::int16_t>(clamped);
        case PlacementPolicy::PushBackward:
            return static_cast<std::int16_t>(-clamped);
    }
    return 0;
}

// ============================================================================
//  Statistics
// ============================================================================

/// API extension (external use only): write-only in-tree: the optimizer derives its reservoir stats from
/// FrameOutput records. Kept for callers using BitReservoirSolver directly.
struct ReservoirStats {
    std::size_t  frames_processed{0};
    std::size_t  frames_padded{0};
    std::size_t  frames_flushed{0};
    std::size_t  constraint_violations{0};
    BitCount     peak_reservoir_bits{0};
    BitCount     total_borrowed_bits{0};
    std::chrono::microseconds solve_time{0};
    /// Diagnostic prefix-sum allocations that failed. The solver result
    /// stays valid: forward_pass() never reads those buffers.
    std::size_t prefix_sum_failures{0};
    // fill_reservoir diagnostics now live on OptimizeStats
    // (frames_fill_reservoir_enlarged) — the solver no longer
    // participates in that transform.
};

// ============================================================================
//  The solver
// ============================================================================
//
//  Algorithm: Sliding Window Reservoir
//  -----------------------------------
//
//  Let `cap[i]`  = slot_bits[i]      (bits available in frame i).
//  Let `need[i]` = main_data_bits[i] (bits required by frame i).
//  Let `pool[i]` = reservoir bits available before frame i is written.
//
//  Recurrence:
//
//      pool[0]      = 0
//      avail[i]     = cap[i] + pool[i]           // total bits available
//      borrow[i]    = max(0, need[i] - cap[i])   // bits taken from reservoir
//      pool[i+1]    = avail[i] - need[i]         // remaining for next frame
//      Constraint:  borrow[i] <= min(kMaxMainDataBegin * 8, pool[i])
//
//  This is a simple forward pass with O(n) complexity. The subtlety is
//  that `borrow[i]` must be *byte*-aligned (MP3 stores main_data_begin in
//  bytes), so we round up and re-solve locally when needed.
//
//  When `maximize_carryover == true`, we additionally try to *delay* the
//  padding decision: if a frame has surplus capacity, we keep it in the
//  pool rather than padding now, allowing a later over-budget frame to
//  borrow it. This is a greedy optimal for the LP relaxation.
//
// ============================================================================
//  Canonical reservoir pre-flight walk — SINGLE SOURCE OF TRUTH
// ---------------------------------------------------------------------------
//  can_satisfy() and detail::find_reservoir_failure() share this single
//  walk, so diagnostics cannot drift from what the pre-check computed.
//
//  Necessary condition only: policy-specific padding decisions are made by
//  forward_pass(). solve() remains the authoritative entry point.
// ============================================================================
namespace detail {
// ONE canonical byte-domain reservoir step shared by
// forward_pass(), verify_round_trip() and reservoir_preflight().
[[nodiscard]] constexpr u32
reservoir_clamp(u32 carry, u32 soft, const FrameInput* next) noexcept
{
    u32 r = (carry > soft) ? soft : carry;
    if (next != nullptr) {
        const u32 nf = static_cast<u32>(next->max_main_data_begin) * 8u;
        const u32 nn = (next->main_data_bits.value + 7u) & ~7u;
        if (r > nf) r = nf;
        if (r > nn) r = nn;
    }
    return r;
}
struct ReservoirStep {
    u32  cap{0}, need{0}, hard{0};
    u32  borrow{0}, mdb{0}, carry{0}, padding{0};
    bool ok{true};
};
[[nodiscard]] inline ReservoirStep
reservoir_step(const FrameInput& f, const FrameInput* next,
               u32 pool, u32 soft, bool maximize,
               bool flush, bool minimize) noexcept
{
    ReservoirStep s{};
    s.cap  = static_cast<u32>(align_down(f.slot_bits.value, 8u));
    s.need = byte_aligned_bits(f.main_data_bits.value);
    s.hard = static_cast<u32>(f.max_main_data_begin) * 8u;
    s.mdb  = pool;
    if (s.need > s.cap) {
        s.borrow = s.need - s.cap;
        if (s.borrow > s.hard || s.borrow > pool) { s.ok = false; return s; }
    }
    const std::int64_t raw = static_cast<std::int64_t>(pool)
        + static_cast<std::int64_t>(s.cap)
        - static_cast<std::int64_t>(s.need);
    if (raw < 0) { s.ok = false; return s; }
    u32 carry = 0;
    if (!flush && !minimize) {
        const u32 base = maximize
            ? static_cast<u32>(raw)
            : ((s.cap >= s.need) ? pool
               : ((pool >= s.borrow) ? (pool - s.borrow) : 0u));
        // surplus_cap is the hard ceiling for the carry. Clamping BEFORE
        // the hint arithmetic keeps `surplus_cap - carry` non-negative by
        // construction, so the negative-hint branch cannot underflow.
        const u32 surplus_cap = s.cap + s.mdb - s.need;
        carry = std::min(reservoir_clamp(base, soft, next), surplus_cap);
        if (f.reservoir_hint != 0) {
            const u32 pad_avail = (s.cap >= s.need) ? (s.cap - s.need) : 0u;
            if (f.reservoir_hint > 0) {
                const u32 want = static_cast<u32>(f.reservoir_hint) * 8u;
                carry += std::min(pad_avail, want);
            } else {
                const u32 extra = static_cast<u32>(
                    -static_cast<std::int64_t>(f.reservoir_hint)) * 8u;
                const u32 cur_pad = surplus_cap - carry;
                const u32 room = (pad_avail > cur_pad) ? (pad_avail - cur_pad) : 0u;
                const u32 take = std::min(room, extra);
                carry = (carry >= take) ? (carry - take) : 0u;
            }
            carry = reservoir_clamp(carry, soft, next);
        }
        if (carry > surplus_cap) carry = surplus_cap;
        if (f.forces_flush) carry = 0;
    }
    s.carry   = carry;
    s.padding = s.cap + s.mdb - s.need - carry;
    return s;
}
// ONE raw FrameInput builder + ONE surplus->hint formula.
[[nodiscard]] inline FrameInput
make_frame_input_raw(u32 main_data_bits, usize slot_bytes,
                     u16 max_mdb, bool forces_flush,
                     u16 original_mdb, std::int16_t hint) noexcept
{
    FrameInput in{};
    in.main_data_bits.value       = byte_aligned_bits(main_data_bits);
    in.slot_bits                  = ByteCount{static_cast<u32>(slot_bytes)}.to_bits();
    in.max_main_data_begin        = max_mdb;
    in.forces_flush               = forces_flush;
    in.original_main_data_begin   = original_mdb;
    in.reservoir_hint             = hint;
    return in;
}
[[nodiscard]] inline std::int16_t
surplus_hint(usize bare_main_bytes, bool padding,
             u32 main_data_bits, PlacementPolicy placement) noexcept
{
    const std::int64_t surplus = static_cast<std::int64_t>(bare_main_bytes)
        + (padding ? 1 : 0)
        - static_cast<std::int64_t>((byte_aligned_bits(main_data_bits) + 7u) / 8u);
    return compute_reservoir_hint_bytes(placement, surplus);
}

struct ReservoirPreflight {
    bool  ok{true};
    usize frame_index{0};
    u32   need_bits{0};
    u32   slot_bits{0};
    u32   pool_bits{0};
    u32   borrow_bits{0};
    u32   deficit_bits{0};
    u32   hard_limit_bits{kMaxReservoirBits};
};
[[nodiscard]] inline ReservoirPreflight
reservoir_preflight(std::span<const FrameInput> input,
                    u32 soft_limit_bits,
                    bool maximize = true,
                    bool flush = false,
                    bool minimize = false) noexcept
{
    ReservoirPreflight r{};
    if (input.empty()) { r.ok = false; return r; }
    u32 pool = 0;
    for (usize i = 0; i < input.size(); ++i) {
        const FrameInput& f = input[i];
        const FrameInput* nxt =
            (i + 1 < input.size()) ? &input[i + 1] : nullptr;
        const auto s = reservoir_step(
            f, nxt, pool, soft_limit_bits, maximize, flush, minimize);
        if (!s.ok) {
            r.ok              = false;
            r.frame_index     = i;
            r.need_bits       = f.main_data_bits.value;
            r.slot_bits       = f.slot_bits.value;
            r.pool_bits       = pool;
            r.borrow_bits     = s.borrow;
            r.deficit_bits    = (s.need > s.cap) ? (s.need - s.cap) : 0u;
            r.hard_limit_bits = s.hard;
            return r;
        }
        pool = s.carry;
    }
    return r;
}
} // namespace detail

class BitReservoirSolver {
public:
    // -------------------------------------------------------------------
    //  Construction / special members
    // -------------------------------------------------------------------

    explicit BitReservoirSolver(ReservoirConfig cfg = {}) noexcept
        : cfg_(cfg)
        , soft_limit_bits_(cfg.soft_reservoir_limit.value != 0
                               ? cfg.soft_reservoir_limit
                               : BitCount{kMaxReservoirBits}) {}

    BitReservoirSolver(const BitReservoirSolver&)                 = delete;
    BitReservoirSolver& operator=(const BitReservoirSolver&)     = delete;
    BitReservoirSolver(BitReservoirSolver&&) noexcept            = default;
    BitReservoirSolver& operator=(BitReservoirSolver&&) noexcept = default;
    ~BitReservoirSolver()                                        = default;

    // -------------------------------------------------------------------
    //  Solve (in-place, output preallocated by caller)
    // -------------------------------------------------------------------
    //
    //  Both spans must have identical length. The solver writes exactly
    //  `output.size()` FrameOutput records.
    //
    //  Defined in bit_reservoir.cpp.
    //
    [[nodiscard]] std::expected<ReservoirStats, ReservoirError>
    solve(std::span<const FrameInput> input,
          std::span<FrameOutput>      output) noexcept;

    // -------------------------------------------------------------------
    //  Convenience overload: allocate and return a vector of outputs.
    //  Defined in bit_reservoir.cpp.
    // -------------------------------------------------------------------
    [[nodiscard]] std::expected<std::vector<FrameOutput>, ReservoirError>
    solve(std::span<const FrameInput> input) noexcept;

    // -------------------------------------------------------------------
    //  Feasibility pre-check
    // -------------------------------------------------------------------
    //
    //  Returns true if `solve(input)` is expected to succeed. Runs
    //  the same reservoir accounting as `forward_pass()`, but writes
    //  nothing — O(n) time, O(1) extra memory. Useful for callers
    //  that want to reject obviously-infeasible streams before
    //  allocating output buffers.
    //
    //  Models the SAME policy as forward_pass() (maximize_carryover,
    //  prefer_immediate_flush, minimize_reservoir and the effective soft
    //  limit), so a flush policy (-r / -z / --streamable) can no longer
    //  pass the gate and then fail the solve. `solve()` remains the
    //  authoritative entry point; this is the cheap O(1)-memory gate.
    //
    //  Called by Mp3Optimizer::solve_reservoir_stream() and by both
    //  VBR/CBR converters (detail::solve_and_fill) as a cheap
    //  rejection path before any output buffer is allocated.
    //
    //  Defined in bit_reservoir.cpp.
    [[nodiscard]] bool
    can_satisfy(std::span<const FrameInput> input) const noexcept;

    // -------------------------------------------------------------------
    //  Accessors (trivial — defined inline)
    // -------------------------------------------------------------------
    [[nodiscard]] const ReservoirStats& last_stats() const noexcept {
        return last_stats_;
    }
    [[nodiscard]] const ReservoirConfig& config() const noexcept {
        return cfg_;
    }

    /// Read-only view of the running prefix sums of surplus and
    /// need bits. Filled by the most recent explicit call to
    /// compute_prefix_sums(); empty until then.
    ///
    /// Public API (external use only): lets callers implement
    /// O(1) feasibility pre-checks or attach running totals to
    /// diagnostic output. Not used by the in-tree optimizer.
    struct PrefixSumsView {
        std::span<const std::uint32_t> surplus;
        std::span<const std::uint32_t> need;
    };
    [[nodiscard]] PrefixSumsView last_prefix_sums() const noexcept {
        return PrefixSumsView{prefix_surplus_, prefix_need_};
    }
    /// False when the last compute_prefix_sums() was skipped (window above
    /// kMaxWindowFrames) or its buffers could not be allocated. Diagnostics
    /// degrade; solve() results are unaffected.
    [[nodiscard]] bool prefix_sums_available() const noexcept {
        return prefix_sums_ok_;
    }
    /// API extension (external use only): reconfigure between solves.
    void set_config(ReservoirConfig cfg) noexcept {
        cfg_ = cfg;
        // Всегда пересчитываем эффективный soft-limit: если
        // вызывающий передаёт 0, возвращаемся к жёсткому максимуму
        // (511 байт × 8 бит).
        soft_limit_bits_ = (cfg.soft_reservoir_limit.value != 0)
            ? cfg.soft_reservoir_limit
            : BitCount{kMaxReservoirBits};
    }

    // Fills `prefix_surplus_` and `prefix_need_` with running totals
    // of `surplus_bits()` and `main_data_bits` (SIMD kernel when
    // available). Pair with last_prefix_sums() to read the result.
    //
    // Called from solve() when verify_round_trip is set (diagnostic
    // prefix sums); skipped otherwise to avoid O(n) cost per solve.
    // Capped at kMaxWindowFrames to keep u32 accumulation overflow-free.
    void compute_prefix_sums(std::span<const FrameInput> input) noexcept;

private:
    // NOTE: compute_prefix_sums() is declared in the public section
    // above (see "Public API (external use only)"). Not duplicated
    // here to avoid a second declaration.

    // -------------------------------------------------------------------
    //  Forward pass — defined in bit_reservoir.cpp
    // -------------------------------------------------------------------
    //
    //  The core O(n) algorithm. Reads `input`, writes `output`, updates
    //  `stats_`. Returns an error if the constraints are unsatisfiable.
    //
    [[nodiscard]] std::expected<void, ReservoirError>
    forward_pass(std::span<const FrameInput> input,
                 std::span<FrameOutput>      output) noexcept;

    // -------------------------------------------------------------------
    //  Round-trip verification — defined in bit_reservoir.cpp
    // -------------------------------------------------------------------
    //
    //  Only called when `cfg_.verify_round_trip == true`. Checks four
    //  invariants on the produced output.
    //
    [[nodiscard]] std::expected<void, ReservoirError>
    verify_round_trip(std::span<const FrameInput>  input,
                      std::span<const FrameOutput> output) const noexcept;

    // -------------------------------------------------------------------
    //  Data members
    // -------------------------------------------------------------------
    ReservoirConfig cfg_;
    BitCount        soft_limit_bits_;
    ReservoirStats  stats_{};
    ReservoirStats  last_stats_{};

    // Scratch buffers, reused across calls to avoid per-call allocations.
    // They are sized once and grown as needed; see compute_prefix_sums().
    std::vector<std::uint32_t> prefix_surplus_;
    std::vector<std::uint32_t> prefix_need_;
    bool prefix_sums_ok_{true};
};


// ============================================================================
//  Free functions
// ============================================================================
//

/// Convenience: solve a stream in one call.
/// Defined in bit_reservoir.cpp.
[[nodiscard]] std::expected<std::vector<FrameOutput>, ReservoirError>
solve_reservoir(std::span<const FrameInput> input,
                ReservoirConfig             cfg = {});

/// Generic overload: accepts any random-access range of FrameInput.
/// Materialises the range and delegates to the span-based solver.
/// the FrameInputRange concept for external callers.
template <FrameInputRange R>
[[nodiscard]] inline MP3PACKER_API_EXTENSION std::expected<std::vector<FrameOutput>, ReservoirError>
solve_reservoir_range(R&& range, ReservoirConfig cfg = {}) {
// Contiguous ranges (vector / array / span) are solved in place:
// no materialisation copy. Only non-contiguous random-access
// ranges need the temporary vector.
if constexpr (std::ranges::contiguous_range<R>) {
return solve_reservoir(std::span<const FrameInput>{
std::ranges::data(range), std::ranges::size(range)}, cfg);
} else {
std::vector<FrameInput> materialised;
try {
materialised.assign(std::ranges::begin(range),
std::ranges::end(range));
} catch (...) {
return std::unexpected(ReservoirError::OutOfMemory);
}
return solve_reservoir(std::span<const FrameInput>{materialised}, cfg);
}
}

/// Generic in/out overload (FrameOutputRange). Exercised by the
/// self-test reservoir invariant; callers may preallocate output.
/// `out` must hold at least as many elements as `range`.
template <FrameInputRange R, FrameOutputRange O>
[[nodiscard]] inline MP3PACKER_API_EXTENSION std::expected<void, ReservoirError>
solve_reservoir_into(R&& range, O&& out, ReservoirConfig cfg = {}) {
if constexpr (std::ranges::contiguous_range<R>) {
const std::span<const FrameInput> in{
std::ranges::data(range), std::ranges::size(range)};
if (static_cast<std::size_t>(std::ranges::distance(out)) < in.size()) {
return std::unexpected(ReservoirError::InconsistentCapacity);
}
if constexpr (std::ranges::contiguous_range<O>) {
// Zero-allocation path: solve straight into the caller's buffer.
BitReservoirSolver solver{cfg};
auto rc = solver.solve(in, std::span<FrameOutput>{
std::ranges::data(out), in.size()});
if (!rc.has_value()) return std::unexpected(rc.error());
return {};
} else {
auto rc = solve_reservoir(in, cfg);
if (!rc.has_value()) return std::unexpected(rc.error());
auto it = std::ranges::begin(out);
for (const auto& o : *rc) { *it = o; ++it; }
return {};
}
} else {
std::vector<FrameInput> in;
try {
in.assign(std::ranges::begin(range), std::ranges::end(range));
} catch (...) {
return std::unexpected(ReservoirError::OutOfMemory);
}
if (static_cast<std::size_t>(std::ranges::distance(out)) < in.size()) {
return std::unexpected(ReservoirError::InconsistentCapacity);
}
auto rc = solve_reservoir(std::span<const FrameInput>{in}, cfg);
if (!rc.has_value()) return std::unexpected(rc.error());
auto it = std::ranges::begin(out);
for (const auto& o : *rc) { *it = o; ++it; }
return {};
}
}


// Forward declarations (defined in core/frame_packer.hpp). The geometry-aware
// overload below is defined out-of-line in bit_reservoir.cpp because the
// MpegVersion/ChannelMode enumerators are not available at this point of the
// include graph (bit_reservoir.hpp is included BY frame_packer.hpp).
enum class MpegVersion : std::uint8_t;
enum class ChannelMode : std::uint8_t;
/// Geometry-aware theoretical minimum: per-frame overhead is 4 header bytes
/// plus the side-info block (32/17 MPEG-1 stereo/mono, 17/9 MPEG-2 LSF).
/// 64-bit precise lower bound (no 4 GiB saturation). IN-TREE: feeds
/// OptimizeStats::theoretical_min_bytes (usize) directly.
[[nodiscard]] std::uint64_t
theoretical_minimum_bytes64(std::span<const FrameInput> input,
                            MpegVersion version, ChannelMode mode) noexcept;
[[nodiscard]] std::uint64_t
theoretical_minimum_bytes64_from_totals(std::uint64_t total_main_data_bits,
                                        usize frames,
                                        MpegVersion version,
                                        ChannelMode mode) noexcept;
/// API extension: u32-denominated wrapper (saturates at 4 GiB).
[[nodiscard]] ByteCount
theoretical_minimum_size(std::span<const FrameInput> input,
                         MpegVersion version, ChannelMode mode) noexcept;

/// Geometry-aware lower bound from pre-aggregated totals (O(1)
/// memory). Single source of truth shared by the span overload and
/// the streaming optimizer.
[[nodiscard]] ByteCount
theoretical_minimum_size_from_totals(std::uint64_t total_main_data_bits,
                                     usize frames,
                                     MpegVersion version,
                                     ChannelMode mode) noexcept;
/// Compute the theoretical minimum output size (in bytes) achievable by
/// *any* lossless re-packer, given the input frame data. This is a lower
/// bound used by tests and by the CLI's `--dry-run` mode.
/// Defined in bit_reservoir.cpp.
/// API extension (external use only): geometry-agnostic overload.
[[nodiscard]] ByteCount
theoretical_minimum_size(std::span<const FrameInput> input) noexcept;

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kMaxMainDataBegin == 511,
    "The 9-bit main_data_begin field allows up to 511 bytes of borrowing");

static_assert(kMaxWindowFrames >= 1024,
    "The window must be large enough to hold a typical MP3 frame group");

// Prefix sums accumulate slot_bits - need_bits per frame; the
// per-frame maximum is kMaxFrameBytes*8 (not kMaxMainDataBegin*8).
static_assert(
    static_cast<std::uint64_t>(kMaxWindowFrames)
        * static_cast<std::uint64_t>(kMaxFrameBytes)
        * std::uint64_t{8}
        <= static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()),
    "prefix sums must not overflow uint32_t (slot_bits max is kMaxFrameBytes*8)");

static_assert(std::is_trivially_copyable_v<BitCount>);
static_assert(std::is_trivially_copyable_v<ByteCount>);
static_assert(std::is_trivially_copyable_v<FrameInput>);
static_assert(std::is_trivially_copyable_v<FrameOutput>);
static_assert(std::is_trivially_copyable_v<ReservoirConfig>);

// ============================================================================
//  ReservoirPacker 
// ============================================================================
//
//  Two-pass bit-reservoir packing is implemented directly in
//  `Mp3Optimizer::pack_all_frames()` (optimizer.cpp), using
//  `FramePacker::encode_frame_audio()` and the extended
//  `FramePacker::pack_frame(..., preencoded_audio)` overload:
//
//      Pass 1:  concat_audio = Σ encode_frame_audio(frame[i])
//      Pass 2:  for each frame i:
//                   mdb_i = slot_start[i] − audio_start[i]
//                   pack_frame(..., mdb_i, ...,
//                              concat_audio[slot_start .. slot_end])
//
//  A standalone `ReservoirPacker` class is intentionally NOT
//  provided: it would need to know about FramePacker, DecodedFrame,
//  and ByteVector — all of which live above bit_reservoir.hpp in
//  the dependency graph. Extracting the class would either invert
//  that layering or force forward declarations for types the
//  solver has no business knowing about. The inline location in
//  optimizer.cpp keeps the dependency graph acyclic and is covered
//  by the --self-test invariants "two_phase_api" / "frame_packer_api"
//  and scripts/test_regression.sh.
//
//  Callers who want reservoir-aware packing should use
//  `Mp3Optimizer::optimize()` — not construct a ReservoirPacker.

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_BIT_RESERVOIR_HPP