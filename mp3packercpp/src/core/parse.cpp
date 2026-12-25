// ============================================================================
//  mp3packercpp — MP3 stream parser implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the Mp3Parser class and the free
//  functions declared in `parse.hpp`.
//
//  See parse.hpp for the design rationale and responsibilities.
//
//  Internal structure
//  ------------------
//  The file is organized into five sections:
//
//    1. Anonymous-namespace helpers:
//         - ID3v2 / ID3v1 detection and syncsafe decoding
//         - Scalefactor length computation (slen tables, ISO 11172-3 B.6/B.7)
//         - Side-info parsing (MPEG-1 and MPEG-2 LSF variants)
//         - ParseContext (sliding reservoir + running state)
//
//    2. Static entry points on Mp3Parser:
//         - find_first_sync()
//         - probe_first_frame()
//
//    3. The main parse() driver.
//
//    4. Free functions:
//         - looks_like_mp3()
//         - read_id3v2_header()
//         - has_id3v1_trailer()
//         - parse_xing_header()
//         - parse_vbri_header()
//
//    5. Compile-time sanity checks.
//
//  License: MIT
// ============================================================================

#include "core/parse.hpp"
#include "core/ape_tag.hpp"
#include "core/crc_table.hpp"
#include "core/lame_header.hpp"
#include "core/lyrics_tag.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

MP3PACKER_WARN_CONVERSION_PUSH

