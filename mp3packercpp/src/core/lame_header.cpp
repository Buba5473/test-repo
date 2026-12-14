// ============================================================================
//  mp3packercpp — XING / Info / VBRI / LAME header implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the readers and writers declared in
//  `lame_header.hpp`.
//
//  Structure
//  ---------
//    1. Anonymous-namespace helpers:
//         - flag/field packing helpers
//         - magic detection
//         - IEEE 754 float BE read/write
//
//    2. Seek TOC:
//         - build_xing_toc()
//         - interpolate_toc_offset()
//
//    3. XING / Info readers:
//         - read_xing_header()
//         - read_xing_header_from_bits()
//
//    4. VBRI reader:
//         - read_vbri_header()
//
//    5. XING / Info writers:
//         - write_xing_header()
//         - write_xing_header_for_stream()
//
//    6. LAME tag writers:
//         - write_lame_tag()
//         - make_lame_tag()
//
//    7. VBRI writer:
//         - write_vbri_header()
//
//    8. Frame integration:
//         - write_xing_into_first_frame()
//         - xing_reserve_size()
//
//    9. Utilities:
//         - is_xing_at() / is_vbri_at() / is_lame_at()
//         - validate_xing_size()
//
//  License: MIT
// ============================================================================

#include "core/lame_header.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <format>

