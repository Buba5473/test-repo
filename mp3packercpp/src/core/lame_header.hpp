// ============================================================================
//  mp3packercpp — XING / Info / VBRI / LAME header handling
//  ---------------------------------------------------------------------------
//  This header defines the readers and writers for the four VBR-related
//  metadata headers that appear *inside* the first audio frame of an MP3
//  stream:
//
//      ┌─────────────────────────────────────────────────────────────────┐
//      │  XING  — Variable Bitrate  header, written by most VBR encoders │
//      │  Info  — Constant Bitrate  variant of XING (same layout)        │
//      │  VBRI  — Fraunhofer alternative to XING                         │
//      │  LAME  — Extension tag inside XING, written by the LAME encoder │
//      └─────────────────────────────────────────────────────────────────┘
//
//  These headers are *not* part of the MPEG-1/2 Layer III specification;
//  they are de-facto conventions that enable:
//
//    * Fast seeking in VBR streams (without them, a decoder must scan the
//      entire stream to find the byte offset of a given timestamp).
//
//    * Accurate duration reporting (frame_count field).
//
//    * Encoder identification and quality metrics (LAME tag).
//
//    * Gapless playback (encoder delay + padding fields in LAME tag).
//
//  Layout reference
//  ----------------
//
//  XING / Info header (typically at offset 4 + side_info_bytes from the
//  start of the first frame):
//
//      offset  size  field
//      ------  ----  -----
//      0       4     magic ("Xing" or "Info")
//      4       4     flags (big-endian uint32)
//      8       4*    frame_count (if flags & 0x0001)
//      ...     4*    byte_count  (if flags & 0x0002)
//      ...     100*  TOC         (if flags & 0x0004)
//      ...     4*    quality     (if flags & 0x0008)
//      ...     36*   LAME tag    (if the next 4 bytes are "LAME")
//
//  VBRI header (typically at offset 4 + 32 from the start of the first
//  frame):
//
//      offset  size  field
//      ------  ----  -----
//      0       4     magic ("VBRI")
//      4       2     version
//      6       2     delay
//      8       2     quality
//      10      4     byte_count
//      14      4     frame_count
//      18      2     TOC entries
//      20      2     TOC scale
//      22      2     TOC entry size
//      24      2     frames per TOC entry
//      26      ...   TOC data (toc_entries * toc_entry_size bytes)
//
//  LAME tag (36 bytes, immediately after the XING header body):
//
//      offset  size  field
//      ------  ----  -----
//      0       9     encoder string (e.g. "LAME3.100")
//      9       1     info tag revision + VBR method
//      10      1     lowpass filter value (in 100 Hz units; 0 = unknown)
//      11      4     peak signal amplitude (IEEE 754 float, big-endian)
//      15      2     radio replay gain (in 0.1 dB units)
//      17      2     audiophile replay gain (in 0.1 dB units)
//      19      1     encoding flags + ATH type
//      20      1     bitrate (if VBR method is ABR; 0 otherwise)
//      21      3     encoder delay + padding (packed, 12 bits each)
//      24      1     misc
//      25      1     mp3gain
//      26      2     preset/surround info
//      28      4     music length (in bytes)
//      32      2     music CRC
//      34      2     tag CRC
//
//  References
//  ----------
//    - XING header spec: http://www.mp3-tech.org/programmer/sources/vbrheadersws.txt
//    - LAME tag spec:    https://lame.sourceforge.io/tech-FAQ.txt
//    - VBRI header spec: https://www.codeproject.com/Articles/8295/MPEG-Audio-Frame-Header
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_LAME_HEADER_HPP
#define MP3PACKER_CORE_LAME_HEADER_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/crc_table.hpp"
#include "core/frame_packer.hpp"
#include "core/types.hpp"
#include "core/vbr_magic.hpp"

