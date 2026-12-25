// ============================================================================
//  mp3packercpp — MP3 stream parser
//  ---------------------------------------------------------------------------
//  This header defines the parser that turns a raw byte buffer into a
//  sequence of fully-decoded `DecodedFrame` objects, ready to be fed to
//  the Huffman recompressor, the bit-reservoir solver, and the frame packer.
//
//  Responsibilities
//  ----------------
//    1. Scan for the first MPEG-1/2 Layer III frame sync, skipping any
//       leading ID3v2 tag.
//    2. Parse the frame header (via `FrameHeader::from_bytes`).
//    3. Parse the side information block (17/32 bytes MPEG-1, 9/17 MPEG-2).
//    4. Resolve the bit reservoir across frames: a frame's main data may
//       begin in a *previous* frame's byte range.
//    5. Decode the scalefactors (part 2) — we keep the raw bits verbatim
//       and also compute the decoded integer values.
//    6. Decode the Huffman-coded spectral data (part 3) — the big_values
//       region and the count1 region.
//    7. Recognize and (optionally) extract XING / VBRI / LAME headers
//       embedded in the first frame.
//    8. Track per-frame source offsets and sizes for round-trip fidelity.
//
//  What the parser does *not* do
//  -----------------------------
//    * It does not decode the audio (no IMDCT, no filterbank, no
//      requantization). That belongs to a separate decoder, not needed
//      for lossless re-packing.
//
//    * It does not verify the CRC by default. CRC verification is
//      available via `ParseConfig::verify_crc` but is expensive.
//
//    * It does not handle free-format frames (bitrate_idx == 0) or
//      MPEG-2.5 (informal extension). Both produce a `ParseError`.
//
//  Streaming model
//  ---------------
//  The parser is designed to work on a whole-file buffer. For very
//  large files (>= 4 GiB) or streaming sources, use `parse_chunked()`:
//  it emits frames in chunks and lets the caller bound peak memory.
//  The sliding reservoir is O(1). Between non-final chunks the arena is
//  reclaimed, so a caller that consumes each chunk inside the callback
//  keeps peak memory O(chunk). A full `parse()` output is proportional
//  to the input size (one DecodedFrame per audio frame).
//
//  Bit reservoir handling
//  ----------------------
//  The key subtlety: MP3 frames are *not* self-contained. Frame N's main
//  data may begin up to 511 bytes back in frame N-1, N-2, … The parser
//  therefore maintains a sliding "reservoir buffer" that accumulates main
//  data from recent frames. When frame N's side info says
//  `main_data_begin = B`, the parser reads the first `B` bytes of frame N's
//  payload from the reservoir and the rest from frame N's own main data.
//
//  References
//  ----------
//    - ISO/IEC 11172-3:1993, §2.4 (Layer III bitstream syntax)
//    - ISO/IEC 13818-3:1998, §2.4
//    - "mp3packer" by Reed Wilson — reference parser implementation
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_PARSE_HPP
#define MP3PACKER_CORE_PARSE_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/ape_tag.hpp"
#include "core/frame_packer.hpp"
#include "core/huffman.hpp"
#include "core/lame_header.hpp"
#include "core/lyrics_tag.hpp"
#include "core/types.hpp"
#include "core/vbr_magic.hpp"