namespace mp3packer::core {

// ============================================================================
//  Anonymous namespace: internal helpers
// ============================================================================

namespace {

// ---------------------------------------------------------------------------
//  Magic detection
// ---------------------------------------------------------------------------

[[nodiscard]] inline bool
starts_with_magic(ByteView data, usize offset, u32 magic) noexcept
{
    const auto w = read_be32_at(data, offset);
        return w.has_value() && *w == magic;
}

// ---------------------------------------------------------------------------
//  Flag packing
// ---------------------------------------------------------------------------

// Flag-word packing lives in XingInfo::to_flags()/from_flags()
// (core/vbr_magic.hpp); call sites use them directly.

// ---------------------------------------------------------------------------
//  IEEE 754 float big-endian read/write
// ---------------------------------------------------------------------------
//
//  XING/LAME stores peak amplitude as a big-endian IEEE 754 binary32.
//  `std::bit_cast` is constexpr and compiles to a single `movd` on x86_64.
//

[[nodiscard]] constexpr f32
read_be_float(const u8* p) noexcept
{
    const u32 bits = read_be32(p);
    return std::bit_cast<f32>(bits);
}

constexpr void
write_be_float(u8* p, f32 v) noexcept
{
    const u32 bits = std::bit_cast<u32>(v);
    write_be32(p, bits);
}

// ---------------------------------------------------------------------------
//  LAME tag field packing
// ---------------------------------------------------------------------------

/// Pack byte 9 of the LAME tag: (vbr_method << 4) | (revision << 1) | 0.
[[nodiscard]] constexpr u8
pack_lame_info_byte(u8 revision, LameVbrMethod method) noexcept
{
    return static_cast<u8>(
          (static_cast<u8>(method) & 0x0Fu) << 4
        | (revision                & 0x07u) << 1
        | 0u);
}

/// Unpack byte 9: returns (revision, method).
[[nodiscard]] constexpr std::pair<u8, LameVbrMethod>
unpack_lame_info_byte(u8 byte) noexcept
{
    const u8 revision = static_cast<u8>((byte >> 1) & 0x07u);
    const u8 method   = static_cast<u8>((byte >> 4) & 0x0Fu);
    if (method > static_cast<u8>(LameVbrMethod::VbrMax)) {
        return { revision, LameVbrMethod::Unknown };
    }
    return { revision, static_cast<LameVbrMethod>(method) };
}

/// Pack byte 19: (encoding_flags << 4) | ath_type.
[[nodiscard]] constexpr u8
pack_encoding_flags(u8 flags, u8 ath) noexcept
{
    return static_cast<u8>(((flags & 0x0Fu) << 4) | (ath & 0x0Fu));
}

/// Pack bytes 21..23: 12-bit encoder delay + 12-bit padding.
[[nodiscard]] constexpr u32
pack_delay_padding(u16 delay, u16 padding) noexcept
{
    // Приводим сами аргументы (u16 → u32), а не результат маски:
    // маска `& 0x0FFF` уже даёт беззнаковое значение нужной ширины,
    // и приведение результата было useless-cast для GCC.
    const u32 d = static_cast<u32>(delay)   & 0x0FFFu;
    const u32 p = static_cast<u32>(padding) & 0x0FFFu;
    return (d << 12) | p;
}

/// Unpack bytes 21..23 into (delay, padding).
[[nodiscard]] constexpr std::pair<u16, u16>
unpack_delay_padding(u32 packed) noexcept
{
    return {
        static_cast<u16>((packed >> 12) & 0x0FFFu),
        static_cast<u16>( packed        & 0x0FFFu)
    };
}

// ---------------------------------------------------------------------------
//  Encoder string handling
// ---------------------------------------------------------------------------

/// Fill a 9-byte encoder field with `name`, NUL-padded, truncated if needed.
inline void
set_encoder_field(std::array<char, 9>& field,
                  std::string_view      name) noexcept
{
    field.fill('\0');
    const usize n = std::min<usize>(name.size(), field.size());
    std::memcpy(field.data(), name.data(), n);
}

} // anonymous namespace

// ============================================================================
//  Seek TOC: build
// ============================================================================
//
//  Algorithm
//  ---------
//  The XING TOC gives, for each of 100 equally-spaced positions in the
//  stream (by duration), the *relative* byte offset at that position,
//  scaled to [0, 255] where 255 corresponds to "the whole stream".
//
//  Steps:
//    1. Determine the total duration `T` and total size `B`.
//    2. For each i ∈ [0, 100), target_time = i * T / 100.
//    3. Find the first SeekPoint whose timestamp >= target_time.
//    4. Compute ratio = point.byte_offset / B.
//    5. toc[i] = min(255, floor(ratio * 256)).
//

std::expected<std::array<u8, kSeekTocSize>, LameHeaderError>
build_xing_toc(const SeekTableInput& input) noexcept
{
    if (input.points.empty() || input.frame_count == 0 || input.byte_count == 0) {
        // Return an all-zero TOC — valid, but decoders will ignore seeking.
        return std::array<u8, kSeekTocSize>{};
    }

    std::array<u8, kSeekTocSize> toc{};

    // Prefer sample-domain precision when the caller supplied it:
// timestamp_ms quantises to 1 ms (~44 samples @ 44.1 kHz), which
// coarsens the TOC on short streams. SeekPoint::sample_offset,
// SeekTableInput::sample_rate_hz and ::samples_per_frame carry
// the exact position; fall back to milliseconds otherwise.
const bool use_samples =
input.sample_rate_hz != 0 && input.samples_per_frame != 0
&& input.points.back().sample_offset != 0;
const u64 total_samples = use_samples
? input.points.back().sample_offset : 0;
const u32 total_time_ms = input.points.back().timestamp_ms;
const u64 total_bytes   = input.byte_count;
if (total_bytes == 0 || (!use_samples && total_time_ms == 0)) {
return toc;
}

    // ---- For each of the 100 segments, find the offset --------------------
    usize cursor = 0;
    const usize n = input.points.size();

    for (usize i = 0; i < kSeekTocSize; ++i) {
        // Target timestamp for this segment.
        const u64 target = use_samples
? (static_cast<u64>(i) * total_samples)
  / static_cast<u64>(kSeekTocSize)
: (static_cast<u64>(i) * static_cast<u64>(total_time_ms))
  / static_cast<u64>(kSeekTocSize);
// Advance the cursor until we reach the first point past the target.
while (cursor < n
&& (use_samples
? static_cast<u64>(input.points[cursor].sample_offset)
  < target
: static_cast<u64>(input.points[cursor].timestamp_ms)
  < target)) {
++cursor;
}

        const u64 byte_offset = (cursor < n)
            ? static_cast<u64>(input.points[cursor].byte_offset)
            : total_bytes;

        // Scale to [0, 255]: ratio = byte_offset / total_bytes; scale = ratio * 256.
        u64 scaled = (byte_offset * 256ull) / total_bytes;
        if (scaled > 255ull) scaled = 255ull;

        toc[i] = static_cast<u8>(scaled);
    }

    return toc;
}

// ============================================================================
//  Seek TOC: interpolation
// ============================================================================

std::expected<u64, LameHeaderError>
interpolate_toc_offset(std::span<const u8, kSeekTocSize> toc,
                       f64                            fraction,
                       u64                            total_bytes) noexcept
{
    if (total_bytes == 0) {
        return std::unexpected(LameHeaderError::InvalidTocSize);  // Descriptive error
    }
    // Endpoints are exact: 0.0 → byte 0, 1.0 → total_bytes.
    // Linear interpolation between toc[99] and \"one past toc[99]\"
    // would otherwise undershoot the stream end.
    if (fraction <= 0.0) return u64{0};
    if (fraction >= 1.0) return total_bytes;

    // Locate the fractional index.
    const f64 index_f = fraction * static_cast<f64>(kSeekTocSize);
    usize     index   = static_cast<usize>(index_f);
    if (index >= kSeekTocSize) index = kSeekTocSize - 1;

    // Sanity: if the whole TOC is zeros, we can't interpolate.
    if (std::all_of(toc.begin(), toc.end(),
                    [](u8 v) { return v == 0; }))
    {
        return std::unexpected(LameHeaderError::InvalidTocSize);  // Descriptive error
    }

    // Linear interpolation between adjacent TOC entries.
    const u8 a = toc[index];
    const u8 b = (index + 1 < kSeekTocSize) ? toc[index + 1] : toc[index];
    const f64 frac_within = index_f - static_cast<f64>(index);

    const f64 scaled = static_cast<f64>(a)
                     + (static_cast<f64>(b) - static_cast<f64>(a)) * frac_within;

    const u64 byte_offset =
        static_cast<u64>((scaled * static_cast<f64>(total_bytes)) / 256.0);

    return std::min<u64>(byte_offset, total_bytes);
}

// ============================================================================
//  XING / Info reader
// ============================================================================

std::expected<XingHeaderFull, LameHeaderError>
read_xing_header(ByteView data, usize offset, bool parse_lame) noexcept
{
    if (offset + kXingHeaderMinSize > data.size()) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }

