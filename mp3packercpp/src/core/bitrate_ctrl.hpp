// ============================================================================
//  mp3packercpp — Bitrate and data-placement control
//  ---------------------------------------------------------------------------
//  This header defines the per-frame bitrate and padding policies that
//  correspond to three command-line switches of the original `mp3packer`:
//
//      -b n      Set minimum bitrate to `n` kbps.
//      -r        Push surplus data into *earlier* frames (backward bias).
//      -R        Push surplus data into *later* frames  (forward bias).
//
//  These switches give the user fine-grained control over the trade-off
//  between file size, decoder compatibility, and seekability. They are
//  implemented by two independent mechanisms:
//
//      1. **Bitrate floor** (via `-b`): every frame's bitrate index is
//         raised to at least the requested minimum. This inflates the
//         file but is required for decoders that expect a specific
//         minimum bitrate (e.g., some car stereos refuse to play
//         anything below 128 kbps).
//
//      2. **Placement policy** (via `-r` / `-R`): when a frame has
//         surplus capacity (its slot is larger than its payload), the
//         surplus can be left in the bit reservoir for *future* frames
//         (forward bias) or can be *consumed* by the current frame as
//         padding (backward bias). The reservoir solver makes this
//         decision for each frame; the policy biases its choice.
//
//  Interaction with other modules
//  ------------------------------
//  The `BitrateController` sits *before* the reservoir solver in the
//  pipeline:
//
//      FrameMeasurements
//           │
//           ▼
//      BitrateController  ◄── bitrate_ctrl.hpp (this file)
//           │
//           ▼  rewritten FrameHeaders
//      VbrToCbrConverter / CbrToVbrConverter  (optional)
//           │
//           ▼
//      BitReservoirSolver
//           │
//           ▼  main_data_begin[]
//      FramePacker
//
//  The controller does not touch audio data. It only rewrites header
//  fields (bitrate index, padding bit) and produces per-frame padding
//  hints that the reservoir solver takes into account via the
//  `ReservoirConfig` extension.
//
//  Compatibility with the original mp3packer
//  -----------------------------------------
//  The original tool exposes these switches through a single `-b`, `-r`,
//  `-R` interface. We mirror that at the CLI level (see `cli/main.cpp`),
//  while keeping the underlying machinery modular and testable.
//
//  References
//  ----------
//    - "mp3packer" by Reed Wilson — command-line switch semantics
//    - ISO/IEC 11172-3:1993, §2.4.1.3 (bitrate index semantics)
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_BITRATE_CTRL_HPP
#define MP3PACKER_CORE_BITRATE_CTRL_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/frame_packer.hpp"
#include "core/mpeg_tables.hpp"
#include "core/placement.hpp"     // PlacementPolicy
#include "core/types.hpp"
#include "core/vbr_cbr.hpp"