namespace mp3packer::core {

// ============================================================================
//  Constants
// ============================================================================

/// Size of the ID3v2 header in bytes (10 bytes: "ID3" + version + flags + size).
inline constexpr usize kId3v2HeaderSize = 10;

/// Size of the ID3v1 tag in bytes (fixed 128-byte trailer).
inline constexpr usize kId3v1TagSize = 128;
/// Shared sanity cap on ID3v2 tag size. Single source of truth for
/// ParseConfig::max_id3v2_size and read_id3v2_header(), which
/// previously disagreed (16 MiB vs 64 MiB).
inline constexpr usize kMaxId3v2Size = 16u * 1024u * 1024u;

/// Magic bytes at the start of an ID3v2 tag: 'I', 'D', '3'.
inline constexpr std::array<u8, 3> kId3v2Magic = {'I', 'D', '3'};

/// Magic bytes at the start of an ID3v1 tag: 'T', 'A', 'G'.
inline constexpr std::array<u8, 3> kId3v1Magic = {'T', 'A', 'G'};

// Magic numbers and sizes for XING / Info / VBRI / LAME now live in
// `core/vbr_magic.hpp` — single source of truth, shared with
// `lame_header.hpp` without pulling the full parser through it.
//
// The following names remain visible here because parse.hpp includes
// vbr_magic.hpp transitively: kXingMagic, kInfoMagic, kVbriMagic,
// kLameMagic, kXingHeaderMinSize, kXingTocSize.

// ============================================================================
//  Error type
// ============================================================================

enum class ParseError : u8 {
    Ok = 0,
    EmptyInput,
    NoSyncFound,
    TruncatedHeader,
    TruncatedSideInfo,
    TruncatedMainData,
    TruncatedCrc,
    InvalidHeader,
    /// Returned by the strict bad-header path via map_header_error():
    /// FrameError::InvalidVersion / UnsupportedFeature -> UnsupportedVersion,
    /// FrameError::InvalidLayer -> UnsupportedLayer.
    UnsupportedVersion,        // MPEG-2.5, free-format, etc.
    UnsupportedLayer,          // not Layer III
    InconsistentStream,        // header fields change mid-stream
    ReservoirUnderflow,        // main_data_begin > available pool
    HuffmanDecodeFailed,
    ScalefactorDecodeFailed,
    CrcMismatch,
    /// Public API (external use only): parse() stops at ParseConfig::max_frames via `break`, not error.
    TooManyFrames,             // exceeded ParseConfig::max_frames
    Id3v2TooLarge,             // ID3v2 tag exceeds sanity limit
    OutputTooLarge,            // result exceeds usize limits
    Cancelled,                 // ParseConfig::cancel_flag was set; parse aborted
};

[[nodiscard]] constexpr std::string_view to_string(ParseError e) noexcept
{
    switch (e) {
        case ParseError::Ok:                    return "ok";
        case ParseError::EmptyInput:            return "empty input";
        case ParseError::NoSyncFound:           return "no MPEG frame sync found";
        case ParseError::TruncatedHeader:       return "truncated frame header";
        case ParseError::TruncatedSideInfo:     return "truncated side info";
        case ParseError::TruncatedMainData:     return "truncated main data";
        case ParseError::TruncatedCrc:          return "truncated CRC";
        case ParseError::InvalidHeader:         return "invalid frame header";
        case ParseError::UnsupportedVersion:    return "unsupported MPEG version";
        case ParseError::UnsupportedLayer:      return "unsupported layer";
        case ParseError::InconsistentStream:    return "inconsistent stream parameters";
        case ParseError::ReservoirUnderflow:    return "bit reservoir underflow";
        case ParseError::HuffmanDecodeFailed:   return "Huffman decode failed";
        case ParseError::ScalefactorDecodeFailed:return "scalefactor decode failed";
        case ParseError::CrcMismatch:           return "CRC mismatch";
        case ParseError::TooManyFrames:         return "too many frames";
        case ParseError::Id3v2TooLarge:         return "ID3v2 tag exceeds limit";
        case ParseError::OutputTooLarge:        return "output exceeds address space";
        case ParseError::Cancelled:             return "cancelled";
    }
    return "unknown";
}

// ============================================================================
//  ID3v2 tag descriptor
// ============================================================================

/// Minimal description of an ID3v2 tag found at the start of the stream.
/// The parser does not decode tag contents — it only records the size and
/// version, so that the tag can be copied verbatim to the output.
struct Id3v2Tag {
    u8     major_version{0};      ///< e.g. 3 for ID3v2.3.0
    u8     minor_version{0};      ///< revision
    u8     flags{0};              ///< tag flags byte
    u32    size{0};               ///< size of tag body (excluding 10-byte header)