namespace mp3packer::core {

// ============================================================================
//  Anonymous namespace: internal helpers
// ============================================================================

namespace {

// ---------------------------------------------------------------------------
//  Internal constants
// ---------------------------------------------------------------------------

/// Capacity of the sliding reservoir buffer. Must hold:
///   511 bytes (max main_data_begin) + one full frame's main data.
#if defined(MP3PACKER_SELFTEST_TRACE) && MP3PACKER_SELFTEST_TRACE
inline void ptrace(const char* what, usize gr, usize ch, usize n) {
        std::fprintf(stderr, "[parse] %s gr=%zu ch=%zu n=%zu",
                 what, gr, ch, n);
    std::fputc(0x0A, stderr);

    std::fflush(stderr);
}
#else
inline void ptrace(const char*, usize, usize, usize) {}
#endif
inline constexpr usize kReservoirCapacity = 2048;

/// Hard limit on `part2_3_length` (12-bit field).
inline constexpr u32 kMaxPart2_3Length = 0xFFFu;

// Scalefactor band counts are canonical in frame_packer.hpp:
// kMaxSfbLong / kMaxSfbShort / kMaxScalefactors. The kNum*
// aliases below keep the existing call-site spelling while
// deriving all numeric values from the canonical constants
// (removes the previous hard-coded 22 / 13 / 39 duplicates).
inline constexpr u32 kNumSfbLong     = static_cast<u32>(kMaxSfbLong);
inline constexpr u32 kNumSfbShort    = static_cast<u32>(kMaxSfbShort);
inline constexpr u32 kNumShortWindows = 3;
inline constexpr u32 kNumSfbShortTotal = static_cast<u32>(kMaxScalefactors);

// ---------------------------------------------------------------------------
//  Scalefactor-length tables (MPEG-1)
// ---------------------------------------------------------------------------
//
//  The number of bits needed for scalefactors depends on:
//    - scalefac_compress (4 bits, MPEG-1)
//    - block type (long vs. short)
//    - sample rate (for long blocks: which bands use slen1 vs. slen2)
//

// MPEG-1 scalefactor layout constants — ONE place for the
// counting path and the value decoder (they must never drift).
inline constexpr u8 kMpeg1LongScfsiBands  = 21;  // sfb 0..20 covered by scfsi
inline constexpr u8 kMpeg1MixedLongBands  = 2;   // long sfb before short part
inline constexpr u8 kMpeg1MixedShortStart = 3;   // short sfb 0..2 not sent
inline constexpr u8 kMpeg1MixedSfCount =
    kMpeg1MixedLongBands + 3u * (kNumSfbShort - kMpeg1MixedShortStart);

/// For long blocks, the number of scalefactor bands using slen1
/// (the rest use slen2). Indexed by sample rate index
/// (0=44.1k, 1=48k, 2=32k).
inline constexpr std::array<u8, 3> kSlen1BandCountMpeg1 = { 11, 11, 12 };

/// MPEG-1 long-block slen pairs indexed by scalefac_compress.
inline constexpr std::array<std::pair<u8, u8>, 16> kSlenTableMpeg1Long = {{
    {0, 0}, {0, 1}, {0, 2}, {0, 3},
    {3, 0}, {1, 1}, {1, 2}, {1, 3},
    {2, 1}, {2, 2}, {2, 3}, {3, 1},
    {3, 2}, {3, 3}, {4, 2}, {4, 3}
}};

struct SlenQuad { u8 s1, s2, s3, s4; };

// ISO 11172-3 Table B.6. slen3 / slen4 are used only for short
// blocks (sfb 11 / 12 of each window); long blocks use only
// slen1 and slen2.
inline constexpr std::array<SlenQuad, 16> kSlenTableMpeg1Short = []{
    // Derived from the LONG table: slen1/slen2 are identical (ISO Table B.6);
    // short blocks add slen3/slen4, both zero in MPEG-1.
    std::array<SlenQuad, 16> t{};
    for (std::size_t i = 0; i < 16; ++i) {
        t[i].s1 = kSlenTableMpeg1Long[i].first;
        t[i].s2 = kSlenTableMpeg1Long[i].second;
    }
    return t;
}();

// ISO 11172-3 §2.4.3.4 — short-block scalefactors are transmitted
// in window-major order (window 0 sfb 0..12, window 1 sfb 0..12,
// window 2 sfb 0..12). Indexing: kSlenGroupMpeg1Short[13*window+sfb].
inline constexpr std::array<u8, kNumSfbShort> kSlenGroupShortWindow = {
    1,1,1,1,1,1,  2,2,2,2,2,  3,  4
};
inline constexpr std::array<u8, kNumSfbShortTotal> kSlenGroupMpeg1Short = []{
    std::array<u8, kNumSfbShortTotal> t{};
    for (std::size_t w = 0; w < kNumShortWindows; ++w)
        for (std::size_t b = 0; b < kNumSfbShort; ++b)
            t[w * kNumSfbShort + b] = kSlenGroupShortWindow[b];
    return t;
}();

// ISO/IEC 11172-3 Table B.7 scfsi band groups for long blocks.
[[nodiscard]] constexpr u8 long_sfb_group(u8 sfb) noexcept {
    return (sfb < 6u) ? 0u : (sfb < 11u) ? 1u : (sfb < 16u) ? 2u : 3u;
}

// ---------------------------------------------------------------------------
//  ID3v2 helpers
// FrameError -> ParseError (reserved version / non-Layer-III get dedicated
// ParseError values instead of collapsing into InvalidHeader).
[[nodiscard]] constexpr ParseError
map_header_error(FrameError e) noexcept
{
switch (e) {
case FrameError::InvalidVersion:
case FrameError::UnsupportedFeature:
return ParseError::UnsupportedVersion;
case FrameError::InvalidLayer:
return ParseError::UnsupportedLayer;
default:
return ParseError::InvalidHeader;
}
}
// ---------------------------------------------------------------------------

/// Decode a 28-bit syncsafe integer (ID3v2 size field).
[[nodiscard]] constexpr u32
decode_syncsafe28(const u8* p) noexcept
{
    const u32 b0 = p[0] & 0x7Fu;
    const u32 b1 = p[1] & 0x7Fu;
    const u32 b2 = p[2] & 0x7Fu;
    const u32 b3 = p[3] & 0x7Fu;
    return (b0 << 21) | (b1 << 14) | (b2 << 7) | b3;
}

/// Read the ID3v2 header from the start of `data`.
[[nodiscard]] std::optional<Id3v2Tag>
try_read_id3v2(ByteView data, usize max_size,
             bool* out_too_large = nullptr) noexcept
{
    if (data.size() < kId3v2HeaderSize) {
        return std::nullopt;
    }
    if (std::memcmp(data.data(), kId3v2Magic.data(), 3) != 0) {
        return std::nullopt;
    }

    Id3v2Tag tag{};
    tag.major_version = data[3];
    tag.minor_version = data[4];
    tag.flags         = data[5];
    tag.size          = decode_syncsafe28(data.data() + 6);
    tag.body_offset   = kId3v2HeaderSize;

    if (tag.size > max_size) {
            // Report the reason so parse_chunked() can map it to Id3v2TooLarge
            // without decoding the size field a second time.
            if (out_too_large != nullptr) *out_too_large = true;
            return std::nullopt;
        }
    // A conforming ID3v2 size field is syncsafe: bit 7 of every
    // byte is clear. Any high bit set means the tagger wrote a
    // plain big-endian size, which decode_syncsafe28() masked.
    
    const u8* sz = data.data() + 6;
    if (((sz[0] | sz[1] | sz[2] | sz[3]) & 0x80u) != 0u) {
        const u32 be_size = read_be32(sz);
        if (be_size <= max_size
            && kId3v2HeaderSize + be_size <= data.size()) {
            tag.size = be_size;
        }
    }
    if (tag.total_size() > data.size()) {
        return std::nullopt;
    }
    return tag;
}

// ---------------------------------------------------------------------------
//  MPEG-2 LSF scalefactor bits
// ---------------------------------------------------------------------------
//
//  MPEG-2 LSF (ISO/IEC 13818-3 §2.7.1) uses a 9-bit scalefac_compress that
//  encodes four slen values via one of five modes.
//

struct SlenQuadMpeg2 { std::uint8_t s0, s1, s2, s3; };

[[nodiscard]] constexpr SlenQuadMpeg2
decode_slen_mpeg2(std::uint32_t sfc) noexcept
{
    SlenQuadMpeg2 q{0, 0, 0, 0};
    if (sfc < 400u) {
        const std::uint32_t hi = (sfc >> 4) & 0x1Fu;
        const std::uint32_t lo =  sfc       & 0x0Fu;
        q.s0 = static_cast<std::uint8_t>(hi / 5u);
        q.s1 = static_cast<std::uint8_t>(hi % 5u);
        q.s2 = static_cast<std::uint8_t>(lo / 5u);
        q.s3 = static_cast<std::uint8_t>(lo % 5u);
    } else if (sfc < 500u) {
        const std::uint32_t s = sfc - 400u;
        q.s0 = static_cast<std::uint8_t>((s >> 2) / 5u);
        q.s1 = static_cast<std::uint8_t>((s >> 2) % 5u);
        q.s2 = static_cast<std::uint8_t>(s & 3u);
        q.s3 = 0;
    } else {
        const std::uint32_t s = sfc - 500u;
        q.s0 = static_cast<std::uint8_t>(s >> 2);
        q.s1 = static_cast<std::uint8_t>(s & 3u);
        q.s2 = 0;
        q.s3 = 0;
    }
    return q;
}

// ---------------------------------------------------------------------------
//  MPEG-2 LSF scalefactor group layout (ISO/IEC 13818-3 §2.7.1)
// ---------------------------------------------------------------------------
//  Shared by compute_scalefactor_bits_mpeg2() (bit counting) and the
//  scalefactor value decoder in decode_frame(): the 6/5/5/5, 4/4/2/2 and
//  mixed 1/4/2/2 groupings are defined exactly once.
// ---------------------------------------------------------------------------
struct Mpeg2SfGroup { u8 count; u8 slen_index; };

inline constexpr std::array<Mpeg2SfGroup, 4> kMpeg2LongGroups = {{
    {6, 0}, {5, 1}, {5, 2}, {5, 3}
}};
inline constexpr std::array<Mpeg2SfGroup, 4> kMpeg2ShortGroups = {{
    {4, 0}, {4, 1}, {2, 2}, {2, 3}
}};
/// Per-window groups of the short part of a mixed block (sfb 3..11).
inline constexpr std::array<Mpeg2SfGroup, 4> kMpeg2MixedShortGroups = {{
    {1, 0}, {4, 1}, {2, 2}, {2, 3}
}};
/// Long scalefactor bands transmitted before the short part of a mixed block.
inline constexpr u8 kMpeg2MixedLongCount = 2;





// ---------------------------------------------------------------------------
//  Scalefactor bit count (MPEG-1)
// ---------------------------------------------------------------------------
//
// block_type == 1 (start block) uses long scalefactors,
// matching decode_scalefactors' condition
// `is_short = window_switching && block_type == 2`.
//
[[nodiscard]] std::optional<u32>
compute_scalefactor_bits(const GranuleChannelSideInfo& gc,
                         const FrameHeader&            h,
                         std::size_t                   granule = 0,
                         u8                            scfsi = 0) noexcept
{
    // ONE traversal shared with the value decoder.
    const auto layout = detail::scalefactor_layout(gc, h, granule, scfsi);
    if (!layout.has_value()) return std::nullopt;
    u32 total = 0;
    for (u8 i = 0; i < layout->count; ++i) total += layout->len[i];
    return total;
}

// ---------------------------------------------------------------------------
//  Side info parsing
// ---------------------------------------------------------------------------

/// Parse the side info block for one frame.
[[nodiscard]] std::expected<SideInfo, ParseError>
parse_side_info(BitReaderBuffered& reader, const FrameHeader& h) noexcept
{
    SideInfo si{};

    // ---- main_data_begin : 9 bits (MPEG-1) / 8 bits (LSF) ----
    //  ISO/IEC 13818-3 §2.4.3.2. Reading 9 bits for LSF stole one
    //  bit from private_bits and shifted the whole side-info parse.
    si.main_data_begin = mask_to<u16, 9>(
        reader.read(main_data_begin_bits(h.version)));

    // ---- private_bits : 5 / 3 (MPEG-1), 1 / 2 (MPEG-2) -------------------
    const usize channels = h.channels();
    if (h.version == MpegVersion::Mpeg1) {
        si.private_bits = mask_to<u8, 5>(reader.read(channels == 1 ? 5u : 3u));
    } else {
        si.private_bits = mask_to<u8, 5>(reader.read(channels == 1 ? 1u : 2u));
    }

    // ---- scfsi : 4 bits per channel (MPEG-1 only) ------------------------
    if (h.version == MpegVersion::Mpeg1) {
        for (usize ch = 0; ch < channels; ++ch) {
            si.scfsi[ch] = static_cast<u8>(reader.read(4));
        }
    }

    // ---- Per-granule, per-channel side info ------------------------------
    const usize granules = h.granules();
    for (usize gr = 0; gr < granules; ++gr) {
        for (usize ch = 0; ch < channels; ++ch) {
            GranuleChannelSideInfo& gc = si.gr_ch[gr][ch];

            gc.part2_3_length    = mask_to<u16, 12>(reader.read(12));
            gc.big_values        = mask_to<u16, 9>(reader.read(9));
            gc.global_gain       = static_cast<u8>(reader.read(8));
            gc.scalefac_compress = mask_to<std::uint16_t, 9>(
                reader.read(h.version == MpegVersion::Mpeg1 ? 4u : 9u));

            gc.window_switching = reader.read_bit() != 0;

            if (gc.window_switching) {
                gc.block_type       = mask_to<u8, 2>(reader.read(2));
                gc.mixed_block_flag = mask_to<u8, 1>(reader.read_bit());

                // table_select[0..1] (short blocks carry two tables).
                gc.table_select   = mask_to<u8, 5>(reader.read(5));
                gc.table_select_b = mask_to<u8, 5>(reader.read(5));
                gc.table_select_c = 0;

                // subblock_gain[0..2]
                u16 sg = 0;
                for (u32 i = 0; i < 3; ++i) {
                    sg = static_cast<u16>((sg << 3)
                        | static_cast<u16>(reader.read(3)));
                }
                gc.subblock_gain = mask_to<u16, 9>(sg);

                // For short blocks, region counts are not transmitted.
                gc.region0_count = 0;
                gc.region1_count = 0;
            } else {
                // table_select[0..2] — one per region.
                const u8 ts0 = static_cast<u8>(reader.read(5));
                const u8 ts1 = static_cast<u8>(reader.read(5));
                const u8 ts2 = static_cast<u8>(reader.read(5));
                gc.table_select   = mask_to<u8, 5>(ts0);
                gc.table_select_b = mask_to<u8, 5>(ts1);
                gc.table_select_c = mask_to<u8, 5>(ts2);

                gc.region0_count = mask_to<u8, 4>(reader.read(4));
                gc.region1_count = mask_to<u8, 3>(reader.read(3));

                gc.block_type       = 0;
                gc.mixed_block_flag = 0;
                gc.subblock_gain    = 0;
            }

            if (h.version == MpegVersion::Mpeg1) {
                gc.preflag = reader.read_bit() != 0;
            } else {
                gc.preflag = false;
            }

            gc.scalefac_scale     = mask_to<u8, 1>(reader.read_bit());
            gc.count1table_select = reader.read_bit() != 0;

            if (!reader.ok()) {
                return std::unexpected(ParseError::TruncatedSideInfo);
            }
        }
    }

    return si;
}

// ---------------------------------------------------------------------------
//  ParseContext
// ---------------------------------------------------------------------------
//
//  Per-call working state. Lives entirely on the stack (except for the
//  reservoir buffer, which is 2 KiB and could go on the heap if stack
//  pressure is a concern — currently inline).
//

struct ParseContext {
    // ---- Cursor into the source buffer -----------------------------------
    usize cursor{0};
    // Monotonic frame POSITION counter. Unlike stats.frames_parsed
    // it also advances for skipped frames, so debug messages can
    // identify a damaged frame unambiguously.
    usize frame_index{0};