namespace mp3packer::core {

// ============================================================================
//  Compile-time constants
// ============================================================================

/// Minimum legal bitrate index. Alias for mpeg_tables::kMinBitrateIndex.
inline constexpr u8 kBitrateIdxMin = mpeg_tables::kMinBitrateIndex;

/// Maximum legal bitrate index. Alias for mpeg_tables::kMaxBitrateIndex.
inline constexpr u8 kBitrateIdxMax = mpeg_tables::kMaxBitrateIndex;

/// Number of valid CBR bitrate indices (1..14).
inline constexpr usize kNumValidBitrates = mpeg_tables::kNumValidBitrates;


// ============================================================================
//  Error type
// ============================================================================

enum class BitrateCtrlError : u8 {
    Ok = 0,
    EmptyInput,
    SizeMismatch,            // input spans have different lengths
    InvalidBitrate,          // bitrate not in the MPEG table
    BitrateTooLow,           // target below the frame's minimum requirement
    InconsistentVersion,     // frames disagree on MPEG version
    InconsistentSampleRate,  // frames disagree on sample rate
    InconsistentChannelMode, // frames disagree on channel mode
    OutOfMemory,             // allocation failure (vector resize / insert)
};

[[nodiscard]] constexpr std::string_view
to_string(BitrateCtrlError e) noexcept
{
    switch (e) {
        case BitrateCtrlError::Ok:                     return "ok";
        case BitrateCtrlError::EmptyInput:             return "empty input";
        case BitrateCtrlError::SizeMismatch:           return "size mismatch";
        case BitrateCtrlError::InvalidBitrate:         return "invalid bitrate";
        case BitrateCtrlError::BitrateTooLow:          return "bitrate too low for frame";
        case BitrateCtrlError::InconsistentVersion:    return "inconsistent MPEG version";
        case BitrateCtrlError::InconsistentSampleRate: return "inconsistent sample rate";
        case BitrateCtrlError::InconsistentChannelMode:return "inconsistent channel mode";
        case BitrateCtrlError::OutOfMemory:            return "out of memory";
    }
    return "unknown";
}

// ============================================================================
//  Placement policy
// ============================================================================
//
//  When a frame has surplus capacity, one of two things can happen:
//
//    * The surplus is added to the reservoir (available to *future*
//      frames). This corresponds to `-R`.
//
//    * The surplus is consumed by the current frame as padding. This
//      corresponds to `-r`.
//
//  The reservoir solver already implements both behaviors (via
//  `ReservoirConfig::maximize_carryover`). The `PlacementPolicy` here
//  biases the solver's per-frame decision.
//

// PlacementPolicy is defined in core/placement.hpp (extracted to
// break the bitrate_ctrl -> vbr_cbr -> bit_reservoir include chain)
// and included directly above.

// ============================================================================
//  Padding granularity
// ============================================================================
//
//  MP3 frames can be padded to any byte boundary; the padding bit selects
//  between `base_size` and `base_size + 1` bytes. We expose a knob to
//  control how aggressively padding is used:
//
//    * `ByteAligned`: pad only to reach a byte boundary. Minimal padding.
//    * `TwoByteAligned`: pad to a 2-byte boundary (for decoders that
//      cache whole 16-bit words).
//    * `SlotDefault`: preserve the original padding bit (default).
//      Fastest path; `compute_padding()` is not invoked.
//

enum class PaddingGranularity : u8 {
    ByteAligned    = 1,
    TwoByteAligned = 2,
    SlotDefault       = 0,   // 0 is a sentinel meaning "no explicit alignment"
};

[[nodiscard]] constexpr std::string_view
to_string(PaddingGranularity g) noexcept
{
    switch (g) {
        case PaddingGranularity::ByteAligned:    return "byte";
        case PaddingGranularity::TwoByteAligned: return "2-byte";
        case PaddingGranularity::SlotDefault:       return "slot-default";
    }
    return "?";
}

// ============================================================================
//  Configuration
// ============================================================================

struct BitrateCtrlConfig {
    // -------------------------------------------------------------------
    //  Bitrate floor (-b)
    // -------------------------------------------------------------------
    /// If true, enforce a minimum bitrate on every frame.
    bool enforce_min_bitrate{false};

    /// The minimum bitrate in kbps. Must be a valid MPEG bitrate for the
    /// stream's version (checked at runtime). Ignored if
    /// `enforce_min_bitrate` is false.
    u32 min_bitrate_kbps{0};

    /// If true, apply the floor even to the first (XING) frame.
    /// Usually false — the first frame is metadata and has no audio.
    bool apply_floor_to_first_frame{false};

    // -------------------------------------------------------------------
    //  Data placement (-r / -R)
    // -------------------------------------------------------------------
    PlacementPolicy placement{PlacementPolicy::Balanced};

    /// Padding granularity. Defaults to preserving the original
    /// padding bit, so -b / -r / -R do not silently rewrite the
    /// padding schedule. Set to ByteAligned explicitly when a
    /// deterministic byte-aligned output is required (e.g. for
    /// CBR conversion, which sets it via VbrToCbrConverter).
    /// API extension: only SlotDefault is reachable from the CLI.
    /// ByteAligned / TwoByteAligned are library-only knobs.
    PaddingGranularity padding_granularity{PaddingGranularity::SlotDefault};

    /// If true, the padding decision is applied uniformly across the
    /// whole stream: either *every* frame is padded, or none is.
    ///
    /// The post-pass in `compute()` forces "all padded" when at
    /// least one frame required padding, "none" otherwise. This can
    /// increase output size by up to one byte per frame compared
    /// with the per-frame decision; use it only when a downstream
    /// consumer (hardware decoder, legacy firmware) requires a
    /// fixed frame stride.
    bool force_uniform_padding{false};

    // -------------------------------------------------------------------
    //  Reservoir interaction
    // -------------------------------------------------------------------
    /// If true (default), make_reservoir_config() derives a
    /// ReservoirConfig from `placement` and `verify_application`.
    /// If false, it returns a default-constructed ReservoirConfig,
    /// signalling that the caller has already configured the
    /// reservoir solver themselves (advanced use: a policy that
    /// PlacementPolicy cannot express).
    bool adjust_reservoir_config{true};

    /// If true, reject frames whose payload exceeds even the maximum
    /// slot capacity (framebytes * 8). If false, the frame is silently
    /// clamped to its original bitrate.
    bool strict_fit{true};