    // Populated by try_read_id3v2(); always kId3v2HeaderSize == 10.
    // Read by the CLI (--analyze -vv) to report the body boundary.
    usize  body_offset{0};

    /// Total bytes occupied by the tag, including the 10-byte
    /// header and the optional 10-byte footer (ID3v2.4, flag bit 4).
    [[nodiscard]] constexpr usize total_size() const noexcept {
        const usize footer = ((flags & 0x10u) != 0)
                           ? static_cast<usize>(kId3v2HeaderSize)
                           : usize{0};
        return static_cast<usize>(size) + kId3v2HeaderSize + footer;
    }
};

// ============================================================================
//  XING / Info header descriptor
// ============================================================================

/// Parsed XING / Info header from the first MP3 frame.
/// Reader-oriented view of a XING/Info header. Aliased to the shared
/// XingInfo base (core/vbr_magic.hpp) — this unifies the field layout
/// with lame_header.hpp::XingHeaderFull, which previously duplicated
/// the same eight fields with a different flag representation.
///
/// API note: the previous `.flags` bitfield has been replaced by
/// named booleans (has_frames / has_bytes / has_toc / has_quality).
/// The raw word is available via to_flags().
using XingHeader = XingInfo;

// ============================================================================
//  VBRI header descriptor
// ============================================================================

/// Parsed VBRI header (Fraunhofer alternative to XING).
struct VbriHeader : VbriInfo {

    /// Offset of the VBRI header body within the source buffer.
    /// Read by the CLI (--analyze -vv).
    usize    body_offset{0};

    /// Raw VBRI body bytes (header + TOC). Populated by
/// parse_vbri_header() and consumed in-tree by optimizer.cpp when
/// XingWriterConfig::preserve_vbri_body is true.
    std::vector<u8> raw_body;
};

// ============================================================================
//  Parser configuration
// ============================================================================

struct ParseConfig {
    /// If true, skip a leading ID3v2 tag (if present) and remember it.
    bool skip_id3v2{true};

    /// If true, look for a XING / Info header in the first frame.
    bool parse_xing{true};

    /// If true, look for a VBRI header in the first frame.
    bool parse_vbri{true};

    /// If true, parse the LAME extension tag inside the XING header
    /// (36 bytes plus the preceding 4-byte magic). Disable to skip
    /// LAME metadata parsing when the caller does not need it (e.g.
    /// batch tools that only care about frame counts).
    bool parse_lame{true};

    /// If true, verify the CRC of every frame (slow, ~2× parse time).
    bool verify_crc{false};

    /// If true, keep parsing past individual bad frames (logging the error
    /// in stats) instead of aborting on the first failure.
    bool tolerate_bad_frames{false};

    /// If true, the parser emits internal diagnostics to
    /// stderr: frame indices, side-info fields, and Huffman
    /// decode failures. Set by the CLI flag `--debug-parse`
    /// or by the env var MP3PACKER_DEBUG_PARSE=1 (checked
    /// once at config-assembly time).
    bool debug_parse{false};
    /// If true, re-derive part2_3_length from the bits actually
    /// consumed when the encoder under-reported it, instead of
    /// failing the frame. Wired to the CLI flag --repair.
    bool repair_part2_3{false};

    /// Hard upper bound on the number of frames to parse. 0 means unlimited.
    /// Useful for streaming / preview tools.
    usize max_frames{0};

    /// Maximum size of an ID3v2 tag we are willing to skip. Tags larger
    /// than this are rejected with `Id3v2TooLarge` — this prevents a
    /// malicious file from tricking the parser into allocating gigabytes.
    usize max_id3v2_size{kMaxId3v2Size};