namespace mp3packer::core {

// ============================================================================
//  Compile-time constants
// ============================================================================

/// Sizes of the fixed-layout structures. The shared constants
/// (kXingMagic, kInfoMagic, kVbriMagic, kLameMagic,
/// kXingHeaderMinSize, kXingTocSize, kLameTagSize, kSeekTocSize,
/// kXingFlag*) live in `core/vbr_magic.hpp` — this TU only owns the
/// VBRI-specific sizes that are not part of the shared layout.
inline constexpr usize kXingHeaderMaxSize = 120;  // 4+4+4+4+100+4 bytes
inline constexpr usize kVbriHeaderMinSize = 26;

/// LAME VBR method codes (field 9, low nibble).
enum class LameVbrMethod : u8 {
    Unknown      = 0,
    Cbr          = 1,
    Abr          = 2,
    VbrRh        = 3,   // old variable bitrate
    VbrMtrh      = 4,   // old variable bitrate
    VbrDefault   = 5,
    VbrOld       = 6,
    VbrMtrhNew   = 7,
    VbrDefaultNew= 8,   // -V n preset
    VbrMax       = 9,
};

[[nodiscard]] constexpr std::string_view
to_string(LameVbrMethod m) noexcept
{
    switch (m) {
        case LameVbrMethod::Unknown:       return "unknown";
        case LameVbrMethod::Cbr:           return "CBR";
        case LameVbrMethod::Abr:           return "ABR";
        case LameVbrMethod::VbrRh:         return "VBR-rh";
        case LameVbrMethod::VbrMtrh:       return "VBR-mtrh";
        case LameVbrMethod::VbrDefault:    return "VBR-default";
        case LameVbrMethod::VbrOld:        return "VBR-old";
        case LameVbrMethod::VbrMtrhNew:    return "VBR-mtrh-new";
        case LameVbrMethod::VbrDefaultNew: return "VBR-default-new";
        case LameVbrMethod::VbrMax:        return "VBR-max";
    }
    return "?";
}

// ============================================================================
//  Error type
// ============================================================================

enum class LameHeaderError : u8 {
    Ok = 0,
    BufferTooSmall,
    InvalidMagic,
    InvalidFlags,
    TruncatedXing,
    TruncatedLame,
    TruncatedVbri,
    InvalidTocSize,
    OutputOverflow,
};

[[nodiscard]] constexpr std::string_view
to_string(LameHeaderError e) noexcept
{
    switch (e) {
        case LameHeaderError::Ok:              return "ok";
        case LameHeaderError::BufferTooSmall:  return "buffer too small";
        case LameHeaderError::InvalidMagic:    return "invalid magic";
        case LameHeaderError::InvalidFlags:    return "invalid flags";
        case LameHeaderError::TruncatedXing:   return "truncated XING header";
        case LameHeaderError::TruncatedLame:   return "truncated LAME tag";
        case LameHeaderError::TruncatedVbri:   return "truncated VBRI header";
        case LameHeaderError::InvalidTocSize:  return "invalid TOC size";
        case LameHeaderError::OutputOverflow:  return "output buffer overflow";
    }
    return "unknown";
}

// ============================================================================
//  LAME tag descriptor
// ============================================================================

/// Parsed LAME extension tag (36 bytes, immediately after the XING body).
struct LameTag {
    /// 9-byte encoder identifier, e.g. "LAME3.100" (NUL-padded, not
    /// necessarily NUL-terminated).
    // 9 байт ровно — без NUL-терминатора: строка «LAME3.100»
    // содержит 9 символов + NUL, что не влезает в char[9].
    // Инициализируем посимвольно; NUL в массиве не нужен
    // (поле читается как string_view до первого '\0').
    std::array<char, 9> encoder{
        'L', 'A', 'M', 'E', '3', '.', '1', '0', '0'
    };

    /// Tag revision (3 bits) + VBR method (4 bits).
    u8 info_tag_revision{0};
    LameVbrMethod vbr_method{LameVbrMethod::Unknown};

    /// Lowpass filter value in 100 Hz units (0 = unknown).
    u8 lowpass_100hz{0};