    const u32 magic = read_be32(data.data() + offset);
    if (magic != kXingMagic && magic != kInfoMagic) {
        return std::unexpected(LameHeaderError::InvalidMagic);  // Descriptive error
    }

    XingHeaderFull h{};
    h.is_info       = (magic == kInfoMagic);
    h.source_offset = offset;

    usize cursor = offset + 4;
    const u32 flags = read_be32(data.data() + cursor);
    cursor += 4;
    // Reject unknown flags (only bits 0..3 are defined;
    // mirrors validate_xing_size()). Silently accepting
    // unknown bits would shift the TOC / LAME-tag offsets.
    if (flags & ~0x0Fu) {
        return std::unexpected(LameHeaderError::InvalidFlags);
    }
    h.from_flags(flags);

    // ---- Optional fields, in order ---------------------------------------
    if (h.has_frames) {
        if (cursor + 4 > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedXing);  // Descriptive error
        }
        h.frame_count = read_be32(data.data() + cursor);
        cursor += 4;
    }
    if (h.has_bytes) {
        if (cursor + 4 > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedXing);  // Descriptive error
        }
        h.byte_count = read_be32(data.data() + cursor);
        cursor += 4;
    }
    if (h.has_toc) {
        if (cursor + kSeekTocSize > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedXing);  // Descriptive error
        }
        std::memcpy(h.toc.data(), data.data() + cursor, kSeekTocSize);
        cursor += kSeekTocSize;
    }
    if (h.has_quality) {
        if (cursor + 4 > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedXing);
        }
        // 32-bit big-endian field; only the low byte is meaningful
        // (0..100), but all four bytes must be consumed.
        h.quality = static_cast<u8>(
            read_be32(data.data() + cursor) & 0xFFu);
        cursor += 4;
    }

    // ---- Optional LAME tag ------------------------------------------------
    if (parse_lame
        && cursor + 4 <= data.size()
        && read_be32(data.data() + cursor) == kLameMagic)
    {
        if (cursor + kLameTagSize > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedLame);  // Descriptive error
        }
        LameTag lt{};

        std::memcpy(lt.encoder.data(), data.data() + cursor, 9);
        const u8 info_byte = data[cursor + 9];
        auto [rev, method] = unpack_lame_info_byte(info_byte);
        lt.info_tag_revision = rev;
        lt.vbr_method        = method;
        lt.lowpass_100hz     = data[cursor + 10];
        lt.peak_amplitude    = read_be_float(data.data() + cursor + 11);
        lt.radio_replaygain  = static_cast<i16>(read_be16(data.data() + cursor + 15));
        lt.audiophile_replaygain = static_cast<i16>(read_be16(data.data() + cursor + 17));

        const u8 enc_flags_byte = data[cursor + 19];
        lt.encoding_flags = static_cast<u8>((enc_flags_byte >> 4) & 0x0Fu);
        lt.ath_type       = static_cast<u8>( enc_flags_byte       & 0x0Fu);
        lt.abr_bitrate    = data[cursor + 20];

        const u32 packed_dp = read_be24(data.data() + cursor + 21);
        auto [delay, padding] = unpack_delay_padding(packed_dp);
        lt.encoder_delay   = delay;
        lt.encoder_padding = padding;

        lt.misc            = data[cursor + 24];
        lt.mp3gain         = data[cursor + 25];
        lt.preset_surround = read_be16(data.data() + cursor + 26);
        lt.music_length    = read_be32(data.data() + cursor + 28);
        lt.music_crc       = read_be16(data.data() + cursor + 32);
        lt.tag_crc         = read_be16(data.data() + cursor + 34);

        h.lame = lt;
    }

    return h;
}

// ---------------------------------------------------------------------------
//  XING reader from raw scalefactor bits
// ---------------------------------------------------------------------------
//
//  `parse.cpp` stores scalefactor bits as raw bytes. Since the XING header
//  (if present) sits at the very beginning of the first frame's main data,
//  those bytes ARE the XING header. This function simply forwards to the
//  main reader.
//

std::expected<XingHeaderFull, LameHeaderError>
read_xing_header_from_bits(std::span<const u8> raw_main_data,
                           bool parse_lame) noexcept
{
    return read_xing_header(ByteView{raw_main_data}, 0, parse_lame);
}

// ============================================================================
//  VBRI reader
// ============================================================================