    /// If true, the parser *fully decodes* Huffman data into QuantPairs.
    /// If false, only header + side info are parsed, and `DecodedFrame`'s
    /// `big_values` / `count1` vectors are left empty. Useful for fast
    /// bitrate analysis without full decoding.
    bool decode_huffman{true};

    /// If true, the parser also decodes scalefactors into their integer
    /// values. If false, only the raw scalefactor bits are kept.
    bool decode_scalefactors{true};
    /// Header/side-info-only fast path for prescan passes: skips scalefactor
    /// bit preservation, Huffman decode and CRC verify, but keeps side info
    /// (part2_3_length) and reservoir continuity so measure_frame() stays
    /// accurate. Frames produced this way are for measurement only.
    bool lightweight{false};
    
    /// Optional atomic flag for mid-parse cancellation. If non-null,
    /// the parser checks it at every frame boundary and returns
    /// ParseError::Cancelled when set. Wired by Mp3Optimizer.
    std::atomic<bool>* cancel_flag{nullptr};
};

// ============================================================================
//  Parser statistics
// ============================================================================

struct ParseStats {
    usize    frames_parsed{0};
    usize    frames_skipped{0};      ///< damaged frames skipped (tolerant mode)
    /// XING/VBRI metadata frames consumed before the first audio frame.
    /// Tracked separately so diagnostics do not report them as corruption.
    usize    metadata_frames{0};
    /// Sum of audio frame_bytes() actually consumed (excludes ID3v2,
    /// trailing tags and skipped gaps).
    usize    bytes_consumed{0};
    usize    bytes_skipped_id3v2{0};
    usize    bytes_skipped_id3v1{0};
    usize    bytes_skipped_bad{0};      ///< Bytes of damaged frames/gaps skipped (tolerant mode).
    usize    trailing_garbage_bytes{0}; ///< Non-frame tail bytes after the last valid frame.
    /// First non-fatal parse error (tolerant mode) and the frame
    /// index it occurred at. Ok when the stream parsed cleanly.
    ParseError first_error{ParseError::Ok};
    usize      first_error_frame{0};
    u32      min_bitrate_kbps{0};
    u32      max_bitrate_kbps{0};
    u32      sample_rate_hz{0};
    MpegVersion version{MpegVersion::Mpeg1};
    ChannelMode channel_mode{ChannelMode::Stereo};
    /// API extension (external use only): parser diagnostics below (has_xing / has_vbri / has_id3v2 /
    /// has_id3v1 / bytes_skipped_id3v2 / bytes_skipped_id3v1 / is_cbr)
    /// are populated for external consumers; the in-tree CLI reads the
    /// ParsedMetadata optionals and detail::classify_mode() instead.
    bool     has_xing{false};
    bool     has_vbri{false};
    bool     has_id3v2{false};
    bool     has_id3v1{false};
    /// Coarse diagnostic only: true when every audio frame shared one
    /// bitrate index (so ABR reads as CBR here). The optimizer uses
    /// detail::classify_mode() for the real CBR/ABR/VBR decision.
    bool     is_cbr{false};
    /// Granule-channels whose part2_3_length was re-derived because
    /// the encoder under-reported it (ParseConfig::repair_part2_3).
    usize granules_repaired{0};
    /// Overruns that repair could NOT fix: scalefactor bits plus
    /// the actually consumed Huffman bits exceed 4095, so the
    /// 12-bit part2_3_length field cannot represent the truth.
    usize granules_unrepairable{0};
    /// Frames abandoned because big_values decoding ran out of
    /// main data. Genuine truncation: no length field can
    /// restore bits that are not there.
    usize frames_truncated{0};
    std::chrono::microseconds parse_time{0};
};

// ============================================================================
//  Parsed stream
// ============================================================================

/// The complete result of parsing an MP3 file.
struct ParsedStream {
    /// All decoded audio frames, in source order.
    /// XING / VBRI header frames are *not* included here (they are metadata).
    std::vector<DecodedFrame> frames;
    