    /// Peak signal amplitude (IEEE 754 float, big-endian).
    f32 peak_amplitude{0.0f};

    /// Radio ReplayGain, in 0.1 dB units (signed).
    i16 radio_replaygain{0};

    /// Audiophile ReplayGain, in 0.1 dB units (signed).
    i16 audiophile_replaygain{0};

    /// Encoding flags (4 bits) + ATH type (4 bits).
    u8 encoding_flags{0};
    u8 ath_type{0};

    /// Bitrate (ABR only, otherwise 0).
    u8 abr_bitrate{0};

    /// Encoder delay (12 bits) + padding (12 bits), packed.
    u16 encoder_delay{0};
    u16 encoder_padding{0};

    /// Miscellaneous flags.
    u8 misc{0};

    /// MP3Gain value (0 = not set).
    u8 mp3gain{0};

    /// Preset/surround info (16 bits).
    u16 preset_surround{0};

    /// Music length in bytes (may differ from `XingHeader::byte_count` if
    /// the encoder wrote it before finalizing the stream).
    u32 music_length{0};

    /// Music data CRC-16.
    u16 music_crc{0};

    /// Tag CRC-16.
    u16 tag_crc{0};

    [[nodiscard]] constexpr std::string_view encoder_view() const noexcept {
        usize len = 0;
        while (len < encoder.size() && encoder[len] != '\0') ++len;
        return std::string_view{encoder.data(), len};
    }

    // Consumed in-tree by `--analyze -vv` (LAME tag report); also a
    // convenient pre-parse sanity check for downstream consumers.
    [[nodiscard]] constexpr bool is_lame() const noexcept {
        return encoder_view().starts_with("LAME");
    }

    /// Total gapless delay in samples.
    ///
    /// Aggregated gapless delay. Consumed in-tree by `--analyze -vv`;
    /// also useful for gapless-playback pre-processing downstream.
    [[nodiscard]] constexpr u32 total_delay_samples() const noexcept {
        return static_cast<u32>(encoder_delay) + static_cast<u32>(encoder_padding);
    }
};

// ============================================================================
//  XING / Info header descriptor (writer-oriented)
// ============================================================================
//
//  This struct is the *complete* representation used by both reader and
//  writer. The parser in `parse.hpp` returns a simpler `XingHeader`; this
//  one carries the LAME tag, the quality byte, and all flags.
//

/// Writer-oriented XING descriptor. Derives from the shared XingInfo
/// base (core/vbr_magic.hpp) so that the eight field layout used by
/// the parser and the writer is defined in exactly one place.
struct XingHeaderFull : XingInfo {
    /// Optional LAME extension tag. When present (and when the
    /// `write_lame_tag` flag is set at serialization time), the tag
    /// follows the XING body immediately.
    std::optional<LameTag> lame;

    /// Total serialized size in bytes, given the current flags and
    /// the presence of a LAME tag. `include_lame = true` matches
    /// the historical behaviour: size is the maximum the writer
    /// might emit. Callers wanting the bare XING size should pass
    /// `false`.
    [[nodiscard]] constexpr usize
    serialized_size(bool include_lame = true) const noexcept {
        usize size = base_size();
        if (include_lame && lame.has_value()) size += kLameTagSize;
        return size;
    }
};

// ============================================================================
//  VBRI header descriptor (writer-oriented)
// ============================================================================

struct VbriHeaderFull : VbriInfo {

    // All scalar fields (version, delay, quality, byte_count,
    // frame_count, toc_entries, toc_scale, toc_entry_size,
    // toc_frames_per_entry) live in the shared VbriInfo base.

    /// Seek table (raw bytes). Size = toc_entries * toc_entry_size.
    std::vector<u8> toc;

