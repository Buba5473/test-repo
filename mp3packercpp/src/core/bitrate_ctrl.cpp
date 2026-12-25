// ============================================================================
//  mp3packercpp — Bitrate and data-placement control implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the BitrateController class and the two
//  free functions declared in `bitrate_ctrl.hpp`:
//
//      BitrateController::compute()               — main entry point
//      BitrateController::apply()                 — rewrite headers
//      BitrateController::make_reservoir_config() — adapter
//      BitrateController::is_valid_bitrate()      — static validator
//      BitrateController::find_min_bitrate_index()
//      BitrateController::find_max_bitrate_index()
//      BitrateController::compute_frame_size()
//      BitrateController::apply_bitrate_floor()    — private
//      BitrateController::apply_placement_policy() — private
//      BitrateController::compute_padding()        — private
//      parse_bitrate_arg()                         — free function
//
//  Design notes
//  ------------
//  * All bitrate lookups go through core/mpeg_tables.hpp (single source of
//    truth). The legacy `kBitratesMpeg1` / `kBitratesMpeg2` aliases are kept
//    for the static_asserts at the bottom of this file.
//
//  * compute_frame_size() accepts an optional `has_crc` flag. When true, the
//    2-byte CRC field is subtracted from the main-data capacity
//    (MPEG-1 Layer III only).
//
//  * apply_placement_policy() uses compute_reservoir_hint_bytes() from
//    bit_reservoir.hpp — the single clamp-to-511 implementation.
//
//  * make_reservoir_config() delegates to the shared
//    ::mp3packer::core::make_reservoir_config(PlacementPolicy).
//
//  * All public methods are `noexcept`. Internal `std::vector` operations
//    are wrapped in try/catch and converted to `OutOfMemory` errors.
//
//  License: MIT
// ============================================================================

#include "core/bitrate_ctrl.hpp"
#include "core/mpeg_tables.hpp"
#include "platform/unicode_path.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>


MP3PACKER_WARN_CONVERSION_PUSH