    /// Арена, владеющая данными всех кадров.
    /// unique_ptr гарантирует стабильный адрес объекта арены при
    /// перемещении ParsedStream, поэтому ArenaRef и указатели в
    /// DecodedFrame остаются валидными.
    std::unique_ptr<FrameArena> arena;

    /// Optional metadata extracted from the first frame.
    std::optional<XingHeader> xing;
    std::optional<VbriHeader> vbri;
    /// Source LAME extension tag, preserved on re-pack.
    std::optional<LameTag>    lame_tag;
    /// Optional ID3v2 tag found at the start of the stream.
    std::optional<Id3v2Tag>   id3v2;

    /// Optional APE tag (APEv1 / APEv2) found at the tail of the
    /// stream. Preserved verbatim by the optimizer.
    std::optional<ApeTag>    ape;

    /// Optional Lyrics3 (v1 / v2) tag found at the tail of the
    /// stream. Both v2 and v1 are preserved verbatim: v1 has no
    /// length field, so read_lyrics_tag() derives its size by a
    /// bounded backward scan for the "LYRICSBEGIN" marker.
    std::optional<LyricsTag> lyrics;

    /// True if a 128-byte ID3v1 trailer was found at the end.
    bool has_id3v1{false};

    /// Byte offset within the source buffer where the trailing
    /// metadata region (APE + Lyrics3 + ID3v1) begins. Zero if no
    /// trailing metadata is present.
    usize trailing_tags_offset{0};

    /// audio_end_offset bounds the parse loop in parse_chunked().
    /// audio_start_offset is published for external tools that slice
    /// the source buffer; the optimizer uses trailing_tags_offset.
    usize audio_start_offset{0};

    /// Byte offset where audio data ends (before ID3v1, if present).
    usize audio_end_offset{0};

    /// Aggregate statistics.
    ParseStats stats;

    [[nodiscard]] constexpr bool empty() const noexcept {
        return frames.empty();
    }
    [[nodiscard]] constexpr usize frame_count() const noexcept {
        return frames.size();
    }
};

// ============================================================================
//  Streaming metadata (chunked parse)
// ============================================================================

/// Metadata returned by Mp3Parser::parse_chunked(). The audio frames
/// themselves are delivered to the callback, not buffered here.
struct ParsedMetadata {
std::optional<Id3v2Tag>   id3v2;
std::optional<XingHeader> xing;
std::optional<VbriHeader> vbri;
std::optional<LameTag>    lame_tag;
std::optional<ApeTag>     ape;
    std::optional<LyricsTag>  lyrics;
    bool  has_id3v1{false};
    usize trailing_tags_offset{0};
    usize audio_start_offset{0};
    usize audio_end_offset{0};
    usize total_frames{0};
    ParseStats stats;
    /// Арена, владеющая данными кадров, переданных в callback.
    /// Симметрично ParsedStream::arena: parse_chunked() отдаёт владение
    /// сюда, parse() переносит её в ParsedStream. Без этого поля
    /// parse.cpp не компилируется (meta.arena / meta_rc->arena).
    std::unique_ptr<FrameArena> arena;
};

/// Callback for Mp3Parser::parse_chunked(). Receives ownership of the
/// chunk buffer. CONTRACT: the frames must be fully consumed BEFORE the
/// callback returns — after a non-final chunk the parser reclaims the
/// arena, so any retained DecodedFrame would dangle. `is_last=true` is delivered
/// exactly once, at the end (possibly with an empty chunk when the
/// final data frame landed exactly on a chunk boundary).
/// Return `false` to abort parsing; parse_chunked will return
/// ParseError::Cancelled.
using ChunkCallback = std::function<bool(
    std::vector<DecodedFrame>&& frames,
    bool is_last,
    const ParseStats& running_stats)>;

// ============================================================================
//  Parser
// ============================================================================
//
//  Usage:
//
//      Mp3Parser parser{cfg};
//      auto result = parser.parse(file_bytes);
//      if (!result) {
//          std::print("error: {}\n", to_string(result.error()));
//      } else {
//          auto& stream = *result;
//          // stream.frames is a vector<DecodedFrame>
//      }
//
//  The parser is stateless between calls to `parse()` — all per-call state
//  lives in a `ParseContext` allocated on the stack. This makes the parser
//  safe to share across threads, provided each thread calls `parse()` with
//  its own input buffer.
//
class Mp3Parser {
public:
    // -------------------------------------------------------------------
    //  Construction
    // -------------------------------------------------------------------
    explicit Mp3Parser(ParseConfig cfg = {}) noexcept
        : cfg_(cfg) {}