    /// Raw VBRI body bytes from the source stream
    /// (header + TOC, `kVbriHeaderMinSize + toc.size()` bytes).
    /// Populated by read_vbri_header(); empty for a
    /// programmatically constructed header.
    ///
    /// When non-empty and XingWriterConfig::preserve_vbri_body
    /// is true, write_vbri_into_first_frame() reuses these bytes
    /// (patching only byte_count and frame_count) instead of
    /// rebuilding the header from scratch. Preserves unknown or
    /// extension fields the source VBRI might carry.
    ///
    /// NOTE: the TOC is NOT regenerated. Its entries reference
    /// byte offsets in the source stream; when the output size
    /// differs they become stale. Enable preserve_vbri_body only
    /// when the output is expected to closely match the input
    /// size (e.g. Huffman-only recompression).
    std::vector<u8> raw_body;

    /// Offset of the VBRI body within the source buffer.
    usize source_offset{0};

    [[nodiscard]] usize serialized_size() const noexcept {
        return static_cast<usize>(kVbriHeaderMinSize) + toc.size();
    }
};

// ============================================================================
//  Writer configuration
// ============================================================================

struct XingWriterConfig {
    /// If true, write a XING header for VBR streams. If false, no header
    /// is written (decoders will fall back to scanning).
    bool write_for_vbr{true};

    /// If true, write an Info header for CBR streams (recommended by
    /// LAME for compatibility, since some decoders assume Info == CBR).
    ///
    /// CLI overrides this to false for `--cbr`: an Info header adds a
    /// whole frame without enabling any seek a decoder could not compute
    /// from constant frame size.
    bool write_for_cbr{true};

    /// If true, include the frame_count field.
    bool include_frame_count{true};

    /// If true, include the byte_count field.
    bool include_byte_count{true};

    /// If true, include the 100-byte seek TOC.
    bool include_toc{true};

    /// If true, include the quality byte.
    bool include_quality{false};

    /// Quality value (0 = best, 100 = worst) when `include_quality` is true.
    u8 quality{0};

    /// If true, write a LAME extension tag.
    bool write_lame_tag{true};

    /// Encoder identifier to embed in the LAME tag. Must be 9 characters
    /// or fewer (will be NUL-padded, not NUL-terminated if 9 chars).
    std::string_view encoder_name{"mp3packr"};
    /// Synthesize a "LAME<major>.<minor>" identifier from the version
    /// fields below instead of writing encoder_name. OFF by default: a
    /// re-packer must not claim to be a different encoder. Source tags
    /// are still copied verbatim by preserve_source_lame_tag().
    bool synthesize_lame_identity{false};

    /// Consulted only when synthesize_lame_identity is set: major/minor
    /// version numbers embedded into the synthesized
    /// `"LAME<major>.<minor:03>"` identifier. Ignored otherwise.
    u8 lame_major_version{3};
    u8 lame_minor_version{100};

    /// VBR method declared in the LAME tag.
    LameVbrMethod vbr_method{LameVbrMethod::VbrDefaultNew};

    /// Encoder delay in samples (for gapless playback). 0 = unknown.
    u16 encoder_delay{576};

    /// Encoder padding in samples. 0 = unknown.
    u16 encoder_padding{0};

    /// Lowpass filter value (100 Hz units). 0 = unknown.
    u8 lowpass_100hz{0};

    /// If true, compute and write the seek TOC. Requires a full pass
    /// over all frames to build the table.
    /// 
    bool compute_toc{true};


    /// When true and the source carried a VBRI, the
    /// optimizer prefers write_vbri_into_first_frame_preserved()
    /// (reuse raw_body, update counts) over the from-scratch
    /// write_vbri_into_first_frame(). See VbriHeaderFull::raw_body
    /// for the stale-TOC caveat. Default: false — a fresh VBRI with
    /// a correct TOC is safer for size-changing outputs.
    bool preserve_vbri_body{false};