std::expected<VbriHeaderFull, LameHeaderError>
read_vbri_header(ByteView data, usize offset) noexcept
{
    if (offset + kVbriHeaderMinSize > data.size()) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }
    if (read_be32(data.data() + offset) != kVbriMagic) {
        return std::unexpected(LameHeaderError::InvalidMagic);  // Descriptive error
    }

    VbriHeaderFull h{};
    h.source_offset = offset;

    h.version              = read_be16(data.data() + offset +  4);
    h.delay                = read_be16(data.data() + offset +  6);
    h.quality              = read_be16(data.data() + offset +  8);
    h.byte_count           = read_be32(data.data() + offset + 10);
    h.frame_count          = read_be32(data.data() + offset + 14);
    h.toc_entries          = read_be16(data.data() + offset + 18);
    h.toc_scale            = read_be16(data.data() + offset + 20);
    h.toc_entry_size       = read_be16(data.data() + offset + 22);
    h.toc_frames_per_entry = read_be16(data.data() + offset + 24);

    // ---- Optional TOC -----------------------------------------------------
    const usize toc_bytes = static_cast<usize>(h.toc_entries)
                          * static_cast<usize>(h.toc_entry_size);
    if (toc_bytes > 0) {
        if (offset + kVbriHeaderMinSize + toc_bytes > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedVbri);  // Descriptive error
        }
        try {
            h.toc.assign(data.data() + offset + kVbriHeaderMinSize,
                         data.data() + offset + kVbriHeaderMinSize + toc_bytes);
        } catch (...) {
            return std::unexpected(LameHeaderError::OutputOverflow);  // Descriptive error
        }
    }

    // Preserve the raw VBRI body (header + TOC) so the optimizer
    // can re-emit it verbatim when XingWriterConfig::preserve_vbri_
    // body is enabled. OOM here is non-fatal: the caller can fall
    // back to a from-scratch rebuild.
    {
        const usize body_size = kVbriHeaderMinSize + toc_bytes;
        try {
            h.raw_body.assign(data.data() + offset,
                             data.data() + offset + body_size);
        } catch (...) {
            h.raw_body.clear();
        }
    }

    return h;
}

// ============================================================================
//  LAME tag writer
// ============================================================================

std::expected<usize, LameHeaderError>
write_lame_tag(MutableByteView out, usize offset, const LameTag& tag) noexcept
{
    if (offset + kLameTagSize > out.size()) {
        return std::unexpected(LameHeaderError::OutputOverflow);  // Descriptive error
    }

    u8* p = out.data() + offset;

    // Bytes 0..8: encoder string.
    std::memcpy(p, tag.encoder.data(), 9);

    // Byte 9: info tag revision + VBR method.
    p[9] = pack_lame_info_byte(tag.info_tag_revision, tag.vbr_method);

    // Byte 10: lowpass.
    p[10] = tag.lowpass_100hz;

    // Bytes 11..14: peak amplitude.
    write_be_float(p + 11, tag.peak_amplitude);

    // Bytes 15..16: radio replay gain.
    write_be16(p + 15, static_cast<u16>(tag.radio_replaygain));

    // Bytes 17..18: audiophile replay gain.
    write_be16(p + 17, static_cast<u16>(tag.audiophile_replaygain));

    // Byte 19: encoding flags + ATH type.
    p[19] = pack_encoding_flags(tag.encoding_flags, tag.ath_type);

    // Byte 20: ABR bitrate.
    p[20] = tag.abr_bitrate;

    // Bytes 21..23: encoder delay + padding.
    const u32 packed_dp = pack_delay_padding(tag.encoder_delay,
                                              tag.encoder_padding);
    write_be24(p + 21, packed_dp);

    // Byte 24: misc.
    p[24] = tag.misc;

    // Byte 25: mp3gain.
    p[25] = tag.mp3gain;

    // Bytes 26..27: preset/surround.
    write_be16(p + 26, tag.preset_surround);

    // Bytes 28..31: music length.
    write_be32(p + 28, tag.music_length);

    // Bytes 32..33: music CRC.
    write_be16(p + 32, tag.music_crc);

    // Bytes 34..35: tag CRC.
    write_be16(p + 34, tag.tag_crc);

    return kLameTagSize;
}

// ---------------------------------------------------------------------------
//  make_lame_tag
// ---------------------------------------------------------------------------