    Mp3Parser(const Mp3Parser&)            = delete;
    Mp3Parser& operator=(const Mp3Parser&) = delete;
    Mp3Parser(Mp3Parser&&) noexcept        = default;
    Mp3Parser& operator=(Mp3Parser&&) noexcept = default;
    ~Mp3Parser() = default;

    // -------------------------------------------------------------------
    //  Main entry point
    // -------------------------------------------------------------------
    //
    //  Parses a whole buffer. The buffer must remain valid for the
    //  duration of the call — the parser does not copy it.
    //
    //  Returns a `ParsedStream` containing all decoded frames plus any
    //  metadata (ID3v2, XING, VBRI).
    //
    [[nodiscard]] std::expected<ParsedStream, ParseError>
    parse(ByteView data) noexcept;

    // -------------------------------------------------------------------
    //  Chunked (streaming) entry point
    // -------------------------------------------------------------------
    //
    //  Same parsing logic as parse(), but emits frames in chunks of
    //  `chunk_frames`. `chunk_frames == 0` is equivalent to
    //  `chunk_frames = SIZE_MAX` (single chunk, identical to parse()).
    //
    //  Peak memory of the parser itself is unchanged (the sliding
    //  reservoir is O(1) by construction); the caller saves memory
    //  by NOT accumulating every DecodedFrame. Each chunk is a valid
    //  ParsedStream fragment for the optimizer pipeline.
    //
    [[nodiscard]] std::expected<ParsedMetadata, ParseError>
    parse_chunked(ByteView data,
                  usize chunk_frames,
                  const ChunkCallback& callback) noexcept;

    // -------------------------------------------------------------------
    //  Fast header-only probe
    // -------------------------------------------------------------------
    //
    //  Locates the first valid frame sync in `data` and parses just the
    //  4-byte header. Does not touch side info or main data.
    //
    //  Useful for:
    //    * Detecting MP3 vs. other formats by magic bytes.
    //    * Fast bitrate probing for `--dry-run`.
    //    * Validating input before allocating buffers.
    //
    [[nodiscard]] MP3PACKER_API_EXTENSION static std::expected<FrameHeader, ParseError>
        probe_first_frame(ByteView data) noexcept;

    // -------------------------------------------------------------------
    //  Sync scanning
    // -------------------------------------------------------------------
    //
    //  Find the byte offset of the first valid MPEG-1/2 Layer III frame
    //  sync in `data`, starting at `start`. Returns `NoSyncFound` if no
    //  valid sync exists.
    //
    //  If `skip_id3v2` is true, a leading ID3v2 tag is skipped. The size
    //  of the tag is written to `out_id3_size` if that pointer is non-null.
    //
    [[nodiscard]] static std::expected<usize, ParseError>
    find_first_sync(ByteView data,
                    bool      skip_id3v2,
                    usize*    out_id3_size = nullptr) noexcept;