namespace mp3packer::core {

// ============================================================================
//  Anonymous namespace: lookup tables and helpers
// ============================================================================

namespace {
// Canonical tables (single source of truth: core/mpeg_tables.hpp).
// Tables accessed via mpeg_tables::kBitrateTableMpeg{1,2}
// and mpeg_tables::kSampleRateTableMpeg{1,2} (single source).
using mpeg_tables::bitrate_table;  // shared canonical helper

[[nodiscard]] constexpr u32
kbps_for_index(MpegVersion v, u8 idx) noexcept
{
    return mpeg_tables::bitrate_kbps(v, idx);
}

[[nodiscard]] constexpr usize
frame_bytes_for(MpegVersion   v,
                u32           sample_rate_hz,
                u32           kbps,
                bool          padding) noexcept
{
    return mpeg_tables::frame_bytes(v, sample_rate_hz, kbps, padding);
}

} // anonymous namespace

// ============================================================================
//  BitrateController::compute
// ============================================================================

std::expected<std::vector<FrameDirective>, BitrateCtrlError>
BitrateController::compute(
    std::span<const FrameMeasurement> measurements,
    std::span<const FrameHeader>      headers) noexcept
{
    if (measurements.empty()) {
        return std::unexpected(BitrateCtrlError::EmptyInput);
    }
    if (measurements.size() != headers.size()) {
        return std::unexpected(BitrateCtrlError::SizeMismatch);
    }

    if (cfg_.enforce_min_bitrate) {
        const MpegVersion v = headers[0].version;
        if (!is_valid_bitrate(v, cfg_.min_bitrate_kbps)) {
            return std::unexpected(BitrateCtrlError::InvalidBitrate);
        }
    }

    // Every frame must agree on version / sample rate / mode.
    {
        const MpegVersion  v_ref  = headers[0].version;
        const u32          sr_ref = headers[0].sample_rate_hz();
        const ChannelMode  m_ref  = headers[0].mode;

        for (usize i = 1; i < headers.size(); ++i) {
            if (headers[i].version != v_ref) {
                return std::unexpected(BitrateCtrlError::InconsistentVersion);
            }
            if (headers[i].sample_rate_hz() != sr_ref) {
                return std::unexpected(BitrateCtrlError::InconsistentSampleRate);
            }
            // Legal MP3 streams may switch between the three
            // 2-channel modes (Stereo / JointStereo / DualChannel)
            // mid-stream: they share the same side-info layout.
            // Only Mono <-> Stereo is truly inconsistent, because
            // the side-info block size changes between mono and
            // stereo. Rejecting Stereo<->JointStereo<->DualChannel
            // here contradicted Mp3Parser, which accepts them.
            const bool cur_mono = (headers[i].mode == ChannelMode::Mono);
            const bool ref_mono = (m_ref == ChannelMode::Mono);
            if (cur_mono != ref_mono) {
                return std::unexpected(BitrateCtrlError::InconsistentChannelMode);
            }
        }
    }

    std::vector<FrameDirective> directives;
    try {
        directives.resize(measurements.size());
    } catch (...) {
        return std::unexpected(BitrateCtrlError::OutOfMemory);
    }

    stats_ = BitrateCtrlStats{};
    stats_.frames_processed = measurements.size();
    stats_.applied_policy   = cfg_.placement;

    const MpegVersion  version   = headers[0].version;
    const ChannelMode  mode      = headers[0].mode;
    const u32          sr        = headers[0].sample_rate_hz();

    for (usize i = 0; i < measurements.size(); ++i) {
        const FrameMeasurement& m = measurements[i];
        const FrameHeader&      h = headers[i];

        FrameDirective& d = directives[i];

        d.bitrate_idx      = h.bitrate_idx;
        d.padding          = h.padding;
        d.reservoir_hint   = 0;
        d.bitrate_raised   = false;
        d.bitrate_lowered  = false;

        // ParsedStream::frames excludes XING/VBRI metadata frames, so
        // index 0 is a real audio frame. The floor is applied to it only
        // when apply_floor_to_first_frame is set (library callers may
        // pass a stream that still contains a metadata frame).
        // Position 0 is always the first frame of the passed array;
        // honour an explicit flag as well (producers that stream
        // sub-arrays may leave it unset).
        const bool is_first = m.is_first || (i == 0);
        if (!is_first || cfg_.apply_floor_to_first_frame) {
            const u32 raised_kbps = apply_bitrate_floor(m, h, d);
            if (raised_kbps > 0) {
                stats_.frames_raised++;
            }
        }

        // Verify the payload actually fits (CRC accounted for).
        {
            const auto fit = compute_frame_size(
                version, mode, sr, d.bitrate_idx, d.padding,
                m.payload_bytes, h.has_crc);
            if (!fit.has_value()) {
                const auto fit_pad = compute_frame_size(
                    version, mode, sr, d.bitrate_idx, true,
                    m.payload_bytes, h.has_crc);
                if (fit_pad.has_value()) {
                    d.padding = true;
                } else if (cfg_.strict_fit) {
                    stats_.frames_too_large++;
                    return std::unexpected(BitrateCtrlError::BitrateTooLow);
                }
            }
        }

        if (cfg_.padding_granularity != PaddingGranularity::SlotDefault) {
            d.padding = compute_padding(m, version, mode, sr,
                                        d.bitrate_idx, h.has_crc);
            }

        apply_placement_policy(m, h, d);
    }

    // ---- Post-pass: force uniform padding if requested --------------
    //  The MPEG padding bit is per-frame, so an "all padded" or
    //  "none padded" schedule is the only strictly uniform option.
    //  Applying padding to every frame is always safe (it only
    //  increases slot capacity); applying none is safe iff no frame
    //  required padding to fit. We choose "all padded" when any
    //  frame needs it, "none" otherwise.
    //
    if (cfg_.force_uniform_padding && !directives.empty()) {
        bool any_required = false;
        for (const auto& d : directives) {
            if (d.padding) { any_required = true; break; }
        }
        // Only force "all padded" when at least one frame truly
        // requires it; otherwise strip the occasional padded frame.
        const bool uniform = any_required;
        usize changed = 0;
        for (auto& d : directives) {
            if (d.padding != uniform) {
                d.padding = uniform;
                ++changed;
            }
        }
        if (changed > 0) {
            // Padding accounting happens once, after the post-pass.
        }
    }

    // Single final padding accounting (no double count with the post-pass).
    for (usize i = 0; i < directives.size(); ++i) {
        if (directives[i].padding != headers[i].padding) {
            ++stats_.frames_repadded;
            if (directives[i].padding) ++stats_.total_padding_bytes_added;
        }
    }
    return directives;
}

// ============================================================================
//  BitrateController::apply
// ============================================================================

std::expected<void, BitrateCtrlError>
BitrateController::apply(
    std::span<const FrameDirective> directives,
    std::span<FrameHeader>          headers) const noexcept
{
    if (directives.size() != headers.size()) {
        return std::unexpected(BitrateCtrlError::SizeMismatch);
    }

    for (usize i = 0; i < directives.size(); ++i) {
        const FrameDirective& d = directives[i];
        FrameHeader&          h = headers[i];

        if (!mpeg_tables::is_valid_bitrate_index(d.bitrate_idx)) {
            return std::unexpected(BitrateCtrlError::InvalidBitrate);
        }

        if (d.bitrate_lowered || d.bitrate_idx < h.bitrate_idx) {
            ++stats_.frames_lowered;
        }
        // A directive flagged as a raise must not lower the index.
        // compute() already counts raises; apply() only validates.
        if (d.bitrate_raised && d.bitrate_idx < h.bitrate_idx) {
            return std::unexpected(BitrateCtrlError::InvalidBitrate);
        }
        h.bitrate_idx = mask_to<u8, 4>(d.bitrate_idx);
        h.padding     = d.padding;
    }

    // cfg_.verify_application post-pass: confirm every directive landed.
    if (cfg_.verify_application) {
        for (usize i = 0; i < directives.size(); ++i) {
            if (headers[i].bitrate_idx != directives[i].bitrate_idx
                || headers[i].padding != directives[i].padding) {
                return std::unexpected(BitrateCtrlError::InvalidBitrate);
            }
        }
    }
    return {};
}

// ============================================================================
//  BitrateController::make_reservoir_config
// ============================================================================

ReservoirConfig
BitrateController::make_reservoir_config() const noexcept
{
    if (!cfg_.adjust_reservoir_config) {
        // Caller opted out of policy derivation and configures
        // the solver themselves.
        return ReservoirConfig{};
    }
    // Delegates to the shared helper in bit_reservoir.hpp so that
    // bitrate_ctrl and vbr_cbr use the same PlacementPolicy mapping.
    ReservoirConfig rc = ::mp3packer::core::make_reservoir_config(cfg_.placement);
    rc.verify_round_trip = cfg_.verify_application;
    return rc;
}

// ============================================================================
//  Static helpers
// ============================================================================

bool
BitrateController::is_valid_bitrate(MpegVersion version, u32 kbps) noexcept
{
    // Single source of truth: mpeg_tables::is_valid_bitrate scans
    // the same canonical tables via bitrate_index().
    return mpeg_tables::is_valid_bitrate(version, kbps);
}

u8
BitrateController::find_min_bitrate_index(MpegVersion version,
                                          u32         min_kbps) noexcept
{
    const auto& table = bitrate_table(version);
    for (u8 i = kBitrateIdxMin; i <= kBitrateIdxMax; ++i) {
        if (table[i] >= min_kbps) return i;
    }
    return 0;
}

u8
BitrateController::find_max_bitrate_index(MpegVersion version,
                                          u32         max_kbps) noexcept
{
    const auto& table = bitrate_table(version);
    u8 best = 0;
    for (u8 i = kBitrateIdxMin; i <= kBitrateIdxMax; ++i) {
        if (table[i] <= max_kbps) {
            best = i;
        } else {
            break;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
//  compute_frame_size
// ---------------------------------------------------------------------------
//
//  Determines whether `payload_bytes` fits into a frame with the given
//  bitrate index and padding. Returns the total frame size on success,
//  `std::nullopt` if the payload exceeds the main-data capacity.
//
//  When `has_crc` is true, the 2-byte CRC field (ISO 11172-3 §2.4.1.4)
//  is subtracted from the payload capacity.
//
std::optional<usize>
BitrateController::compute_frame_size(
    MpegVersion version,
    ChannelMode mode,
    u32         sample_rate_hz,
    u8          bitrate_idx,
    bool        padding,
    usize       payload_bytes,
    bool        has_crc) noexcept
{
    if (bitrate_idx < kBitrateIdxMin || bitrate_idx > kBitrateIdxMax) {
        return std::nullopt;
    }
    if (sample_rate_hz == 0) {
        return std::nullopt;
    }

    const u32 kbps = kbps_for_index(version, bitrate_idx);
    if (kbps == 0) {
        return std::nullopt;
    }

    const usize total_bytes = frame_bytes_for(version, sample_rate_hz,
                                              kbps, padding);
    // Capacity comes from the shared ISO helper so bitrate_ctrl,
    // vbr_cbr and the optimizer cannot disagree about main-data size.
    const usize main_capacity = detail::main_data_capacity_for(
        version, mode, sample_rate_hz, bitrate_idx, padding, has_crc);
    if (main_capacity == 0 || payload_bytes > main_capacity) {
        return std::nullopt;
    }
    return total_bytes;
}

// ============================================================================
//  Private: apply_bitrate_floor
// ============================================================================

u32
BitrateController::apply_bitrate_floor(
    const FrameMeasurement& m,
    const FrameHeader&      h,
    FrameDirective&         directive) const noexcept
{
    if (!cfg_.enforce_min_bitrate) {
        directive.bitrate_idx = h.bitrate_idx;
        return 0;
    }

    const u8 target_idx = find_min_bitrate_index(h.version,
                                                 cfg_.min_bitrate_kbps);
    if (target_idx == 0) {
        directive.bitrate_idx = h.bitrate_idx;
        return 0;
    }

    u8 final_idx = target_idx;
    const MpegVersion version = h.version;
    const ChannelMode mode    = h.mode;
    const u32 sr              = h.sample_rate_hz();

    while (final_idx <= kBitrateIdxMax) {
        auto fit = compute_frame_size(version, mode, sr,
                                      final_idx, false,
                                      m.payload_bytes, h.has_crc);
        if (!fit.has_value()) {
            fit = compute_frame_size(version, mode, sr,
                                     final_idx, true,
                                     m.payload_bytes, h.has_crc);
        }
        if (fit.has_value()) break;
        ++final_idx;
    }

    if (final_idx > kBitrateIdxMax) {
        directive.bitrate_idx = h.bitrate_idx;
        return 0;
    }

    if (final_idx > h.bitrate_idx) {
        directive.bitrate_idx    = final_idx;
        directive.bitrate_raised = true;

        const u32 old_kbps = kbps_for_index(version, h.bitrate_idx);
        const u32 new_kbps = kbps_for_index(version, final_idx);

        return (new_kbps > old_kbps) ? (new_kbps - old_kbps) : 0u;
    }

    directive.bitrate_idx = h.bitrate_idx;
    return 0;
}

// ============================================================================
//  Private: apply_placement_policy
// ============================================================================
//
//  Delegates to compute_reservoir_hint_bytes() — the single clamp-to-511
//  implementation shared with vbr_cbr.hpp.
//
void
BitrateController::apply_placement_policy(
    const FrameMeasurement& m,
    const FrameHeader&      h,
    FrameDirective&         directive) const noexcept
{
    // Bare capacity: main data bytes without the padding byte.
    // Using this as the reference keeps the padding byte from being
    // double-counted as "surplus".
    FrameHeader bare = h;
    bare.bitrate_idx = directive.bitrate_idx;
    bare.padding     = false;
    // same surplus formula as detail::build_reservoir_inputs().
    directive.reservoir_hint = detail::surplus_hint(
        bare.main_data_bytes(), directive.padding,
        m.main_data_bits != 0 ? m.main_data_bits
                              : static_cast<u32>(m.payload_bytes) * 8u,
        cfg_.placement);
}

// ============================================================================
//  Private: compute_padding
// ============================================================================

bool
BitrateController::compute_padding(
    const FrameMeasurement& m,
    MpegVersion             version,
    ChannelMode             mode,
    u32                     sample_rate_hz,
    u8                      bitrate_idx,
    bool                    has_crc) const noexcept
{
    const auto fit_unpadded = compute_frame_size(
        version, mode, sample_rate_hz, bitrate_idx, false,
        m.payload_bytes, has_crc);
    const auto fit_padded = compute_frame_size(
        version, mode, sample_rate_hz, bitrate_idx, true,
        m.payload_bytes, has_crc);

    switch (cfg_.padding_granularity) {
        case PaddingGranularity::ByteAligned:
            if (fit_unpadded.has_value()) return false;
            if (fit_padded.has_value())   return true;
            return false;

        case PaddingGranularity::TwoByteAligned: {
            if (!fit_unpadded.has_value()) {
                return true;
            }
            const usize total = *fit_unpadded;
            return (total & 1u) != 0u;
        }

        case PaddingGranularity::SlotDefault:
        default:
            return false;
    }
}

// ============================================================================
//  parse_bitrate_arg
// ============================================================================
//
//  Accepts: "128", "128kbps", "128 kbps", "128k", "  128  ".
//  Rejects: "" / "abc" / "0" / "-5" / "99999".
//
std::expected<u32, BitrateCtrlError>
parse_bitrate_arg(std::string_view arg) noexcept
{
    while (!arg.empty() && std::isspace(
        static_cast<unsigned char>(arg.front())) != 0)
    {
        arg.remove_prefix(1);
    }
    while (!arg.empty() && std::isspace(
        static_cast<unsigned char>(arg.back())) != 0)
    {
        arg.remove_suffix(1);
    }

    if (arg.empty()) {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }
    if (arg.front() == '-' || arg.front() == '+') {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }

    usize num_end = 0;
    while (num_end < arg.size()
           && std::isdigit(static_cast<unsigned char>(arg[num_end])) != 0)
    {
        ++num_end;
    }
    if (num_end == 0) {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }

    const std::string_view num_part = arg.substr(0, num_end);
    std::string_view suffix = arg.substr(num_end);

    // Skip whitespace between the numeric part and the suffix,
    // so "128 kbps" parses as 128.
    while (!suffix.empty()
           && std::isspace(static_cast<unsigned char>(
                  suffix.front())) != 0)
    {
        suffix.remove_prefix(1);
    }


    const auto to_lower = [](char c) -> char {
        return mp3packer::platform::upath::ascii_tolower_char(c);
    };

    std::array<char, 8> lower_suffix{};
    const usize sfx_len = std::min<usize>(suffix.size(), lower_suffix.size());
    for (usize i = 0; i < sfx_len; ++i) {
        lower_suffix[i] = to_lower(suffix[i]);
    }
    const std::string_view sfx{lower_suffix.data(), sfx_len};

    if (!sfx.empty()
        && sfx != "k"
        && sfx != "kbps"
        && sfx != "kbit"
        && sfx != "kbit/s")
    {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }

    u32 value = 0;
    const auto parse_result = std::from_chars(
        num_part.data(), num_part.data() + num_part.size(), value);

    if (parse_result.ec != std::errc{} ||
        parse_result.ptr != num_part.data() + num_part.size())
    {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }

    if (value == 0 || value > 320) {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }
    // Must also be a legal MPEG bitrate for at least one version,
    // so --cbr 100 / -b 100 fail early with a clear message
    // instead of an opaque late VbrCbr/BitrateCtrl error.
    if (!mpeg_tables::is_valid_bitrate(MpegVersion::Mpeg1, value)
        && !mpeg_tables::is_valid_bitrate(MpegVersion::Mpeg2, value)) {
        return std::unexpected(BitrateCtrlError::InvalidBitrate);
    }

    return value;
}

// ============================================================================
//  Compile-time sanity checks
// ============================================================================

static_assert(kBitrateIdxMin == 1);
static_assert(kBitrateIdxMax == 14);
static_assert(kNumValidBitrates == 14);

static_assert(mpeg_tables::kBitrateTableMpeg1[kBitrateIdxMin] == 32);
static_assert(mpeg_tables::kBitrateTableMpeg1[kBitrateIdxMax] == 320);
static_assert(mpeg_tables::kBitrateTableMpeg2[kBitrateIdxMin] == 8);
static_assert(mpeg_tables::kBitrateTableMpeg2[kBitrateIdxMax] == 160);

} // namespace mp3packer::core

// Restore the diagnostic state pushed at the top of this TU.
MP3PACKER_WARN_CONVERSION_POP