LameTag
make_lame_tag(const XingWriterConfig& cfg,
              u32                     frame_count,
              u32                     byte_count,
              u32                     abr_bitrate_kbps) noexcept
{
    LameTag tag{};

    // Encoder string.
    //
    // Priority:
    //   1. Explicit non-default cfg.encoder_name (custom identifier).
    //   2. "LAME<maj>.<min>" synthesized from cfg.lame_major_version /
    //      cfg.lame_minor_version when encoder_name is the default.
    //
    // The default encoder_name is "mp3packr"; treating it as
    // "not customized" lets a caller that only tweaks the version
    // fields get the expected on-disk identifier without having to
    // also override encoder_name.
    if (cfg.encoder_name != "mp3packr") {
        set_encoder_field(tag.encoder, cfg.encoder_name);
    } else {
        // Build "LAME<major>.<minor:03>" without heap allocation:
        // `make_lame_tag()` is `noexcept` and `std::format` may
        // throw `std::bad_alloc`, which would terminate the process.
        char synthesized[16] = {};
        std::size_t pos = 0;
        auto push = [&](char c) { synthesized[pos++] = c; };
        push('L'); push('A'); push('M'); push('E');
        const unsigned major = cfg.lame_major_version;
        if (major >= 100u) push(static_cast<char>('0' + (major / 100u) % 10u));
        if (major >= 10u)  push(static_cast<char>('0' + (major / 10u)  % 10u));
        push(static_cast<char>('0' + major % 10u));
        push('.');
        const unsigned minor = cfg.lame_minor_version;
        push(static_cast<char>('0' + (minor / 100u) % 10u));
        push(static_cast<char>('0' + (minor / 10u)  % 10u));
        push(static_cast<char>('0' + minor % 10u));
        set_encoder_field(tag.encoder,
                          std::string_view{synthesized, pos});
    }

    // Revision and VBR method.
    tag.info_tag_revision = 0;
    tag.vbr_method        = cfg.vbr_method;

    // Lowpass.
    tag.lowpass_100hz = cfg.lowpass_100hz;

    // Peak amplitude: not computed by default. LAME uses 0.0 for
    // "not available" — we follow that convention.
    tag.peak_amplitude = 0.0f;

    // ReplayGain: not computed by default (0 = not set).
    tag.radio_replaygain      = 0;
    tag.audiophile_replaygain = 0;

    // Encoding flags + ATH type: defaults.
    tag.encoding_flags = 0;
    tag.ath_type       = 4;   // LAME's default ATH type

    // ABR bitrate: only meaningful when `vbr_method == Abr`.
    // Callers supply the actual output average via abr_bitrate_kbps.
    if (tag.vbr_method == LameVbrMethod::Abr) {
        const u32 effective = (abr_bitrate_kbps != 0)
            ? abr_bitrate_kbps
            : 128u;
        tag.abr_bitrate = static_cast<u8>(
            std::min<u32>(effective,
                          std::numeric_limits<u8>::max()));
    } else {
        tag.abr_bitrate = 0;
    }

    // Encoder delay + padding from config.
    tag.encoder_delay   = cfg.encoder_delay;
    tag.encoder_padding = cfg.encoder_padding;

    // Misc/mp3gain/preset: default zeros.
    tag.misc            = 0;
    tag.mp3gain         = 0;
    tag.preset_surround = 0;

    // Music length: canonical LAME semantics = audio bytes only.
    // When byte_count is 0 but frame_count is known (e.g. building
    // the tag before the stream is packed), fall back to an estimate
    // using the average MPEG-1 stereo frame size (417 bytes).
    if (byte_count != 0) {
        tag.music_length = byte_count;
    } else if (frame_count != 0) {
        tag.music_length = frame_count * 417u;
    } else {
        tag.music_length = 0;
    }

    // Music CRC: not computed (requires a pass over all frames —
    // the caller has the frame stream, this function does not).
    tag.music_crc = 0;

    // Tag CRC: computed by finalize_lame_tag() over the serialized
    // 36-byte tag with the tag_crc field zeroed. Same helper is
    // used by the optimizer when it fills MusicCRC after
    // make_lame_tag() returns.
    finalize_lame_tag(tag);

    return tag;
}

// ============================================================================
//  XING / Info writer
// ============================================================================

std::expected<usize, LameHeaderError>
write_xing_header(MutableByteView         out,
                  usize                   offset,
                  const XingHeaderFull&   header,
                  const XingWriterConfig& cfg) noexcept
{
    const usize total = header.serialized_size();
    if (offset + total > out.size()) {
        return std::unexpected(LameHeaderError::OutputOverflow);  // Descriptive error
    }

    u8* p = out.data() + offset;
    usize cursor = 0;

    // ---- Magic ------------------------------------------------------------
    const u32 magic = header.is_info ? kInfoMagic : kXingMagic;
    write_be32(p + cursor, magic);
    cursor += 4;

    // ---- Flags ------------------------------------------------------------
    const u32 flags = header.to_flags();
    write_be32(p + cursor, flags);
    cursor += 4;

    // ---- frame_count ------------------------------------------------------
    if (header.has_frames) {
        write_be32(p + cursor, header.frame_count);
        cursor += 4;
    }

    // ---- byte_count -------------------------------------------------------
    if (header.has_bytes) {
        write_be32(p + cursor, header.byte_count);
        cursor += 4;
    }

    // ---- TOC --------------------------------------------------------------
    if (header.has_toc) {
        std::memcpy(p + cursor, header.toc.data(), kSeekTocSize);
        cursor += kSeekTocSize;
    }

    // ---- quality ----------------------------------------------------------
    if (header.has_quality) {
        write_be32(p + cursor, static_cast<u32>(header.quality));
        cursor += 4;
    }

    // ---- LAME tag ---------------------------------------------------------
    if (cfg.write_lame_tag && header.lame.has_value()) {
        auto rc = write_lame_tag(out, offset + cursor, *header.lame);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        cursor += *rc;
    }

    return cursor;
}

// ---------------------------------------------------------------------------
//  write_xing_header_for_stream
// ---------------------------------------------------------------------------
//
//  High-level convenience wrapper: assembles a `XingHeaderFull` from raw
//  parameters and writes it.
//

std::expected<usize, LameHeaderError>
write_xing_header_for_stream(MutableByteView                    out,
                             usize                              offset,
                             bool                               is_cbr,
                             u32                                frame_count,
                             u32                                byte_count,
                             std::span<const u8, kSeekTocSize>  toc,
                             const XingWriterConfig&            cfg) noexcept
{
    // No audio buffer available: delegate to the MusicCRC-aware overload
    // with an empty view (MusicCRC stays 0). Keeps header assembly in one
    // place instead of two near-identical copies.
    return write_xing_header_for_stream(
        out, offset, is_cbr, frame_count, byte_count, toc,
        ByteView{}, cfg);
}