    /// Copy the source LAME tag's identity, gapless delay/padding and
    /// ReplayGain onto the freshly built tag.
    bool preserve_source_lame_tag{true};
    /// Alignment strategy: the XING header occupies a fixed number of bytes
    /// at the start of the first frame's main data. The writer must know
    /// this size in advance to reserve space.
    /// The optimizer inlines its own reserve
    /// calculation; this field drives only `xing_reserve_size()`
    /// (a public helper for external callers).
    /// Strategy for choosing the XING header's reserved size.
    enum class ReserveStrategy : u8 {
        Exact   = 0,   ///< exact bytes required by the flags
        // 1 is deliberately unused: a legacy "auto" spelling. Every
        // unknown value falls through to MaxSize in xing_reserve_size().
        MaxSize = 2,   ///< worst-case size (kXingHeaderMaxSize + LAME)
    };

    ReserveStrategy reserve_strategy{ReserveStrategy::Exact};

    /// Estimate the serialized XING header size given the
    /// *effective* flags (post-processing):
    ///   * include_toc_effective — true only if the TOC was
    ///     actually requested AND compute_toc is enabled;
    ///   * include_lame_effective — true only if write_lame_tag
    ///     is set AND no VBRI override replaces the XING body.
    /// Replaces three ad-hoc sizing computations in the optimizer
    /// and xing_reserve_size(). The effective TOC flag prevents
    /// reserving a 100-byte slot that the writer would zero-fill.
    [[nodiscard]] constexpr usize
    estimate_serialized_size(bool include_toc_effective,
                            bool include_lame_effective) const noexcept
    {
        usize size = kXingHeaderMinSize;
        if (include_frame_count) size += 4;
        if (include_byte_count)  size += 4;
        if (include_toc_effective)  size += kXingTocSize;
        if (include_quality)     size += 4;
        if (include_lame_effective) size += kLameTagSize;
        return size;
    }
};

// ============================================================================
//  Seek TOC generation
// ============================================================================

/// A single frame's contribution to the seek table.
struct SeekPoint {
    /// Cumulative duration up to and including this frame, in milliseconds.
    u32 timestamp_ms{0};

    /// Cumulative byte offset up to and including this frame.
    u32 byte_offset{0};

    /// Cumulative sample offset up to and including this frame.
    /// Written by the optimizer and read by build_xing_toc() for
    /// sample-domain TOC precision (falls back to milliseconds).
    u64 sample_offset{0};
};

/// Input to the TOC builder: all seek points, one per frame.
struct SeekTableInput {
    std::vector<SeekPoint> points;

    /// Sample rate in Hz (needed to convert samples to time).
    u32 sample_rate_hz{44100};

    /// Number of samples per frame (1152 for MPEG-1 Layer III,
    /// 576 for MPEG-2 LFS).
    u32 samples_per_frame{1152};

    /// Total number of frames.
    usize frame_count{0};