    // ---- Sliding reservoir (ring buffer) ---------------------------------
    //  Ring layout: `head` — индекс самого старого валидного байта,
    //  `size` — число валидных байт в [0, kReservoirCapacity].
    std::array<u8, kReservoirCapacity> reservoir{};
    usize reservoir_head{0};
    usize reservoir_size{0};
    /// Снимок (head, size), взятый непосредственно перед добавлением
    /// main data текущего кадра. rollback_reservoir_for_metadata()
    /// восстанавливает его дословно для XING/VBRI-кадров.
    usize reservoir_head_prev{0};
    usize reservoir_size_prev{0};

    // ---- Stream parameters (fixed after the first frame) -----------------
    MpegVersion version{MpegVersion::Mpeg1};
    ChannelMode channel_mode{ChannelMode::Stereo};
    u32         sample_rate_hz{0};

    // ---- Statistics -------------------------------------------------------
    ParseStats stats{};

    // ---- Scratch: side info bit reader state ------------------------------
    std::array<u8, 64> side_info_buf{};

    std::vector<u8> main_data_scratch;
    /// Арена для данных всех кадров.
    std::unique_ptr<FrameArena> arena;
};

// ---------------------------------------------------------------------------
//  Append main data to the reservoir
// ---------------------------------------------------------------------------
//
//  Called after each frame is parsed. Ring buffer, no O(n) shifts.
//

void
append_to_reservoir(ParseContext& ctx,
                    const u8*     data,
                    usize         size) noexcept
{
    // Corner case: incoming data alone exceeds the whole buffer.
    if (size >= kReservoirCapacity) {
        std::memcpy(ctx.reservoir.data(),
                    data + (size - kReservoirCapacity),
                    kReservoirCapacity);
        ctx.reservoir_head = 0;
        ctx.reservoir_size = kReservoirCapacity;
        return;
    }

    // Write position: one past the current end, modulo capacity.
    const usize write_pos = (ctx.reservoir_head + ctx.reservoir_size)
                          % kReservoirCapacity;

    // Write incoming bytes, handling wrap-around with one or two
    // contiguous memcpy calls.
    if (write_pos + size <= kReservoirCapacity) {
        std::memcpy(ctx.reservoir.data() + write_pos, data, size);
    } else {
        const usize first = kReservoirCapacity - write_pos;
        std::memcpy(ctx.reservoir.data() + write_pos, data, first);
        std::memcpy(ctx.reservoir.data(), data + first, size - first);
    }

    ctx.reservoir_size += size;
    if (ctx.reservoir_size > kReservoirCapacity) {
        const usize overflow = ctx.reservoir_size - kReservoirCapacity;
        ctx.reservoir_head = (ctx.reservoir_head + overflow)
                           % kReservoirCapacity;
        ctx.reservoir_size = kReservoirCapacity;
    }
}

// Keep the reservoir byte-aligned across a TOLERATED skip: the skipped
// frame's main-data bytes physically exist and later frames' main_data_begin
// counts them. Appending (instead of resetting) avoids a ReservoirUnderflow
// cascade after a single damaged frame.
void
append_skipped_frame_main_data(ParseContext& ctx, ByteView data,
                               const FrameHeader& h) noexcept
{
    const usize md_off = ctx.cursor + main_data_offset(h);
    const usize md_end = ctx.cursor + h.frame_bytes();
    if (md_off < md_end && md_end <= data.size()) {
        append_to_reservoir(ctx, data.data() + md_off, md_end - md_off);
    }
}

// Rollback the main-data bytes appended to the reservoir for a
// frame that turned out to be a metadata frame (XING / Info / VBRI).
// Such frames do not participate in the audio bit reservoir; leaving
// their bytes in it would corrupt the decode of any later frame that
// borrows from the reservoir.
inline void rollback_reservoir_for_metadata(ParseContext&      ctx,
                                           const FrameHeader& h) noexcept
{
    (void)h;
    // Exact restore of the pre-append (head, size) pair: a plain
    // `size -= added` would leave `head` advanced after a wrap.
    ctx.reservoir_head = ctx.reservoir_head_prev;
    ctx.reservoir_size = ctx.reservoir_size_prev;
}

// ---------------------------------------------------------------------------
//  Frame-scoped arena rollback (RAII)
// ---------------------------------------------------------------------------
//  A frame reserves arena space per granule/channel. Truncating to the
//  CURRENT granule's offset leaves earlier granules of the same discarded
//  frame in the arena forever. Snapshot all three sizes at frame entry.
struct ArenaFrameGuard {
    FrameArena* a{nullptr};
    usize bv{0}, c1{0}, sf{0};
    bool committed{false};
    explicit ArenaFrameGuard(FrameArena* ar) noexcept
        : a(ar)
        , bv(ar ? ar->big_values.size() : 0)
        , c1(ar ? ar->count1.size() : 0)
        , sf(ar ? ar->scalefac_bits.size() : 0) {}
    void rollback() noexcept {
        if (a == nullptr) return;
        a->truncate_big_values(bv);
        a->truncate_count1(c1);
        a->truncate_scalefac_bits(sf);
    }
    void commit() noexcept { committed = true; }
    ~ArenaFrameGuard() { if (!committed) rollback(); }
};
// ---------------------------------------------------------------------------
//  Decode one frame into a DecodedFrame
// ---------------------------------------------------------------------------
//
//  This is the core worker. It:
//    1. Assembles the frame's main-data bitstream (reservoir + current).
//    2. Parses scalefactor bits (raw preservation).
//    3. Decodes Huffman-coded big_values + count1 regions.
//    4. Updates the reservoir with this frame's main data.
//
[[nodiscard]] std::expected<DecodedFrame, ParseError>
decode_frame(ParseContext&         ctx,
             ByteView              data,
             const FrameHeader&    header,
             const ParseConfig&    cfg) noexcept
{
    // ---- Locate side info and main data ----------------------------------
    const usize frame_start = ctx.cursor;
    const usize frame_size  = header.frame_bytes();
    if (frame_start + frame_size > data.size()) {
        return std::unexpected(ParseError::TruncatedMainData);
    }

    const usize side_info_offset = frame_start + 4 + (header.has_crc ? 2 : 0);
    // Centralise the overhead formula — single source of truth in
    // frame_packer.cpp::main_data_offset(). Renamed the local to
    // main_data_pos to avoid shadowing the free function.
    const usize main_data_pos =
        frame_start + mp3packer::core::main_data_offset(header);

    if (main_data_pos > frame_start + frame_size) {
        return std::unexpected(ParseError::TruncatedSideInfo);
    }

    // ---- Parse side info via a bit reader over the side-info block -------
    std::memcpy(ctx.side_info_buf.data(),
                data.data() + side_info_offset,
                header.side_info_bytes());

    BitReaderBuffered si_reader{
        std::span<const u8>{ ctx.side_info_buf.data(),
                             header.side_info_bytes() } };

    auto si_rc = parse_side_info(si_reader, header);
    if (!si_rc.has_value()) {
        return std::unexpected(si_rc.error());
    }

    // ---- Build the DecodedFrame ------------------------------------------
    DecodedFrame frame{};
    frame.arena = ctx.arena.get();
    frame.source_offset = frame_start;
    frame.header        = header;
    frame.side_info     = std::move(*si_rc);

    // ---- Validate main_data_begin ----------------------------------------
    if (frame.side_info.main_data_begin > ctx.reservoir_size) {
        return std::unexpected(ParseError::ReservoirUnderflow);
    }
    // Lightweight prescan: side info parsed, reservoir kept continuous,
    // nothing else decoded. No arena reservations happen before this point.
    if (cfg.lightweight) {
        const usize md_pos = frame_start + main_data_offset(header);
        const usize md_end = frame_start + frame_size;
        ctx.reservoir_head_prev = ctx.reservoir_head;
        ctx.reservoir_size_prev = ctx.reservoir_size;
        if (md_pos < md_end) {
            append_to_reservoir(ctx, data.data() + md_pos, md_end - md_pos);
        }
        return frame;
    }

    // ---- Assemble the main-data bitstream --------------------------------
    const usize borrowed = frame.side_info.main_data_begin;
    const usize current_main = (frame_start + frame_size) - main_data_pos;

    std::vector<u8>& main_data = ctx.main_data_scratch;
    try {
        main_data.resize(borrowed + current_main);
    } catch (...) {
        return std::unexpected(ParseError::OutputTooLarge);
    }

    if (borrowed > 0) {
        // Ring read: the last `borrowed` bytes are the contiguous
        // region starting at (head + size - borrowed) mod capacity.
        const usize read_start =
            (ctx.reservoir_head + ctx.reservoir_size - borrowed)
            % kReservoirCapacity;
        if (read_start + borrowed <= kReservoirCapacity) {
            std::memcpy(main_data.data(),
                        ctx.reservoir.data() + read_start,
                        borrowed);
        } else {
            const usize first = kReservoirCapacity - read_start;
            std::memcpy(main_data.data(),
                        ctx.reservoir.data() + read_start,
                        first);
            std::memcpy(main_data.data() + first,
                        ctx.reservoir.data(),
                        borrowed - first);
        }
    }
    if (current_main > 0) {
        std::memcpy(main_data.data() + borrowed,
                    data.data() + main_data_pos,
                    current_main);
    }

    BitReader mr{std::span<const u8>{main_data.data(), main_data.size()}};

    // ---- Per-granule/channel decode --------------------------------------
    // Rolls the WHOLE frame back on any error path below.
    ArenaFrameGuard arena_guard{ctx.arena.get()};
    const usize granules  = header.granules();
    const usize channels  = header.channels();

    for (usize gr = 0; gr < granules; ++gr) {
        for (usize ch = 0; ch < channels; ++ch) {
            const auto& gc = frame.side_info.gr_ch[gr][ch];

            // ---- Scalefactor bits (part 2) --------------------------------
            //  Raw bits are preserved verbatim for bit-exact round-trip.
            const u8 scfsi_for_ch = (gr == 1 && ch < 2)
                ? frame.side_info.scfsi[ch]
                : static_cast<u8>(0);
            auto sf_bits_count = compute_scalefactor_bits(
                gc, header, gr, scfsi_for_ch);
            if (!sf_bits_count.has_value()) {
                return std::unexpected(ParseError::ScalefactorDecodeFailed);
            }

            const u32 sf_total_bits = *sf_bits_count;
            const u32 part2_3 = gc.part2_3_length;

            if (sf_total_bits > part2_3) {
                return std::unexpected(ParseError::ScalefactorDecodeFailed);
            }

            frame.scalefac_bit_count[gr][ch] =
                static_cast<std::uint16_t>(sf_total_bits);
            ArenaRef sf_ref;
            std::span<std::uint8_t> sf_span;
            try {
                const std::size_t sf_bytes = (sf_total_bits + 7u) / 8u;
                auto res = ctx.arena->reserve_scalefac_bits(sf_bytes);
                sf_ref = res.first;
                sf_span = res.second;
            } catch (...) {
                return std::unexpected(ParseError::OutputTooLarge);
            }

                // 32 bits per read instead of 8: ~4x fewer BitReader
                // calls on the scalefactor hot path.
                {
                    u32 done = 0;
                    usize bi = 0;
                    while (done < sf_total_bits) {
                        const u32 take = std::min(32u, sf_total_bits - done);
                        const u32 v = mr.read(take);
                        u8 tmp[4];
                        write_be32(tmp, v << (32 - take));
                        const usize nbytes = (take + 7u) / 8u;
                        std::memcpy(sf_span.data() + bi, tmp, nbytes);
                        bi += nbytes;
                        done += take;
                    }
                    if (!mr.ok()) {
                        return std::unexpected(ParseError::TruncatedMainData);
                    }
                }

            // ---- Decode scalefactor values --------------------------------
            //  Optional (cfg.decode_scalefactors). Raw bits above are
            //  sufficient for bit-exact round-trip; these values are used
            //  by diagnostics and by verify_round_trip.
            frame.scalefac_bits[gr][ch] = sf_ref;
            if (cfg.decode_scalefactors) {
                // Layout-driven decode: identical order to the bit counter.
                auto& sfo = frame.scalefactors[gr][ch];
                const auto layout =
                    detail::scalefactor_layout(gc, header, gr, scfsi_for_ch);
                if (!layout.has_value()) {
                    return std::unexpected(ParseError::ScalefactorDecodeFailed);
                }
                sfo.count = layout->total;
                BitReader sf_reader{std::span<const u8>{
                    sf_span.data(), sf_span.size()}};
                // MPEG-1 long, granule 1: scfsi-covered bands are inherited
                // from granule 0 and are NOT transmitted.
                if (layout->mpeg1_long && gr == 1) {
                    const auto& prev_vals = frame.scalefactors[0][ch];
                    for (u8 sfb = 0; sfb < kMpeg1LongScfsiBands; ++sfb) {
                        if ((scfsi_for_ch & (1u << long_sfb_group(sfb))) != 0u)
                            sfo.values[sfb] = prev_vals.values[sfb];
                    }
                }
                for (u8 k = 0; k < layout->count; ++k) {
                    sfo.values[layout->dest[k]] =
                        static_cast<i8>(sf_reader.read(layout->len[k]));
                }
                if (!sf_reader.ok()) {
                    return std::unexpected(ParseError::ScalefactorDecodeFailed);
                }
            }

            // ---- Huffman data (part 3) ------------------------------------
            const u32 part3_bits = part2_3 - sf_total_bits;
            const u32 mr_start = static_cast<u32>(mr.bit_position());

            // Declared at granule/channel scope: the assignment
            // frame.count1[gr][ch] = c1_ref; lives AFTER the
            // decode_huffman block closes.
            ArenaRef c1_ref;
            if (cfg.decode_huffman) {
                const u32 n_big_pairs = gc.big_values;
                // ISO 11172-3 limits big_values to 288 pairs
                // (576 coefficients). Larger values would overflow
                // the region boundaries and silently corrupt decode.
                if (n_big_pairs > kMaxBigValues) {
                    {
                    if (cfg.debug_parse) {
                std::fprintf(stderr,
                    "[parse] big_values=%u > kMaxBigValues=%zu "
                    "frame=%zu gr=%zu ch=%zu\n",
                    n_big_pairs, kMaxBigValues,
                    ctx.stats.frames_parsed, gr, ch);
            }
                    return std::unexpected(ParseError::HuffmanDecodeFailed);
                }
                }
                if (gc.table_select >= kNumHuffmanTables) {
                    {
                    if (cfg.debug_parse) {
                std::fprintf(stderr,
                    "[parse] invalid table_select=%u "
                    "(a=%u b=%u c=%u) frame=%zu gr=%zu ch=%zu\n",
                    gc.table_select, gc.table_select,
                    gc.table_select_b, gc.table_select_c,
                    ctx.stats.frames_parsed, gr, ch);
            }
                    return std::unexpected(ParseError::HuffmanDecodeFailed);
                }
                }

                const BigValuesRegions regs = compute_big_values_regions(
                    static_cast<std::uint16_t>(n_big_pairs),
                    gc.window_switching != 0,
                    gc.block_type,
                    gc.table_select,
                    gc.table_select_b,
                    gc.table_select_c,
                    gc.region0_count,
                    gc.region1_count,
                    header.sample_rate_hz());
                // декодируем прямо в неё, минуя временный вектор.
ptrace("bv-alloc", gr, ch, regs.total_pairs);
                ArenaRef bv_ref;
                std::span<QuantPair> bv_span;
                try {
                    auto res = ctx.arena->reserve_big_values(regs.total_pairs);
                    bv_ref = res.first;
                    bv_span = res.second;
                } catch (...) {
                    return std::unexpected(ParseError::OutputTooLarge);
                }
                ptrace("bv-res", gr, ch, bv_span.size());
                auto bv_rc = decode_big_values_regions_into(mr, regs, bv_span);
                if (!bv_rc.has_value()) {
                    {
                        if (cfg.debug_parse) {
                const auto _err_view = to_string(bv_rc.error());
                std::fprintf(stderr,
                    "[parse] big_values decode failed: %.*s "
                    "frame=%zu off=0x%zX gr=%zu ch=%zu "
                    "big_values=%u table=%u/%u/%u region=%u/%u "
                    "part2_3=%u sf_bits=%u part3_bits=%u\n",
                    static_cast<int>(_err_view.size()),
                    _err_view.data(),
                    ctx.frame_index, ctx.cursor, gr, ch,
                    gc.big_values, gc.table_select,
                    gc.table_select_b, gc.table_select_c,
                    gc.region0_count, gc.region1_count,
                    part2_3, sf_total_bits, part3_bits);
            }
                    if (bv_rc.error() == HuffmanError::BitstreamTruncated) {
                        ++ctx.stats.frames_truncated;
                    }
                    return std::unexpected(ParseError::HuffmanDecodeFailed);
                }
                }
                frame.big_values[gr][ch] = bv_ref;
                ptrace("bv-ok", gr, ch, bv_span.size());

                // ---- count1 region ----------------------------------------
                // count1 geometry (ISO 11172-3 §2.4.2.7): big_values covers
                // 2*big_values spectral lines; the remainder up to 576 is
                // coded in quadruples. Deriving the count from the spectrum
                // (not from the remaining BIT budget, which is a category
                // error) stops the decoder from inventing all-zero quads
                // out of the trailing padding when the budget is generous.
                const u32 bv_lines   = n_big_pairs * 2u;
                const u32 tail_lines = (576u > bv_lines) ? (576u - bv_lines) : 0u;
                const u32 max_quads  = std::min<u32>(
                    tail_lines / 4u, kMaxCount1Quads);

            if (max_quads > 0) {
                ptrace("c1-alloc", gr, ch, max_quads);
                std::span<Count1Quad> c1_span;
                    try {
                        auto res = ctx.arena->reserve_count1(max_quads);
                        c1_ref = res.first;
                        c1_span = res.second;
                    } catch (...) {
                        return std::unexpected(ParseError::OutputTooLarge);
                    }

                    // Batched multi-symbol decode with a strict
                    // part3_bits budget. The decoder will not consume
                    // more than `remaining_bits`, even when the region
                    // is padded with trailing zeros.
                    const u32 before_batch =
                        static_cast<u32>(mr.bit_position()) - mr_start;
                    const u32 remaining_bits = (part3_bits > before_batch)
                                             ? (part3_bits - before_batch)
                                             : 0u;

                    if (c1_span.data() == nullptr) {
                    return std::unexpected(
                        ParseError::OutputTooLarge);
                }
#if defined(MP3PACKER_SELFTEST_TRACE) && MP3PACKER_SELFTEST_TRACE
            // Diagnostic: pin the arena / span state at the count1 decode
            // call site (crash localisation under trace builds).
            std::fprintf(stderr,
                "[parse] c1: arena=%p c1data=%p c1size=%zu "
                "span=%p spanlen=%zu quads=%u bits=%u\n",
                static_cast<const void*>(ctx.arena.get()),
                static_cast<const void*>(ctx.arena->count1.data()),
                ctx.arena->count1.size(),
                static_cast<const void*>(c1_span.data()), c1_span.size(),
                max_quads, remaining_bits);
            std::fflush(stderr);
#endif
                #if defined(MP3PACKER_SELFTEST_TRACE) && MP3PACKER_SELFTEST_TRACE
                            std::fprintf(stderr,
                                "[parse] c1-budget: part3=%u before=%u remaining=%u "
                                "max_quads=%u bv_pairs=%u\n",
                                part3_bits, before_batch, remaining_bits,
                                max_quads, n_big_pairs);
                            std::fflush(stderr);
                #endif
                            auto batch_rc = decode_count1_batched(
                        mr,
                        gc.count1table_select,
                        max_quads,
                        c1_span,
                        static_cast<std::size_t>(remaining_bits));
                    if (!batch_rc.has_value()) {
                        // Roll back every reservation made for this
                        // granule/channel: count1, big_values, scalefac.
                        // Each vector returns to its own pre-reserve size,
                        // so earlier granules stay intact.
                        return std::unexpected(
                            ParseError::HuffmanDecodeFailed);
                    }
                    c1_ref.count = static_cast<std::uint32_t>(*batch_rc);
                    // --repair diagnostic: count1 filled the whole spectrum at the declared
                    // budget (no rzero left). Auto-extending is unsafe on conformant frames,
                    // so surface it instead of silently dropping the tail.
                    if (cfg.repair_part2_3 && cfg.debug_parse
                        && c1_ref.count == max_quads && remaining_bits != 0) {
                        std::fprintf(stderr,
                            "[parse] repair: count1 filled spectrum at declared budget "
                            "(%u quads) frame=%zu off=0x%zX - possible under-reported "
                            "part2_3_length\n",
                            c1_ref.count, ctx.frame_index, ctx.cursor);
                    }
                    ptrace("c1-ok", gr, ch, c1_ref.count);
                }
            }

            // count1 reference; stays empty when the region has no quads.
            frame.count1[gr][ch] = c1_ref;
            
            // Advance the reader past the Huffman bits we did not decode.
            // propagate truncation.
            const u32 after = static_cast<u32>(mr.bit_position()) - mr_start;
            // A decoder that consumed more bits than `part3_bits`
            // over-read into the next granule/channel; treat it
            // as a hard error rather than silently corrupting the
            // downstream decode.
            // --repair: the encoder under-reported part2_3_length. The
            // bitstream itself is self-consistent (big_values + count1 were
            // decoded sequentially from the real bit positions), so re-derive
            // the field from the bits actually consumed instead of dropping
            // the frame. Without --repair this stays a hard error.
            u32 effective_part3 = part3_bits;
            if (after > part3_bits) {
                const u32 repaired = sf_total_bits + after;
                if (cfg.repair_part2_3 && repaired <= kMaxPart2_3Length) {
                    frame.side_info.gr_ch[gr][ch].part2_3_length =
                        mask_to<u16, 12>(repaired);
                    effective_part3 = after;
                    ++ctx.stats.granules_repaired;
                    if (cfg.debug_parse) {
                        std::fprintf(stderr,
                            "[parse] repair part2_3: %u -> %u "
                            "frame=%zu off=0x%zX gr=%zu ch=%zu\n",
                            part2_3, repaired,
                            ctx.frame_index, ctx.cursor, gr, ch);
                    }
                } else {
                    if (cfg.debug_parse) {
                        std::fprintf(stderr,
                            "[parse] huffman overrun: after=%u > "
                            "part3_bits=%u frame=%zu off=0x%zX gr=%zu ch=%zu "
                            "big_values=%u part2_3=%u sf_bits=%u "
                            "ws=%u bt=%u r0c=%u r1c=%u\n",
                            after, part3_bits,
                            ctx.frame_index, ctx.cursor, gr, ch,
                            static_cast<unsigned>(gc.big_values),
                            part2_3, sf_total_bits,
                            gc.window_switching ? 1u : 0u,
                            static_cast<unsigned>(gc.block_type),
                            static_cast<unsigned>(gc.region0_count),
                            static_cast<unsigned>(gc.region1_count));
                    }
                    ++ctx.stats.granules_unrepairable;
                    return std::unexpected(ParseError::HuffmanDecodeFailed);
                }
            }
            const u32 trailing = effective_part3 - after;
            if (trailing > 0) {
                mr.skip(trailing);
                if (!mr.ok()) {
                    // mr.error() returns HuffmanError; the enclosing
                    // function yields ParseError — map explicitly.
                    return std::unexpected(ParseError::HuffmanDecodeFailed);
                }
            }
            if (gr + 1 == granules && ch + 1 == channels) {
                frame.trailing_padding_bits =
                    static_cast<std::uint8_t>(std::min<u32>(trailing, 255u));
            }

        }
    }


    // ---- Preserve source CRC (bit-exact round-trip) ----------------------
    if (header.has_crc && header.version == MpegVersion::Mpeg1) {
        frame.crc = read_be16(data.data() + frame_start + 4);
    }

    // ---- Optional CRC verification ----------------------------------------
    if (cfg.verify_crc && header.has_crc
        && header.version == MpegVersion::Mpeg1)
    {
        const usize crc_off  = frame_start + 4;
        const usize side_off = frame_start + 6;
        const usize side_sz  = header.side_info_bytes();

        if (side_off + side_sz > data.size()) {
            return std::unexpected(ParseError::TruncatedCrc);
        }

        // Bounds-checked helper: a corrupt frame could push crc_off past EOF.
const auto expected_rc = read_be16_at(ByteView{data}, crc_off);
if (!expected_rc.has_value()) {
    return std::unexpected(ParseError::TruncatedCrc);
}
const u16 expected = *expected_rc;

        const u16 computed = crc16::frame_crc(
            data.data() + frame_start, data.data() + side_off, side_sz);
        if (computed != expected) {
            return std::unexpected(ParseError::CrcMismatch);
        }
    }

    // ---- Append this frame's current main data to the reservoir ----------
    // Snapshot for rollback_reservoir_for_metadata(): taken
    // unconditionally so a zero-payload frame restores a no-op.
    ctx.reservoir_head_prev = ctx.reservoir_head;
    ctx.reservoir_size_prev = ctx.reservoir_size;
    if (current_main > 0) {
        append_to_reservoir(ctx, data.data() + main_data_pos, current_main);
    }
    arena_guard.commit();
    return frame;
}

} // anonymous namespace

// ============================================================================
//  Mp3Parser::find_first_sync
// ============================================================================

// ---------------------------------------------------------------------------
//  ONE scalefactor traversal (bit counting + value decoding)
// ---------------------------------------------------------------------------
namespace detail {
std::optional<ScalefactorLayout>
scalefactor_layout(const GranuleChannelSideInfo& gc,
                   const FrameHeader&            h,
                   usize                         granule,
                   u8                            scfsi) noexcept
{
    ScalefactorLayout L{};
    auto push = [&](u8 len, u8 dest) -> bool {
        if (L.count >= L.len.size()) return false;
        L.len[L.count]  = len;
        L.dest[L.count] = dest;
        ++L.count;
        return true;
    };

    if (h.version == MpegVersion::Mpeg1) {
        const auto [s1, s2] = kSlenTableMpeg1Long[gc.scalefac_compress & 0x0Fu];
        const u8 sr_idx = h.samplerate_idx & 0x03u;
        if (sr_idx >= kSlen1BandCountMpeg1.size()) return std::nullopt;
        const u8 n1 = kSlen1BandCountMpeg1[sr_idx];

        if (!has_short_blocks(gc)) {
            L.total      = static_cast<u8>(kNumSfbLong);
            L.mpeg1_long = true;
            for (u8 sfb = 0; sfb < kMpeg1LongScfsiBands; ++sfb) {
                if (granule == 1
                    && (scfsi & (1u << long_sfb_group(sfb))) != 0u) continue;
                if (!push((sfb < n1) ? s1 : s2, sfb)) return std::nullopt;
            }
            if (!push(s2, kMpeg1LongScfsiBands)) return std::nullopt;
            return L;
        }

        const SlenQuad q = kSlenTableMpeg1Short[gc.scalefac_compress & 0x0Fu];
        const std::array<u8, 4> slen = {q.s1, q.s2, q.s3, q.s4};
        u8 dest = 0;
        if (gc.mixed_block_flag) {
            L.total = static_cast<u8>(kMpeg1MixedSfCount);
            for (u8 sfb = 0; sfb < kMpeg1MixedLongBands; ++sfb) {
                if (!push((sfb < n1) ? s1 : s2, dest++)) return std::nullopt;
            }
            for (u8 w = 0; w < kNumShortWindows; ++w) {
                for (u8 sfb = kMpeg1MixedShortStart; sfb < kNumSfbShort; ++sfb) {
                    const u8 g = kSlenGroupMpeg1Short[13 * w + sfb];
                    if (g < 1 || g > 4) return std::nullopt;
                    if (!push(slen[g - 1], dest++)) return std::nullopt;
                }
            }
            return L;
        }
        L.total = static_cast<u8>(kNumSfbShortTotal);
        for (usize i = 0; i < kSlenGroupMpeg1Short.size(); ++i) {
            const u8 g = kSlenGroupMpeg1Short[i];
            if (g < 1 || g > 4) return std::nullopt;
            if (!push(slen[g - 1], static_cast<u8>(i))) return std::nullopt;
        }
        return L;
    }

    // ---- MPEG-2 LSF (ISO/IEC 13818-3 §2.7.1) --------------------------
    const auto q2 = decode_slen_mpeg2(gc.scalefac_compress & 0x1FFu);
    const std::array<u8, 4> slen = {q2.s0, q2.s1, q2.s2, q2.s3};
    u8 dest = 0;
    auto groups = [&](const std::array<Mpeg2SfGroup, 4>& gs, u8 times) -> bool {
        for (u8 t = 0; t < times; ++t)
            for (const auto& g : gs)
                for (u8 k = 0; k < g.count; ++k)
                    if (!push(slen[g.slen_index], dest++)) return false;
        return true;
    };
    const bool is_short = has_short_blocks(gc);
    if (is_short && gc.mixed_block_flag) {
        L.total = static_cast<u8>(kMpeg2MixedLongCount + 27u);
        for (u8 k = 0; k < kMpeg2MixedLongCount; ++k)
            if (!push(slen[0], dest++)) return std::nullopt;
        if (!groups(kMpeg2MixedShortGroups, 3)) return std::nullopt;
        return L;
    }
    if (!is_short) {
        L.total = 21;
        if (!groups(kMpeg2LongGroups, 1)) return std::nullopt;
        return L;
    }
    L.total = 36;
    if (!groups(kMpeg2ShortGroups, 3)) return std::nullopt;
    return L;
}
} // namespace detail

std::expected<usize, ParseError>
Mp3Parser::find_first_sync(ByteView data,
                           bool     skip_id3v2_tag,
                           usize*   out_id3_size) noexcept
{
    if (data.empty()) {
        return std::unexpected(ParseError::EmptyInput);
    }

    usize cursor = 0;

    // ---- Skip leading ID3v2 tag if requested ------------------------------
    if (skip_id3v2_tag) {
// Single source of truth for ID3v2 sizing: try_read_id3v2()
// handles the syncsafe/BE fallback, the sanity cap and the
// footer.
if (auto tag = try_read_id3v2(data, kMaxId3v2Size)) {
const usize total = tag->total_size();
if (out_id3_size) *out_id3_size = total;
if (total >= data.size()) {
return std::unexpected(ParseError::TruncatedHeader);
}
cursor = total;
}
}

    // ---- Scan for frame sync ------------------------------------------
    // Delegates to the shared scanner in frame_packer.cpp — one
    // implementation, identical false-positive filtering.
    const usize sync = find_next_sync(data, cursor);
    if (sync >= data.size()) {
        return std::unexpected(ParseError::NoSyncFound);
    }
    return sync;
}

// ============================================================================
//  Mp3Parser::probe_first_frame
// ============================================================================

std::expected<FrameHeader, ParseError>
Mp3Parser::probe_first_frame(ByteView data) noexcept
{
    auto sync_rc = find_first_sync(data, true, nullptr);
    if (!sync_rc.has_value()) {
        return std::unexpected(sync_rc.error());
    }
    const usize offset = *sync_rc;

    if (offset + 4 > data.size()) {
        return std::unexpected(ParseError::TruncatedHeader);
    }

    auto hdr_rc = parse_frame_header(data, offset);
    if (!hdr_rc.has_value()) {
        return std::unexpected(ParseError::InvalidHeader);
    }
    return *hdr_rc;
}

std::expected<ParsedMetadata, ParseError>
Mp3Parser::parse_chunked(ByteView data, usize chunk_frames,
                         const ChunkCallback& callback) noexcept
{
    if (data.empty()) {
        return std::unexpected(ParseError::EmptyInput);
    }
    if (chunk_frames == 0) {
        chunk_frames = std::numeric_limits<usize>::max();
    }

    const auto t_start = std::chrono::steady_clock::now();

    ParsedMetadata meta;
    ParseContext ctx;
    ctx.arena = std::make_unique<FrameArena>();

    // ---- Detect leading ID3v2 tag -----------------------------------------
    if (cfg_.skip_id3v2) {
            // ONE decode: try_read_id3v2 owns the syncsafe/BE fallback, the
            // sanity cap and the footer, and reports why it declined.
            bool too_large = false;
            if (auto id3 = try_read_id3v2(data, cfg_.max_id3v2_size, &too_large)) {
                meta.id3v2 = *id3;
                ctx.stats.has_id3v2 = true;
                ctx.stats.bytes_skipped_id3v2 = id3->total_size();
                ctx.cursor = id3->total_size();
            } else if (too_large) {
                return std::unexpected(ParseError::Id3v2TooLarge);
            }
        }

    // ---- Detect trailing ID3v1 / APE / Lyrics3 ----------------------------
    if (data.size() >= kId3v1TagSize) {
        if (has_id3v1_trailer(data)) {
            meta.has_id3v1 = true;
            ctx.stats.has_id3v1 = true;
            ctx.stats.bytes_skipped_id3v1 = kId3v1TagSize;
        }
        usize cursor = meta.has_id3v1
            ? (data.size() - kId3v1TagSize)
            : data.size();

        auto try_ape = [&]() -> bool {
            if (cursor < kApeFooterSize) return false;
            auto rc = read_ape_footer(data, cursor - kApeFooterSize);
            if (!rc.has_value() || !rc->has_value()) return false;
            meta.ape = std::move(rc->value());
            cursor -= meta.ape->total_size();
            return true;
        };
        try_ape();

        if (auto lyr = read_lyrics_tag(data, cursor)) {
            meta.lyrics = *lyr;
            if (lyr->total_size > 0) cursor -= lyr->total_size;
            try_ape();
        }
        if (cursor < data.size()) {
            meta.trailing_tags_offset = cursor;
        }
    }

    // ---- Scan for the first frame sync ------------------------------------
    auto sync_rc = find_first_sync(
        data.subspan(ctx.cursor), false, nullptr);
    if (!sync_rc.has_value()) {
        return std::unexpected(sync_rc.error());
    }
    ctx.cursor += *sync_rc;
    meta.audio_start_offset = ctx.cursor;

    auto first_hdr_rc = FrameHeader::from_bytes(
        std::span<const u8, 4>{ data.data() + ctx.cursor, 4 });
    if (!first_hdr_rc.has_value()) {
return std::unexpected(map_header_error(first_hdr_rc.error()));
}
    const FrameHeader& first_hdr = *first_hdr_rc;

    ctx.version         = first_hdr.version;
    ctx.channel_mode    = first_hdr.mode;
    ctx.sample_rate_hz  = first_hdr.sample_rate_hz();

    ctx.stats.version        = first_hdr.version;
    ctx.stats.channel_mode   = first_hdr.mode;
    ctx.stats.sample_rate_hz = first_hdr.sample_rate_hz();
    ctx.stats.min_bitrate_kbps = std::numeric_limits<u32>::max();
    ctx.stats.max_bitrate_kbps = 0;

    meta.audio_end_offset = (meta.trailing_tags_offset > 0)
        ? meta.trailing_tags_offset : data.size();

    // ---- Main loop --------------------------------------------------------
    bool seen_audio_frame  = false;
bool mode_pending      = false;
    u8   first_idx         = first_hdr.bitrate_idx;
    bool seen_non_matching = false;

    std::vector<DecodedFrame> chunk;

    auto flush_chunk = [&](bool is_last) -> bool {
        bool ok = callback(std::move(chunk), is_last, ctx.stats);
        chunk = std::vector<DecodedFrame>{};
        // The callback consumes the chunk synchronously. Reclaim the arena
        // so peak memory stays O(chunk), not O(whole stream). Frames must
        // not outlive the callback; parse() uses one last chunk and keeps it.
        if (ok && !is_last && ctx.arena) {
            ctx.arena->truncate_big_values(0);
            ctx.arena->truncate_count1(0);
            ctx.arena->truncate_scalefac_bits(0);
        }
        return ok;
    };
    // Shared bad-frame handler for the sync-mismatch and bad-header paths
    // (one resync / tolerate / strict implementation).
    // Returns: 0 = skip one byte and continue, 1 = trailing garbage
    // (stop the stream), 2 = hard error (caller supplies its ParseError).
    auto handle_bad_frame = [&](const char* tail_what,
                                const char* gap_what) -> int {
        const usize resync = find_next_sync(
            data.first(meta.audio_end_offset), ctx.cursor + 1);
        if (resync >= meta.audio_end_offset) {
            if (cfg_.debug_parse) {
                std::fprintf(stderr,
                    "[parse] %s at offset %zu (%zu bytes) after %zu frames\n",
                    tail_what, ctx.cursor,
                    meta.audio_end_offset - ctx.cursor,
                    ctx.stats.frames_parsed);
            }
            ctx.stats.trailing_garbage_bytes =
                meta.audio_end_offset - ctx.cursor;
            return 1;
        }
        if (cfg_.tolerate_bad_frames) {
            if (ctx.stats.first_error == ParseError::Ok) {
                ctx.stats.first_error = ParseError::InvalidHeader;
                            ctx.stats.first_error_frame = ctx.stats.frames_parsed;
                        }
                        // ONE skip event, O(1) jump to the next sync; the
                        // reservoir is reset so later frames cannot borrow foreign bytes.
                        ctx.stats.frames_skipped++;
                        ctx.stats.bytes_skipped_bad += resync - ctx.cursor;
                        ctx.cursor = resync;
                        ctx.reservoir_head = 0;
                        ctx.reservoir_size = 0;
            return 0;
        }
        if (cfg_.debug_parse) {
            std::fprintf(stderr,
                "[parse] %s at offset %zu (0x%02X 0x%02X), "
                "resync at %zu, frame %zu\n",
                gap_what, ctx.cursor,
                static_cast<unsigned>(data[ctx.cursor]),
                static_cast<unsigned>(data[ctx.cursor + 1]),
                resync, ctx.stats.frames_parsed);
        }
        return 2;
    };


    while (ctx.cursor + 4 <= meta.audio_end_offset) {
++ctx.frame_index;
            // Skip nested ID3v2 anywhere in the stream,
            // not only at offset 0. Covers the common case where
            // the first ID3v2 was mis-sized (syncsafe vs BE) and
            // a real ID3v2 appears after a false-positive sync.
            if (ctx.cursor + kId3v2HeaderSize <= data.size()
                && std::memcmp(data.data() + ctx.cursor,
                               kId3v2Magic.data(), 3) == 0)
            {
                if (auto nested = try_read_id3v2(
                    data.subspan(ctx.cursor),
                    cfg_.max_id3v2_size);
                nested
                && ctx.cursor + nested->total_size() <= meta.audio_end_offset)
            {
                    if (cfg_.debug_parse) {
                        std::fprintf(stderr,
                            "[parse] skipping nested ID3v2 "
                            "at offset %zu (size %zu) "
                            "after %zu frames\n",
                            ctx.cursor, nested->total_size(),
                            ctx.stats.frames_parsed);
                    }
                    ctx.stats.bytes_skipped_id3v2 += nested->total_size();
ctx.cursor += nested->total_size();
// A nested ID3v2 marks a concatenation boundary: the next
// file's frames must not borrow the previous file's bytes.
ctx.reservoir_head = 0;
ctx.reservoir_size = 0;
continue;
                }
            }
        if (cfg_.max_frames != 0
            && ctx.stats.frames_parsed >= cfg_.max_frames) break;

        if (cfg_.cancel_flag
            && cfg_.cancel_flag->load(std::memory_order_relaxed))
        {
            return std::unexpected(ParseError::Cancelled);
        }

        if (data[ctx.cursor] != 0xFF
            || (data[ctx.cursor + 1] & 0xE0u) != 0xE0u)
        {
            const int act = handle_bad_frame("trailing padding", "mid-stream gap");
            if (act == 1) break;
            if (act == 0) continue;
            return std::unexpected(ParseError::InvalidHeader);
        }

        auto hdr_rc = FrameHeader::from_bytes(
            std::span<const u8, 4>{ data.data() + ctx.cursor, 4 });
        if (!hdr_rc.has_value()) {
            const int act = handle_bad_frame("trailing garbage", "bad header");
            if (act == 1) break;
            if (act == 0) continue;
            return std::unexpected(map_header_error(hdr_rc.error()));
        }

            const FrameHeader& h = *hdr_rc;

        if (h.version != ctx.version
            || h.sample_rate_hz() != ctx.sample_rate_hz)
        {
            if (!cfg_.tolerate_bad_frames) {
                return std::unexpected(ParseError::InconsistentStream);
            }
            ctx.stats.frames_skipped++;
            ctx.stats.bytes_skipped_bad += h.frame_bytes();
            append_skipped_frame_main_data(ctx, data, h);
            ctx.cursor += h.frame_bytes();
            continue;
        }

        if (h.mode != ctx.channel_mode) {
            const bool pm = (ctx.channel_mode == ChannelMode::Mono);
            const bool cm = (h.mode == ChannelMode::Mono);
            if (pm != cm) {
                if (!cfg_.tolerate_bad_frames) {
                    return std::unexpected(ParseError::InconsistentStream);
                }
                ctx.stats.frames_skipped++;
                // The reference mode must NOT follow a SKIPPED frame: adopting a corrupt
                // Mono header would make every following valid Stereo frame mismatch
                // again, skipping alternate frames to end of file.
                ctx.stats.bytes_skipped_bad += h.frame_bytes();
                append_skipped_frame_main_data(ctx, data, h);
                ctx.cursor += h.frame_bytes();
                continue;
            }
            mode_pending = true;   // committed after decode_frame succeeds
        }

        if (ctx.cursor + h.frame_bytes() > meta.audio_end_offset) break;

        auto frame_rc = decode_frame(ctx, data, h, cfg_);
        if (!frame_rc.has_value()) {
            if (cfg_.tolerate_bad_frames) {
                if (ctx.stats.first_error == ParseError::Ok) {
                ctx.stats.first_error = frame_rc.error();
                ctx.stats.first_error_frame =
                    ctx.stats.frames_parsed;
                }
ctx.stats.frames_skipped++;
                ctx.stats.bytes_skipped_bad += h.frame_bytes();
                append_skipped_frame_main_data(ctx, data, h);
                ctx.cursor += h.frame_bytes();
                continue;
            }
            return std::unexpected(frame_rc.error());
        }

        DecodedFrame df = std::move(*frame_rc);
        if (mode_pending) {
            ctx.channel_mode = h.mode;
            ctx.stats.channel_mode = h.mode;
            mode_pending = false;
        }

        if (!seen_audio_frame && total_main_data_bits(df) == 0) {  // metadata probe: zero-payload frames only
                const std::span<const u8> first_md{ctx.main_data_scratch};

            if (cfg_.parse_xing) {
                if (auto xing = parse_xing_header_full(first_md, cfg_.parse_lame)) {
                        XingHeader xh{};
                        xh = *xing;
                        meta.xing = xh;
                        if (xing->lame.has_value()) meta.lame_tag = *xing->lame;
                    ctx.stats.has_xing = true;
                    ctx.stats.metadata_frames++;
                    rollback_reservoir_for_metadata(ctx, h);
                    ctx.cursor += h.frame_bytes();
                    continue;
                }
            }
            if (cfg_.parse_vbri) {
                if (auto vbri = parse_vbri_header(first_md)) {
                    meta.vbri = *vbri;
                    ctx.stats.has_vbri = true;
                    ctx.stats.metadata_frames++;
                    rollback_reservoir_for_metadata(ctx, h);
                    ctx.cursor += h.frame_bytes();
                    continue;
                }
            }
        }

        const u32 kbps = h.bitrate_kbps();
        ctx.stats.min_bitrate_kbps = std::min(ctx.stats.min_bitrate_kbps, kbps);
        ctx.stats.max_bitrate_kbps = std::max(ctx.stats.max_bitrate_kbps, kbps);

        if (!seen_audio_frame) {
            first_idx        = h.bitrate_idx;
            seen_audio_frame = true;
        } else if (h.bitrate_idx != first_idx) {
            seen_non_matching = true;
        }

        try { chunk.push_back(std::move(df)); }
        catch (...) { return std::unexpected(ParseError::OutputTooLarge); }

        ctx.stats.frames_parsed++;
        ctx.stats.bytes_consumed += h.frame_bytes();
        ctx.cursor += h.frame_bytes();

        if (chunk.size() >= chunk_frames) {
            if (!flush_chunk(false)) {
                return std::unexpected(ParseError::Cancelled);
            }
        }
    }

    if (!flush_chunk(true)) {
        return std::unexpected(ParseError::Cancelled);
    }

    ctx.stats.is_cbr = !seen_non_matching;
    if (ctx.stats.min_bitrate_kbps == std::numeric_limits<u32>::max()) {
        ctx.stats.min_bitrate_kbps = 0;
    }

    const auto t_end = std::chrono::steady_clock::now();
    ctx.stats.parse_time =
        std::chrono::duration_cast<std::chrono::microseconds>(t_end - t_start);

    meta.total_frames = ctx.stats.frames_parsed;
    meta.stats = ctx.stats;
    meta.arena = std::move(ctx.arena);
    return meta;
}

std::expected<ParsedStream, ParseError>
Mp3Parser::parse(ByteView data) noexcept
{
    ParsedStream stream;
    auto meta_rc = parse_chunked(
        data, std::numeric_limits<usize>::max(),
        [&stream](std::vector<DecodedFrame>&& frames,
                  bool, const ParseStats&) -> bool {
            try {
                stream.frames.insert(
                    stream.frames.end(),
                    std::make_move_iterator(frames.begin()),
                    std::make_move_iterator(frames.end()));
            } catch (...) { return false; }
            return true;
        });
    if (!meta_rc.has_value()) {
        return std::unexpected(meta_rc.error());
    }
    stream.id3v2   = std::move(meta_rc->id3v2);
    stream.xing    = std::move(meta_rc->xing);
    stream.vbri    = std::move(meta_rc->vbri);
    stream.lame_tag = std::move(meta_rc->lame_tag);
    stream.ape     = std::move(meta_rc->ape);
    stream.lyrics  = std::move(meta_rc->lyrics);
    stream.has_id3v1            = meta_rc->has_id3v1;
    stream.trailing_tags_offset = meta_rc->trailing_tags_offset;
    stream.audio_start_offset   = meta_rc->audio_start_offset;
    stream.audio_end_offset     = meta_rc->audio_end_offset;
    stream.arena                = std::move(meta_rc->arena);
    stream.stats                = meta_rc->stats;
    return stream;
}

bool
looks_like_mp3(ByteView data) noexcept
{
    // Delegates to find_next_sync() — single source of truth for
    // sync-word scanning (identical false-positive filtering: full
    // header validation at each 0xFFE candidate).
    const usize limit = std::min<usize>(data.size(), 4096);
    return find_next_sync(data.first(limit), 0) < limit;
}

std::optional<Id3v2Tag>
read_id3v2_header(ByteView data) noexcept
{
    return try_read_id3v2(data, kMaxId3v2Size);
}

bool
has_id3v1_trailer(ByteView data) noexcept
{
    if (data.size() < kId3v1TagSize) return false;
    const u8* tail = data.data() + data.size() - kId3v1TagSize;
    return std::memcmp(tail, kId3v1Magic.data(), 3) == 0;
}

std::optional<XingHeaderFull>
parse_xing_header_full(std::span<const u8> raw_main_data,
bool parse_lame) noexcept
{
    if (raw_main_data.size() < kXingHeaderMinSize) {
        return std::nullopt;
    }

    auto full = mp3packer::core::read_xing_header_from_bits(
        std::span<const u8>{raw_main_data.data(), raw_main_data.size()},
        parse_lame);
    if (!full.has_value()) {
        return std::nullopt;
    }

    return *full;
}

std::optional<XingHeader>
parse_xing_header(std::span<const u8> raw_main_data,
bool parse_lame) noexcept
{
auto full = parse_xing_header_full(raw_main_data, parse_lame);
if (!full.has_value()) return std::nullopt;
XingHeader xh{};
xh = *full;
return xh;
}
std::optional<VbriHeader>
parse_vbri_header(std::span<const u8> raw_main_data) noexcept
{
    // VBRI lives at kVbriMainDataOffset (32) bytes into main data.
    constexpr usize kVbriOffset = mp3packer::core::kVbriMainDataOffset;
    if (raw_main_data.size() < kVbriOffset + kVbriHeaderMinSize) {
        return std::nullopt;
    }

    auto full = mp3packer::core::read_vbri_header(
        ByteView{raw_main_data.data(), raw_main_data.size()},
        kVbriOffset);
    if (!full.has_value()) {
        return std::nullopt;
    }

    // Copy the scalar base fields in one slice-assign.
    VbriHeader vh{};
    static_cast<VbriInfo&>(vh) = *full;
    vh.body_offset = full->source_offset;
    try {
        vh.raw_body = full->raw_body;
    } catch (...) {
        vh.raw_body.clear();
    }
    return vh;
}

// ============================================================================
//  Compile-time sanity checks
// ============================================================================

static_assert(kReservoirCapacity >= kMaxMainDataBegin + kMaxFrameBytes,
"Reservoir must hold 511 borrowed bytes plus one full frame of main data");
static_assert(kMaxPart2_3Length == 0xFFFu,
"part2_3_length is a 12-bit side-info field");

static_assert(kNumSfbShort * kNumShortWindows == kNumSfbShortTotal,
    "Short-block scalefactor count must be 13 × 3 = 39");

static_assert(kSlenGroupMpeg1Short.size() == kNumSfbShortTotal,
    "slen grouping table must cover all 39 short-block scalefactors");

// Sanity: kSlenGroupMpeg1Short uses window-major ISO layout.
constexpr bool test_slen_group_layout() {
    return kSlenGroupMpeg1Short[0]  == 1   // w0 sfb0
        && kSlenGroupMpeg1Short[5]  == 1   // w0 sfb5
        && kSlenGroupMpeg1Short[6]  == 2   // w0 sfb6
        && kSlenGroupMpeg1Short[10] == 2   // w0 sfb10
        && kSlenGroupMpeg1Short[11] == 3   // w0 sfb11
        && kSlenGroupMpeg1Short[12] == 4   // w0 sfb12
        && kSlenGroupMpeg1Short[13] == 1   // w1 sfb0
        && kSlenGroupMpeg1Short[25] == 4   // w1 sfb12
        && kSlenGroupMpeg1Short[26] == 1   // w2 sfb0
        && kSlenGroupMpeg1Short[38] == 4;  // w2 sfb12
}
static_assert(test_slen_group_layout(),
    "kSlenGroupMpeg1Short must use ISO window-major order");

// Sanity: kSlenTableMpeg1Short matches ISO 11172-3 Table B.6.
// Only slen1 / slen2 matter for long blocks; short blocks also
// use slen3 / slen4 (positions 11 / 12 of each window).
constexpr bool test_slen_table_short() {
    // Independent ISO Table B.6 reference for the LONG table (single source);
    // SHORT is derived from it, so one table of data covers both.
    constexpr u8 s1[16] = {0,0,0,0,3,1,1,1,2,2,2,3,3,3,4,4};
    constexpr u8 s2[16] = {0,1,2,3,0,1,2,3,1,2,3,1,2,3,2,3};
    for (std::size_t i = 0; i < 16; ++i) {
        if (kSlenTableMpeg1Long[i].first  != s1[i]) return false;
        if (kSlenTableMpeg1Long[i].second != s2[i]) return false;
        if (kSlenTableMpeg1Short[i].s1 != s1[i]) return false;
        if (kSlenTableMpeg1Short[i].s2 != s2[i]) return false;
        if (kSlenTableMpeg1Short[i].s3 != 0) return false;
        if (kSlenTableMpeg1Short[i].s4 != 0) return false;
    }
    return true;
}
static_assert(test_slen_table_short(),
    "kSlenTableMpeg1Short must match ISO 11172-3 Table B.6");


} // mp3packer::core

// Restore the diagnostic state pushed at the top of this TU.
MP3PACKER_WARN_CONVERSION_POP