// ============================================================================
//  MusicCRC-aware overload of write_xing_header_for_stream
// ============================================================================
//
//  Same as the simpler wrapper above, but computes the LAME tag's
//  MusicCRC from the trailing audio bytes and finalises the tag CRC.
//  Callers that hold the full audio stream get a fully-formed XING
//  frame without touching LameTag private finalisation.
std::expected<usize, LameHeaderError>
write_xing_header_for_stream(
    MutableByteView                   out,
    usize                             offset,
    bool                              is_cbr,
    u32                               frame_count,
    u32                               byte_count,
    std::span<const u8, kSeekTocSize> toc,
    ByteView                          audio_for_music_crc,
    const XingWriterConfig&           cfg) noexcept
{
    XingHeaderFull h{};
    h.is_info       = is_cbr;
    h.has_frames    = cfg.include_frame_count;
    h.has_bytes     = cfg.include_byte_count;
    h.has_toc       = cfg.include_toc;
    h.has_quality   = cfg.include_quality;
    h.frame_count   = frame_count;
    h.byte_count    = byte_count;
    h.quality       = cfg.quality;

    if (h.has_toc) {
        std::memcpy(h.toc.data(), toc.data(), kSeekTocSize);
    }

    if (cfg.write_lame_tag) {
        h.lame = make_lame_tag(cfg, frame_count, byte_count);
        if (!audio_for_music_crc.empty()) {
            h.lame->music_crc = compute_music_crc(audio_for_music_crc);
            finalize_lame_tag(*h.lame);
        }
    }

    return write_xing_header(out, offset, h, cfg);
}


// ============================================================================
//  VBRI writer
// ============================================================================

std::expected<usize, LameHeaderError>
write_vbri_header(MutableByteView        out,
                  usize                  offset,
                  const VbriHeaderFull&  header) noexcept
{
    const usize total = header.serialized_size();
    if (offset + total > out.size()) {
        return std::unexpected(LameHeaderError::OutputOverflow);  // Descriptive error
    }

    u8* p = out.data() + offset;

    write_be32(p +  0, kVbriMagic);
    write_be16(p +  4, header.version);
    write_be16(p +  6, header.delay);
    write_be16(p +  8, header.quality);
    write_be32(p + 10, header.byte_count);
    write_be32(p + 14, header.frame_count);
    write_be16(p + 18, header.toc_entries);
    write_be16(p + 20, header.toc_scale);
    write_be16(p + 22, header.toc_entry_size);
    write_be16(p + 24, header.toc_frames_per_entry);

    // TOC data.
    if (!header.toc.empty()) {
        std::memcpy(p + kVbriHeaderMinSize,
                    header.toc.data(),
                    header.toc.size());
    }

    return total;
}

// ============================================================================
//  Frame integration
// ============================================================================

usize
xing_reserve_size(const XingWriterConfig& cfg) noexcept
{
    switch (cfg.reserve_strategy) {
    case XingWriterConfig::ReserveStrategy::Exact:
        return cfg.estimate_serialized_size(
            cfg.include_toc && cfg.compute_toc,
            cfg.write_lame_tag);
    // FullFrame was removed; legacy callers passing the old value (1)
    // land in the default branch and get the safe upper bound.
    case XingWriterConfig::ReserveStrategy::MaxSize:
    default:
        return kXingHeaderMaxSize + kLameTagSize;
    }
}

// ---------------------------------------------------------------------------
//  write_xing_into_first_frame
// ---------------------------------------------------------------------------
//
//  Overwrites the main data region of a frame with the XING header bytes
//  and zero-fills the rest. This is used by the optimizer to embed a XING
//  header into a "silent" first frame.
//
//  The caller is responsible for ensuring:
//    * The frame is a valid MPEG frame with enough main data space for
//      the XING header (use `xing_reserve_size` to determine the minimum).
//    * The side info's part2_3_length values are consistent with the
//      XING size — typically all zeros for a header frame, since no
//      actual audio is encoded.
//

std::expected<void, LameHeaderError>
write_xing_into_first_frame(std::span<u8>           frame_bytes,
                            const FrameHeader&      header,
                            const XingHeaderFull&   xing,
                            const XingWriterConfig& cfg) noexcept
{
if (!mp3packer::core::detail::prepare_metadata_frame(
            frame_bytes, header)) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }

    // Offset начала main data. main_data_offset() — публичный
    // хелпер из frame_packer.hpp; раньше та же формула была
    // скопирована сюда и в write_xing_header().
    const usize main_offset = mp3packer::core::main_data_offset(header);

    if (main_offset >= frame_bytes.size()) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }

    // Side-info was already zeroed (including main_data_begin)
    // by detail::prepare_metadata_frame() above.

    // Serialize the XING header at the start of main data.
    auto rc = write_xing_header(frame_bytes, main_offset, xing, cfg);
    if (!rc.has_value()) {
        return std::unexpected(rc.error());
    }
    const usize written = *rc;

    // Zero-fill the rest of the frame (so the decoder sees padding bits
    // instead of leftover audio data).
    const usize zero_start = main_offset + written;
    if (zero_start < frame_bytes.size()) {
        const auto offset =
            static_cast<std::ptrdiff_t>(zero_start);
        std::fill(frame_bytes.begin() + offset,
                  frame_bytes.end(),
                  static_cast<u8>(0));
    }

    return {};
}