    /// Total stream size in bytes.
    u64 byte_count{0};
};

/// Build a 100-byte XING seek TOC from a seek table.
///
/// The XING TOC format stores, for each of 100 equally-spaced time
/// divisions, the *relative* byte offset within the stream as a
/// fraction of 256. This gives decoders a coarse index for seeking
/// without storing exact byte offsets (which would require more bytes).
///
/// Returns the TOC bytes, or `InvalidTocSize` if the input is malformed.
[[nodiscard]] std::expected<std::array<u8, kSeekTocSize>, LameHeaderError>
build_xing_toc(const SeekTableInput& input) noexcept;

/// Interpolate a byte offset from a XING TOC.
/// `fraction` must be in [0, 1]; result is in [0, total_bytes].
/// Returns `InvalidTocSize` if the TOC is all zeros (invalid).
[[nodiscard]] std::expected<u64, LameHeaderError>
interpolate_toc_offset(std::span<const u8, kSeekTocSize> toc,
                       f64 fraction,
                       u64 total_bytes) noexcept;

// ============================================================================
//  XING / Info header reader
// ============================================================================

/// Parse a XING / Info header from `data` at `offset`.
/// If the 4-byte magic is not "Xing" or "Info", returns `InvalidMagic`.
///
/// The parser also reads the LAME tag if it immediately follows the XING
/// body and starts with the bytes "LAME".
[[nodiscard]] std::expected<XingHeaderFull, LameHeaderError>
read_xing_header(ByteView data, usize offset,
                 bool parse_lame = true) noexcept;

/// Parse a XING / Info header from a frame's scalefactor bytes. This is
/// the variant used by `parse.cpp`, where the XING body lives inside the
/// preserved raw scalefactor bit buffer.
[[nodiscard]] std::expected<XingHeaderFull, LameHeaderError>
read_xing_header_from_bits(std::span<const u8> raw_main_data,
                           bool parse_lame = true) noexcept;

// ============================================================================
//  VBRI header reader
// ============================================================================

/// Parse a VBRI header from `data` at `offset`.
[[nodiscard]] std::expected<VbriHeaderFull, LameHeaderError>
read_vbri_header(ByteView data, usize offset) noexcept;

// ============================================================================
//  XING / Info header writer
// ============================================================================

/// Serialize a XING / Info header into `out` starting at `offset`.
/// `out` must be at least `offset + header.serialized_size()` bytes long.
///
/// Returns the number of bytes written.
[[nodiscard]] std::expected<usize, LameHeaderError>
write_xing_header(MutableByteView          out,
                  usize                    offset,
                  const XingHeaderFull&    header,
                  const XingWriterConfig&  cfg) noexcept;

/// Build a XING header from raw parameters and serialize it.
/// The optimizer constructs XingHeaderFull directly (it needs full
/// control over flags, TOC and LAME-tag wiring); this wrapper is
/// for external consumers who do not want to assemble the
/// descriptor by hand.
///
/// `frame_count` and `byte_count` are the actual values; `toc` is
/// optional (leave empty to skip). `is_cbr` selects "Info" vs. "Xing"
/// magic.
[[nodiscard]] MP3PACKER_API_EXTENSION std::expected<usize, LameHeaderError>
write_xing_header_for_stream(MutableByteView             out,
                             usize                       offset,
                             bool                        is_cbr,
                             u32                         frame_count,
                             u32                         byte_count,
                             std::span<const u8, kSeekTocSize> toc,
                             const XingWriterConfig&     cfg) noexcept;

// ============================================================================
//  LAME tag writer
// ============================================================================
// MusicCRC-aware overload: builds a XING header, computes the
// LAME tag's MusicCRC from the trailing audio bytes, and writes
// the whole thing. The simpler overload below is kept for ABI
// compatibility; new callers should prefer this one when the
// audio frame bytes are available (as they are inside
// Mp3Optimizer::write_xing_header).
[[nodiscard]] MP3PACKER_API_EXTENSION std::expected<usize, LameHeaderError>
write_xing_header_for_stream(
    MutableByteView             out,
    usize                       offset,
    bool                        is_cbr,
    u32                         frame_count,
    u32                         byte_count,
    std::span<const u8, kSeekTocSize> toc,
    ByteView                    audio_for_music_crc,
    const XingWriterConfig&     cfg) noexcept;

/// Serialize a LAME tag into `out` starting at `offset`.
/// `out` must be at least `offset + kLameTagSize` bytes long.
///
/// Returns the number of bytes written (always `kLameTagSize` on success).
[[nodiscard]] std::expected<usize, LameHeaderError>
write_lame_tag(MutableByteView          out,
               usize                    offset,
               const LameTag&           tag) noexcept;

/// Build a LAME tag from writer configuration and stream stats.
///
/// `abr_bitrate_kbps` overrides the tag's `abr_bitrate` field for ABR
/// conversions. Pass the actual output average (e.g.
/// stats.output_bitrate_avg_kbps); a hard-coded value would be
/// rejected by LAME-compatible validators as inconsistent with the
/// real stream. Leave 0 for other VBR methods or when unknown.
[[nodiscard]] LameTag
make_lame_tag(const XingWriterConfig& cfg,
              u32                     frame_count,
              u32                     byte_count,
              u32                     abr_bitrate_kbps = 0) noexcept;

/// Merge a source LAME tag into a freshly built one.
void
preserve_source_lame_tag(LameTag& dst, const LameTag& src,
                         const XingWriterConfig& cfg) noexcept;
// ============================================================================
//  VBRI header writer
// ============================================================================

/// Overwrite the main data of the *first* frame in `stream` with a XING
/// header. The frame must have been reserved with enough space for the
/// header (see `XingWriterConfig::reserve_strategy`).
///
/// This function modifies the frame's payload in place:
///   * the side-info block is fully zeroed;
///   * the original main data is replaced by the XING header bytes;
///   * the remainder of the main-data region is zero-filled.
[[nodiscard]] std::expected<void, LameHeaderError>
write_xing_into_first_frame(std::span<u8>            frame_bytes,
                            const FrameHeader&       header,
                            const XingHeaderFull&    xing,
                            const XingWriterConfig&  cfg) noexcept;

/// Serialize a VBRI header into `out` starting at `offset`.
[[nodiscard]] std::expected<usize, LameHeaderError>
write_vbri_header(MutableByteView           out,
                  usize                     offset,
                  const VbriHeaderFull&     header) noexcept;

/// Overwrite the first frame's main-data region with a VBRI header.
[[nodiscard]] std::expected<void, LameHeaderError>
write_vbri_into_first_frame(std::span<u8>         frame_bytes,
                            const FrameHeader&    header,
                            const VbriHeaderFull& vbri) noexcept;

/// Like write_vbri_into_first_frame(), but reuses
/// `vbri.raw_body` (patched byte_count / frame_count) instead of
/// rebuilding the header. Requires raw_body.size() >= kVbriHeaderMinSize;
/// returns BufferTooSmall otherwise. See VbriHeaderFull::raw_body.
[[nodiscard]] std::expected<void, LameHeaderError>
write_vbri_into_first_frame_preserved(
    std::span<u8>         frame_bytes,
    const FrameHeader&    header,
    const VbriHeaderFull& vbri) noexcept;

/// Build a VBRI header from stream statistics.
/// Converts the XING 100-byte TOC to VBRI's 16-bit-per-entry format.
[[nodiscard]] VbriHeaderFull
make_vbri_header(u32                               frame_count,
                 u32                               byte_count,
                 std::span<const u8, kSeekTocSize> xing_toc,
                 u16                               delay_samples = 576) noexcept;

// ============================================================================
//  Frame-level integration
// ============================================================================

/// Return the number of bytes that must be reserved at the start of the
/// first frame's main data to fit a XING header with the given config.
///
/// Used in-tree by Mp3Optimizer::write_xing_header() (XING branch)
/// to size the metadata frame; also exported for downstream tools
/// that need the same value without pulling in the optimizer.
[[nodiscard]] usize
xing_reserve_size(const XingWriterConfig& cfg) noexcept;

/// Legacy two-argument overload. `is_cbr` selects the "Info" vs "Xing"
/// magic, which does NOT change the serialized size: both containers
/// share the identical layout. The parameter is accepted for source
/// compatibility and deliberately ignored.
[[nodiscard]] MP3PACKER_API_EXTENSION inline usize
xing_reserve_size(const XingWriterConfig& cfg, bool /*is_cbr*/) noexcept
{
    return xing_reserve_size(cfg);
}

// ============================================================================
//  Utilities
// ============================================================================

/// Does `data` at `offset` start with a XING/Info magic?
[[nodiscard]] bool
is_xing_at(ByteView data, usize offset) noexcept;

/// Does `data` at `offset` start with a VBRI magic?
/// Used by the CLI --verify-xing fallback path.
[[nodiscard]] bool
is_vbri_at(ByteView data, usize offset) noexcept;

/// Does `data` at `offset` start with a LAME magic?
[[nodiscard]] bool
is_lame_at(ByteView data, usize offset) noexcept;

/// Check whether a XING header's declared size is consistent with its
/// flags and the surrounding buffer.
[[nodiscard]] std::expected<void, LameHeaderError>
validate_xing_size(ByteView data, usize offset) noexcept;


// ---------------------------------------------------------------------------
//  MusicCRC / TagCRC (XING / LAME compatibility)
// ---------------------------------------------------------------------------
//  LAME stores two 16-bit CRC values in the LAME extension tag:
//
//    * music_crc — CRC-16 of the entire audio stream (frames only),
//      computed with the same polynomial as the MP3 frame CRC.
//    * tag_crc   — CRC-16 of the 36-byte LAME tag itself, with the
//      `tag_crc` field zeroed out for the computation.
//
//  Decoders do not require these fields, but they are part of the
//  canonical LAME output and some verification tools check them.
//  The port below follows the LAME 3.100 reference implementation
//  (libmp3lame/VbrTag.c:UpdateMusicCRC / CRC_update).
//

namespace detail {

/// CRC-16 update, MSB-first, polynomial x^16 + x^15 + x^2 + 1 (0x8005).
/// This matches `crc16::update` from core/crc_table.hpp; we expose it
/// here under the LAME-compatible name so that tag-writing code reads
/// naturally. Delegates to the shared table-driven implementation.
[[nodiscard]] inline std::uint16_t
lame_crc16(std::uint16_t crc, ByteView data) noexcept
{
    return crc16::update(crc, data.data(), data.size());
}

} // namespace detail

/// Compute the MusicCRC over a contiguous frame region.
/// `frames` must span exactly the audio frame bytes (not ID3 tags,
/// not the XING metadata frame).
///
/// Callers that modify the LAME tag's music_crc field must call
/// finalize_lame_tag() afterwards to refresh TagCRC.
[[nodiscard]] inline std::uint16_t
compute_music_crc(ByteView frames) noexcept
{
    // LAME initialises MusicCRC at 0 (libmp3lame/VbrTag.c:
    // UpdateMusicCRC / InitVbrTag). Non-LAME encoders sometimes
    // use 0xFFFF; validators that follow the spec accept only 0.
    return detail::lame_crc16(0x0000u, frames);
}

/// Compute the TagCRC over a 36-byte LAME tag, with bytes [34, 36)
/// (the tag_crc field itself) treated as zero.
[[nodiscard]] inline std::uint16_t
compute_tag_crc(ByteView tag_body_34_bytes) noexcept
{
    // The tag body passed here excludes the final 2 bytes.
    return detail::lame_crc16(0x0000u, tag_body_34_bytes);
}

/// Recompute the TagCRC field after modifying any field of `tag`.
///
/// The LAME tag's TagCRC depends on every other field (including
/// MusicCRC), so it must be recomputed whenever any field changes.
/// Call this after setting music_crc (or any other field) on a tag
/// that was produced by make_lame_tag().
inline void
finalize_lame_tag(LameTag& tag) noexcept
{
    tag.tag_crc = 0;
    std::array<u8, kLameTagSize> buf{};
    MutableByteView view{buf.data(), buf.size()};
    if (write_lame_tag(view, 0, tag).has_value()) {
        ByteView body{buf.data(), buf.size() - 2};
        tag.tag_crc = compute_tag_crc(body);
    }
}




// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kXingHeaderMinSize == 8);
static_assert(kXingHeaderMaxSize == 120);
static_assert(kLameTagSize == 36);
static_assert(kVbriHeaderMinSize == 26);
static_assert(kSeekTocSize == 100);
static_assert(sizeof(LameTag) >= kLameTagSize,
    "LameTag must be large enough to serialize 36 bytes of data");
static_assert(sizeof(XingHeaderFull) >= 128,
    "XingHeaderFull should hold a 100-byte TOC plus metadata");
static_assert(std::is_trivially_copyable_v<SeekPoint>);
static_assert(std::is_trivially_copyable_v<LameTag>);

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_LAME_HEADER_HPP