    // -------------------------------------------------------------------
    //  Verification
    // -------------------------------------------------------------------
    /// If true, verify that bitrate floors were applied as expected.
    /// Adds an O(n) pass, useful in tests.
    bool verify_application{false};
};

// ============================================================================
//  Statistics
// ============================================================================

struct BitrateCtrlStats {
    /// Total frames processed.
    usize frames_processed{0};

    /// Frames whose bitrate was raised due to the floor.
    usize frames_raised{0};


    /// Frames whose padding was modified.
    usize frames_repadded{0};

    /// Total padding bytes added.
    u64 total_padding_bytes_added{0};

    /// Frames that could not fit even at the maximum bitrate.
    /// API extension (external use only): frames_too_large / applied_policy are diagnostics for external
    /// callers; compute() records them but the optimizer does not read them.
    usize frames_too_large{0};

    // Incremented by apply() when a directive lowers the header's
    // bitrate index (either via FrameDirective::bitrate_lowered or by
    // comparing indices). compute() never emits lowering directives
    // today (shrink_frame_bitrates rewrites headers directly), so this
    // stays zero in-tree; external callers can feed custom lowering
    // directives through apply().
    usize frames_lowered{0};

    /// Placement policy actually applied (may differ from config if the
    /// policy was reinterpreted).
    PlacementPolicy applied_policy{PlacementPolicy::Balanced};
};

// ============================================================================
//  Per-frame directive
// ============================================================================
//
//  For each input frame, the controller emits a `FrameDirective`. This
//  tells the downstream (VBR/CBR converter, reservoir solver, packer)
//  exactly what to do with the frame:
//
//    * Which bitrate index to use in the header.
//    * Whether the padding bit should be set.
//    * An optional `reservoir_hint` biasing the solver.
//

struct FrameDirective {
    /// Optional reservoir bias, in bytes. Range: [-511, +511]
    /// (kMaxMainDataBegin). Positive = "try to leave this many
    /// bytes in the reservoir"; negative = "try to flush this many
    /// bytes to padding now". The solver uses this as a soft
    /// preference, not a hard constraint.
    ///
    /// Field order is chosen so that the whole struct fits in
    /// 8 bytes (see the static_assert at the bottom of this
    /// header).
    i32 reservoir_hint{0};

    /// The bitrate index (1..14) to write in the frame header.
    u8 bitrate_idx{0};

    /// Whether the padding bit should be set.
    bool padding{false};

    /// Set to true if the original frame's bitrate was raised (for
    /// statistics / diagnostics).
    bool bitrate_raised{false};

    /// Set to true if the original frame's bitrate was lowered (should
    /// normally be false).
    bool bitrate_lowered{false};

    [[nodiscard]] constexpr bool operator==(const FrameDirective&) const noexcept = default;
};

// ============================================================================
//  The controller
// ============================================================================
//
//  Usage:
//
//      BitrateCtrlConfig cfg;
//      cfg.enforce_min_bitrate = true;
//      cfg.min_bitrate_kbps    = 128;
//      cfg.placement           = PlacementPolicy::PushBackward;
//
//      BitrateController ctrl{cfg};
//      auto directives = ctrl.compute(measurements, headers);
//      if (!directives) { /* handle error */ }
//
//  The controller is stateless between calls (aside from a stats member
//  that accumulates across calls for the caller's convenience).
//
class BitrateController {
public:
    // -------------------------------------------------------------------
    //  Construction
    // -------------------------------------------------------------------
    explicit BitrateController(BitrateCtrlConfig cfg = {}) noexcept
        : cfg_(cfg) {}

    BitrateController(const BitrateController&)            = delete;
    BitrateController& operator=(const BitrateController&) = delete;
    BitrateController(BitrateController&&) noexcept        = default;
    BitrateController& operator=(BitrateController&&) noexcept = default;
    ~BitrateController() = default;

    // -------------------------------------------------------------------
    //  Main entry point
    // -------------------------------------------------------------------
    //
    //  Computes a per-frame directive array from the input measurements
    //  and headers.
    //
    //  Both input spans must have the same length. The output vector is
    //  resized to the same length.
    //
    [[nodiscard]] std::expected<std::vector<FrameDirective>, BitrateCtrlError>
    compute(std::span<const FrameMeasurement> measurements,
            std::span<const FrameHeader>      headers) noexcept;

    // -------------------------------------------------------------------
    //  Apply directives to a vector of headers
    // -------------------------------------------------------------------
    //
    //  Convenience: apply the directives to a mutable span of headers,
    //  rewriting their `bitrate_idx` and `padding` fields. The rest of
    //  each header is preserved.
    //
    [[nodiscard]] std::expected<void, BitrateCtrlError>
    apply(std::span<const FrameDirective> directives,
          std::span<FrameHeader>          headers) const noexcept;