// ============================================================================
//  Utilities
// ============================================================================

bool is_xing_at(ByteView data, usize offset) noexcept
{
    return starts_with_magic(data, offset, kXingMagic)
        || starts_with_magic(data, offset, kInfoMagic);
}

bool is_vbri_at(ByteView data, usize offset) noexcept
{
    return starts_with_magic(data, offset, kVbriMagic);
}

bool is_lame_at(ByteView data, usize offset) noexcept
{
    return starts_with_magic(data, offset, kLameMagic);
}

// ---------------------------------------------------------------------------
//  validate_xing_size
// ---------------------------------------------------------------------------
//
//  Cross-checks the declared size of a XING header against its flags and
//  the surrounding buffer. Catches:
//    * Truncated TOC (declared but buffer ends early).
//    * Flags with unexpected bits set (reserved).
//    * Magic mismatch.
//

std::expected<void, LameHeaderError>
validate_xing_size(ByteView data, usize offset) noexcept
{
    if (offset + kXingHeaderMinSize > data.size()) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }

    const u32 magic = read_be32(data.data() + offset);
    if (magic != kXingMagic && magic != kInfoMagic) {
        return std::unexpected(LameHeaderError::InvalidMagic);  // Descriptive error
    }

    const u32 flags = read_be32(data.data() + offset + 4);

    // Reject unknown flags (only bits 0..3 are defined).
    if (flags & ~0x0Fu) {
        return std::unexpected(LameHeaderError::InvalidFlags);  // Descriptive error
    }

    usize required = 8;
    if (flags & kXingFlagFrames)  required += 4;
    if (flags & kXingFlagBytes)   required += 4;
    if (flags & kXingFlagToc)     required += kSeekTocSize;
    if (flags & kXingFlagQuality) required += 4;

    if (offset + required > data.size()) {
        return std::unexpected(LameHeaderError::TruncatedXing);  // Descriptive error
    }

    // Optional LAME tag.
    if (offset + required + 4 <= data.size()
        && read_be32(data.data() + offset + required) == kLameMagic)
    {
        if (offset + required + kLameTagSize > data.size()) {
            return std::unexpected(LameHeaderError::TruncatedLame);  // Descriptive error
        }
    }

    return {};
}

// ============================================================================
//  VBRI header builder (from stream stats)
// ============================================================================

VbriHeaderFull
make_vbri_header(u32                               frame_count,
                 u32                               byte_count,
                 std::span<const u8, kSeekTocSize> xing_toc,
                 u16                               delay_samples) noexcept
{
    VbriHeaderFull h{};
    h.version              = 1;
    h.delay                = delay_samples;
    h.quality              = 0;
    h.byte_count           = byte_count;
    h.frame_count          = frame_count;
    h.toc_entries          = static_cast<u16>(kSeekTocSize);
    h.toc_entry_size       = 2;
    h.toc_frames_per_entry = 1;

    // Pick `toc_scale` so that the largest absolute offset
    // (== byte_count) fits in a 16-bit entry. Without this, any
    // file larger than ~16.8 MiB produces truncated TOC entries,
    // silently making the VBRI seek table invalid.
    constexpr u32 kMaxEntry = 0xFFFFu;
    u32 scale = (byte_count + kMaxEntry - 1u) / kMaxEntry;
    if (scale == 0) scale = 1;
    if (scale > kMaxEntry) scale = kMaxEntry;
    h.toc_scale = static_cast<u16>(scale);

    // Convert the XING TOC (relative [0..255]) into absolute byte
    // offsets, then divide by `toc_scale` so the stored entry fits
    // in u16.
    try {
        h.toc.resize(kSeekTocSize * 2);
        for (usize i = 0; i < kSeekTocSize; ++i) {
            const u64 absolute =
                (static_cast<u64>(xing_toc[i]) * byte_count) / 256u;
            const u64 scaled  = absolute / h.toc_scale;
            write_be16(h.toc.data() + i * 2,
                       static_cast<u16>(scaled & 0xFFFFu));
        }
    } catch (...) {
        h.toc.clear();
    }
    return h;
}

// ============================================================================
//  VBRI write into first frame
// ============================================================================

std::expected<void, LameHeaderError>
write_vbri_into_first_frame(std::span<u8>         frame_bytes,
                            const FrameHeader&    header,
                            const VbriHeaderFull& vbri) noexcept
{
if (!mp3packer::core::detail::prepare_metadata_frame(
            frame_bytes, header)) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }

    // VBRI magic lives 32 bytes into main data (Fraunhofer convention).
    constexpr usize kVbriOff = mp3packer::core::kVbriMainDataOffset;
    const usize main_start  = mp3packer::core::main_data_offset(header);
    const usize main_offset = main_start + kVbriOff;

    if (main_offset >= frame_bytes.size()) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }

    // Zero the 32-byte gap between main-data start and the VBRI
    // magic (Fraunhofer convention leaves this region unused).
    // Without this, stale bytes from the caller's buffer leak
    // into the output stream — only works if the caller pre-zeroed
    // the frame, which is an undocumented precondition.
    std::fill(
        frame_bytes.begin() + static_cast<std::ptrdiff_t>(main_start),
        frame_bytes.begin() + static_cast<std::ptrdiff_t>(main_start + kVbriOff),
        u8{0});

    auto rc = write_vbri_header(frame_bytes, main_offset, vbri);
    if (!rc.has_value()) {
        return std::unexpected(rc.error());
    }
    const usize written = *rc;

    const usize zero_start = main_offset + written;
    if (zero_start < frame_bytes.size()) {
        const auto offset =
            static_cast<std::ptrdiff_t>(zero_start);
        std::fill(frame_bytes.begin() + offset,
                  frame_bytes.end(),
                  static_cast<u8>(0));
    }
    return {};
}