    // -------------------------------------------------------------------
    //  Accessors
    // -------------------------------------------------------------------
    [[nodiscard]] const ParseConfig& config() const noexcept { return cfg_; }
    /// API extension (external use only): reconfigure between parses.
    void set_config(ParseConfig cfg) noexcept { cfg_ = cfg; }

private:
    ParseConfig cfg_;
};

// ============================================================================
//  Free functions
// ============================================================================

/// Parse a whole MP3 file in one call.
///
/// Public API (external use only): not called by the in-tree pipeline (which
/// constructs Mp3Parser directly to install a chunk callback).
/// Exposed for callers that only need the complete ParsedStream.
[[nodiscard]] MP3PACKER_API_EXTENSION inline std::expected<ParsedStream, ParseError>
parse_mp3(ByteView data, ParseConfig cfg = {})
{
    Mp3Parser parser{cfg};
    return parser.parse(data);
}

/// Cheap check: does this buffer look like an MP3 stream?
/// Returns true if a valid frame sync is found within the first 4 KiB.
[[nodiscard]] bool
looks_like_mp3(ByteView data) noexcept;

/// Extract the ID3v2 tag descriptor from the start of the buffer, if present.
/// Does not advance any cursor.
[[nodiscard]] std::optional<Id3v2Tag>
read_id3v2_header(ByteView data) noexcept;

// Used by Mp3Parser::parse_chunked() for trailing-tag detection;
// also part of the public API for external callers.
/// Check for a 128-byte ID3v1 trailer at the end of the buffer.
[[nodiscard]] bool
has_id3v1_trailer(ByteView data) noexcept;

// Both readers now take the *raw* main-data buffer instead of
// a `DecodedFrame`.  The XING/VBRI headers sit at the beginning
// of the first frame's main-data region — before Huffman decoding
// consumes any bits — so relying on `DecodedFrame::scalefac_bits`
// (which is empty for the zero-payload XING frames produced by
// LAME and friends) missed them entirely.
[[nodiscard]] MP3PACKER_API_EXTENSION std::optional<XingHeader>
parse_xing_header(std::span<const u8> raw_main_data,
                  bool parse_lame = true) noexcept;

/// Parse the XING/Info body together with its LAME extension.
[[nodiscard]] std::optional<XingHeaderFull>
parse_xing_header_full(std::span<const u8> raw_main_data,
                       bool parse_lame = true) noexcept;
[[nodiscard]] std::optional<VbriHeader>
parse_vbri_header(std::span<const u8> raw_main_data) noexcept;

// ============================================================================
//  Compile-time validation
// ============================================================================

// ---------------------------------------------------------------------------
//  Scalefactor transmission layout — ONE traversal
// ---------------------------------------------------------------------------
//  Bit counting and value decoding read ONE ordered layout, so they
//  cannot drift and shift the Huffman decode.
namespace detail {
struct ScalefactorLayout {
    std::array<u8, 40> len{};   ///< bits per TRANSMITTED scalefactor
    std::array<u8, 40> dest{};  ///< index into Scalefactors::values
    u8   count{0};
    u8   total{0};
    bool mpeg1_long{false};
};
[[nodiscard]] std::optional<ScalefactorLayout>
scalefactor_layout(const GranuleChannelSideInfo& gc,
                   const FrameHeader&            h,
                   usize                         granule,
                   u8                            scfsi) noexcept;
} // namespace detail

static_assert(std::is_trivially_copyable_v<Id3v2Tag>);
static_assert(std::is_trivially_copyable_v<XingHeader>);
// VbriHeader gained a std::vector<u8> (raw_body), so it is no
// longer trivially copyable. Move-constructibility is the
// remaining requirement for storage in ParsedStream.
static_assert(std::is_move_constructible_v<VbriHeader>);
static_assert(std::is_trivially_copyable_v<ParseConfig>);
static_assert(kId3v2HeaderSize == 10,
    "ID3v2 header is exactly 10 bytes");
static_assert(kId3v1TagSize == 128,
    "ID3v1 trailer is exactly 128 bytes");
static_assert(kXingTocSize == 100,
    "XING seek TOC is exactly 100 bytes");

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_PARSE_HPP