    // -------------------------------------------------------------------
    //  Reservoir configuration adapter
    // -------------------------------------------------------------------
    //
    //  Produces a `ReservoirConfig` that matches the current placement
    //  policy. This is what the optimizer uses to prime the reservoir
    //  solver.
    //
    [[nodiscard]] ReservoirConfig
    make_reservoir_config() const noexcept;

    // -------------------------------------------------------------------
    //  Accessors
    // -------------------------------------------------------------------
    [[nodiscard]] const BitrateCtrlConfig& config() const noexcept {
        return cfg_;
    }
    /// API extension (external use only): reconfigure between runs.
    void set_config(BitrateCtrlConfig cfg) noexcept { cfg_ = cfg; }

    [[nodiscard]] const BitrateCtrlStats& stats() const noexcept {
        return stats_;
    }
    /// API extension (external use only): stats reuse for embedders.
    void reset_stats() noexcept { stats_ = {}; }

    // -------------------------------------------------------------------
    //  Static helpers
    // -------------------------------------------------------------------

    /// Check whether `kbps` is a valid MPEG-1/2 Layer III bitrate for the
    /// given version.
    [[nodiscard]] static bool
    is_valid_bitrate(MpegVersion version, u32 kbps) noexcept;

    /// Find the smallest valid bitrate index whose kbps >= `min_kbps`.
    /// Returns 0 if none exists.
    [[nodiscard]] static u8
    find_min_bitrate_index(MpegVersion version, u32 min_kbps) noexcept;

    /// Find the largest valid bitrate index whose kbps <= `max_kbps`.
    /// Returns 0 if none exists.
    ///
    /// Used by Mp3Optimizer::shrink_frame_bitrates() to cap per-frame
    /// lowering at the stream's original maximum bitrate; also
    /// available to external callers picking a rate under a ceiling.
    [[nodiscard]] static u8
    find_max_bitrate_index(MpegVersion version, u32 max_kbps) noexcept;

    /// Compute the number of bytes required by a frame's payload, given
    /// its bitrate index. Returns `std::nullopt` if the payload does not
    /// fit even at the given index.
    [[nodiscard]] static std::optional<usize>
    compute_frame_size(MpegVersion   version,
                       ChannelMode   mode,
                       u32           sample_rate_hz,
                       u8            bitrate_idx,
                       bool          padding,
                       usize         payload_bytes,
                       bool          has_crc = true) noexcept;

private:
    // -------------------------------------------------------------------
    //  Internal helpers
    // -------------------------------------------------------------------

    /// Apply the bitrate floor to a single frame. Updates `directive`
    /// in place and returns the amount of the raise (in kbps).
    [[nodiscard]] u32
    apply_bitrate_floor(const FrameMeasurement& m,
                        const FrameHeader&      h,
                        FrameDirective&         directive) const noexcept;

    /// Apply the placement policy to a single frame. Updates `directive`
    /// in place. Currently only sets the reservoir hint.
    void apply_placement_policy(const FrameMeasurement& m,
                                const FrameHeader&      h,
                                FrameDirective&         directive) const noexcept;

    /// Compute the padding bit for a frame given its payload and target
    /// bitrate index.
    [[nodiscard]] bool
    compute_padding(const FrameMeasurement& m,
                    MpegVersion             version,
                    ChannelMode             mode,
                    u32                     sample_rate_hz,
                    u8                      bitrate_idx,
                    bool                    has_crc = true) const noexcept;

    // -------------------------------------------------------------------
    //  Data members
    // -------------------------------------------------------------------
    BitrateCtrlConfig        cfg_;
    // `apply()` is const but may increment frames_lowered;
    // stats_ is therefore mutable.
    mutable BitrateCtrlStats stats_{};
};

// ============================================================================
//  Free functions
// ============================================================================

/// Parse a `-b` switch argument. Accepts either a numeric kbps value
/// ("128") or a value with a "kbps" suffix ("128kbps"). Returns the
/// numeric kbps value, or `InvalidBitrate` on failure.
[[nodiscard]] std::expected<u32, BitrateCtrlError>
parse_bitrate_arg(std::string_view arg) noexcept;

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(std::is_trivially_copyable_v<FrameDirective>);
static_assert(std::is_trivially_copyable_v<BitrateCtrlConfig>);
static_assert(std::is_trivially_copyable_v<BitrateCtrlStats>);
static_assert(sizeof(FrameDirective) <= 8,
    "FrameDirective must pack into 8 bytes for cache-friendly batch processing");

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_BITRATE_CTRL_HPP