// ============================================================================
//  VBRI write into first frame (preserved body)
// ============================================================================
//
//  API extension: reuse a source VBRI body verbatim, patching only
//  byte_count (offset 10) and frame_count (offset 14). See
//  VbriHeaderFull::raw_body for the trade-offs (TOC may be stale).
//
std::expected<void, LameHeaderError>
write_vbri_into_first_frame_preserved(
    std::span<u8>         frame_bytes,
    const FrameHeader&    header,
    const VbriHeaderFull& vbri) noexcept
{
    if (vbri.raw_body.size() < kVbriHeaderMinSize) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }
if (!mp3packer::core::detail::prepare_metadata_frame(
            frame_bytes, header)) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }
    // Place VBRI body at main_off + kVbriMainDataOffset.
    constexpr usize kVbriOff = mp3packer::core::kVbriMainDataOffset;
    const usize main_start  = mp3packer::core::main_data_offset(header);
    const usize main_offset = main_start + kVbriOff;
    if (main_offset + vbri.raw_body.size() > frame_bytes.size()) {
        return std::unexpected(LameHeaderError::BufferTooSmall);  // Descriptive error
    }
    // Zero the 32-byte gap (see non-preserved variant).
    std::fill(
        frame_bytes.begin() + static_cast<std::ptrdiff_t>(main_start),
        frame_bytes.begin() + static_cast<std::ptrdiff_t>(main_start + kVbriOff),
        u8{0});
    std::memcpy(frame_bytes.data() + main_offset,
                vbri.raw_body.data(), vbri.raw_body.size());
    write_be32(frame_bytes.data() + main_offset + 10, vbri.byte_count);
    write_be32(frame_bytes.data() + main_offset + 14, vbri.frame_count);
    // Zero-fill any remaining bytes.
    const usize zero_start = main_offset + vbri.raw_body.size();
    if (zero_start < frame_bytes.size()) {
        std::fill(frame_bytes.begin()
                          + static_cast<std::ptrdiff_t>(zero_start),
                      frame_bytes.end(),
                      static_cast<u8>(0));
    }
    return {};
}

// ============================================================================
//  Compile-time sanity checks
// ============================================================================

static_assert(kXingFlagFrames  == 0x01u);
static_assert(kXingFlagBytes   == 0x02u);
static_assert(kXingFlagToc     == 0x04u);
static_assert(kXingFlagQuality == 0x08u);

static_assert(pack_lame_info_byte(0, LameVbrMethod::Cbr) == 0x10);
static_assert(pack_lame_info_byte(1, LameVbrMethod::Cbr) == 0x12);
static_assert(pack_lame_info_byte(0, LameVbrMethod::VbrDefaultNew) == 0x80);

static_assert(pack_encoding_flags(0x0, 0x4) == 0x04);
static_assert(pack_encoding_flags(0xA, 0xB) == 0xAB);

static_assert(pack_delay_padding(0x576, 0x0) == 0x576000);
static_assert(pack_delay_padding(0xFFF, 0xFFF) == 0xFFFFFF);

// ---------------------------------------------------------------------------
//  Source LAME tag preservation
// ---------------------------------------------------------------------------
// A lossless re-pack must not invent encoder metadata: the source tag carries
// the gapless recipe, ReplayGain, lowpass and encoder identity. Stream-derived
// fields (music_length, music_crc, tag_crc, abr_bitrate, vbr_method) stay
// authoritative and are NOT copied.
void
preserve_source_lame_tag(LameTag& dst, const LameTag& src,
const XingWriterConfig& cfg) noexcept
{
if (!cfg.preserve_source_lame_tag) return;
dst.encoder               = src.encoder;
dst.info_tag_revision     = src.info_tag_revision;
dst.lowpass_100hz         = src.lowpass_100hz;
dst.peak_amplitude        = src.peak_amplitude;
dst.radio_replaygain      = src.radio_replaygain;
dst.audiophile_replaygain = src.audiophile_replaygain;
dst.encoding_flags        = src.encoding_flags;
dst.ath_type              = src.ath_type;
dst.encoder_delay         = src.encoder_delay;
dst.encoder_padding       = src.encoder_padding;
dst.misc                  = src.misc;
dst.mp3gain               = src.mp3gain;
dst.preset_surround       = src.preset_surround;
if (dst.vbr_method == LameVbrMethod::Unknown) {
dst.vbr_method = src.vbr_method;
}
finalize_lame_tag(dst);
}
} // namespace mp3packer::core