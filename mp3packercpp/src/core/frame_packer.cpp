// ============================================================================
//  mp3packercpp — MP3 frame packing and header serialization
//  ---------------------------------------------------------------------------
//  This translation unit implements the out-of-line members declared in
//  `frame_packer.hpp`:
//
//      FrameHeader::bitrate_kbps()
//      FrameHeader::sample_rate_hz()
//      FrameHeader::frame_bytes()
//      FrameHeader::main_data_bytes()
//      FrameHeader::to_u32()
//      FrameHeader::from_u32()
//      FrameHeader::from_bytes()
//
//      FramePacker::pack_frame()
//      FramePacker::pack_stream()
//      FramePacker::write_side_info()       [private]
//      FramePacker::write_granule_channel() [private]
//      FramePacker::write_main_data()       [private]
//      FramePacker::verify_packed_frame()   [private]
//
//  And the free functions:
//
//      parse_frame_header()
//      find_next_sync()
//      main_data_offset()
//
//  Bitrate / sample-rate tables
//  ----------------------------
//  MPEG-1 and MPEG-2/2.5 use different sets of bitrates and sample rates.
//  The single source of truth is core/mpeg_tables.hpp; this TU only
//  delegates to it (no local copies).
//
//  Frame layout (MPEG-1/2 Layer III)
//  ---------------------------------
//
//      [4-byte header] [2-byte CRC (optional)] [side info] [main data]
//
//  The main data region size is:
//
//      frame_bytes - 4 - (has_crc ? 2 : 0) - side_info_bytes
//
//  `frame_bytes` itself is computed from the bitrate, sample rate, and
//  padding bit:
//
//      frame_bytes = (multiplier * bitrate_kbps * 1000) / sample_rate_hz
//                  + (padding ? 1 : 0)
//
//  where `multiplier` is 144 for MPEG-1 Layer III and 72 for MPEG-2/2.5.
//
//  References
//  ----------
//    - ISO/IEC 11172-3:1993, §2.4.1.3 (header) and §2.4.3.4 (side info)
//    - ISO/IEC 13818-3:1998, §2.4.1.3 and §2.4.3.4 (MPEG-2 LSF)
//    - "mp3packer" by Reed Wilson — frame assembly logic
//
//  License: MIT
// ============================================================================

#include "core/bit_mask.hpp"
#include "core/crc_table.hpp"
#include "core/frame_packer.hpp"
#include "core/mpeg_tables.hpp"
#include "core/ape_tag.hpp"
#include "core/lyrics_tag.hpp"
#include "core/parse.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>


// ----------------------------------------------------------------------------
//  Локальное отключение -Wconversion / -Wsign-conversion
//  ---------------------------------------------------------------------------
//  Структуры проекта (FrameHeader, SideInfo, GranuleChannelSideInfo)
//  активно используют битовые поля, и любое присваивание в них —
//  даже после явного маскирования через mask_to<T, Bits>() — GCC
//  считает «сужающим» и выдаёт -Wconversion. Это известное
//  ограничение GCC, а не признак реальной ошибки: значения уже
//  замаскированы до нужной ширины в момент вызова mask_to.
//
//  Отключаем предупреждение локально. mask_to в коде оставлен
//  как самодокументируемый инвариант.
// ----------------------------------------------------------------------------
MP3PACKER_WARN_CONVERSION_PUSH

namespace mp3packer::core {

// ============================================================================
//  Anonymous namespace: bitrate / sample-rate lookup tables
// ============================================================================

// Tables accessed via mpeg_tables:: (single source of truth).
// ============================================================================
//  FrameHeader::bitrate_kbps
// ============================================================================

std::uint32_t FrameHeader::bitrate_kbps() const noexcept
{
    return mpeg_tables::bitrate_kbps(version, bitrate_idx);
}

// ============================================================================
//  FrameHeader::sample_rate_hz
// ============================================================================

std::uint32_t FrameHeader::sample_rate_hz() const noexcept
{
    // MpegVersion::Reserved (невалидный) → 0, как и раньше.
    if (version != MpegVersion::Mpeg1 && version != MpegVersion::Mpeg2) {
        return 0;
    }
    return mpeg_tables::sample_rate_hz(version, samplerate_idx);
}

// ============================================================================
//  FrameHeader::frame_bytes
// ============================================================================
//
//  Formula (ISO/IEC 11172-3, §2.4.1.3):
//
//      FrameSizeInBytes = (Multiplier * BitRate) / SampleRate + Padding
//
//  where:
//      Multiplier = 144 for MPEG-1 Layer III
//                    72 for MPEG-2 / MPEG-2.5 Layer III
//
//  Integer arithmetic with truncation. The MPEG spec chooses sample rates
//  and bitrates so that the division yields an integer for valid
//  combinations (modulo padding).
//

std::size_t FrameHeader::frame_bytes() const noexcept
{
    const std::uint32_t br = bitrate_kbps();
    const std::uint32_t sr = sample_rate_hz();
    if (br == 0 || sr == 0) {
        return 0;
    }
    // Делегируем канонической формуле из mpeg_tables.hpp —
    // единый источник истины для всех TU.
    return mpeg_tables::frame_bytes(version, sr, br, padding);
}

// ============================================================================
//  FrameHeader::main_data_bytes
// ============================================================================

std::size_t FrameHeader::main_data_bytes() const noexcept
{
    // header+CRC+side-info lives in main_data_offset() only.
    const std::size_t total    = frame_bytes();
    const std::size_t overhead = main_data_offset(*this);
    return (total <= overhead) ? 0u : (total - overhead);
}

// ============================================================================
//  FrameHeader::to_u32
// ============================================================================
//
//  Serialize into a single 32-bit big-endian word. Bit positions match the
//  MPEG-1/2 header layout (see `frame_packer.hpp` for the full table).
//
//  Note on the protection bit: bit 16 is `0` when a CRC follows the
//  header, and `1` when no CRC is present. Our `has_crc` field is a
//  boolean, so the bit is `!has_crc`.
//

std::uint32_t FrameHeader::to_u32() const noexcept
{
    // The MPEG-1/2 Layer III header is a 32-bit big-endian word with a
    // fixed bit layout (ISO/IEC 11172-3 §2.4.1.3). The `IndexMask`
    // constants in core/bit_mask.hpp turn each field write into a single
    // shift/mask pair after inlining.
    std::uint32_t word = 0;

    kMaskSync.set(word, 0x7FFu);
    kMaskVersion.set(word, static_cast<std::uint32_t>(version));
    kMaskLayer.set(word, static_cast<std::uint32_t>(layer));
    kMaskProtection.set(word, has_crc ? 0u : 1u);
    kMaskBitrateIndex.set(word, bitrate_idx);
    kMaskSampleRateIdx.set(word, samplerate_idx);
    kMaskPadding.set(word, padding ? 1u : 0u);
    kMaskPrivate.set(word, is_private ? 1u : 0u);
    kMaskChannelMode.set(word, static_cast<std::uint32_t>(mode));
    kMaskModeExt.set(word, mode_ext);
    kMaskCopyright.set(word, copyright ? 1u : 0u);
    kMaskOriginal.set(word, original ? 1u : 0u);
    kMaskEmphasis.set(word, static_cast<std::uint32_t>(emphasis));

    return word;
}

// ============================================================================
//  FrameHeader::from_u32
// ============================================================================
//
//  Parses a 32-bit big-endian word into a FrameHeader. Performs full
//  validation of every field, including reserved values, so that random
//  data cannot be mistaken for a valid header.
//

std::expected<FrameHeader, FrameError>
FrameHeader::from_u32(std::uint32_t word) noexcept
{
    // ---- Sync word: 11 bits, all ones ------------------------------------
    if (kMaskSync.get(word) != kMpegSyncWord) {
        return std::unexpected(FrameError::InvalidSync);  // Descriptive error
    }

    FrameHeader h;

    // ---- Version (bits 20..19) -------------------------------------------
    const std::uint32_t ver_bits = kMaskVersion.get(word);
    switch (ver_bits) {
        case 0x3:
            h.version = MpegVersion::Mpeg1;
            break;
        case 0x2:
            h.version = MpegVersion::Mpeg2;
            break;
        case 0x1:
            // Reserved — reject.
            return std::unexpected(FrameError::InvalidVersion);  // Descriptive error
        case 0x0:
        default:
            // MPEG-2.5 (informal extension). Currently unsupported.
            return std::unexpected(FrameError::InvalidVersion);  // Descriptive error
    }

    // ---- Layer (bits 18..17) ---------------------------------------------
    const std::uint32_t layer_bits = kMaskLayer.get(word);
    switch (layer_bits) {
        case 0x1:
            h.layer = MpegLayer::Layer3;
            break;
        case 0x2:
            h.layer = MpegLayer::Layer2;
            break;
        case 0x3:
            h.layer = MpegLayer::Layer1;
            break;
        case 0x0:
        default:
            return std::unexpected(FrameError::InvalidLayer);  // Descriptive error
    }

    // This codebase only supports Layer III.
    if (h.layer != MpegLayer::Layer3) {
        return std::unexpected(FrameError::InvalidLayer);  // Descriptive error
    }

    // ---- Protection bit (bit 16) -----------------------------------------
    //   bit == 0 → CRC follows → has_crc = true
    //   bit == 1 → no CRC      → has_crc = false
    h.has_crc = kMaskProtection.get(word) == 0;

    // ---- Bitrate index (bits 15..12) -------------------------------------
    const std::uint32_t br_idx = kMaskBitrateIndex.get(word);
    if (br_idx == 0x0) {
        // Free-format bitrate — not supported.
        return std::unexpected(FrameError::UnsupportedFeature);  // Descriptive error
    }
    if (!mpeg_tables::is_valid_bitrate_index(
            static_cast<std::uint8_t>(br_idx))) {
        return std::unexpected(FrameError::InvalidBitrate);  // Descriptive error
    }
    h.bitrate_idx = mask_to<std::uint8_t, 4>(br_idx);

    // ---- Sample rate index (bits 11..10) ---------------------------------
    const std::uint32_t sr_idx = kMaskSampleRateIdx.get(word);
    if (!mpeg_tables::is_valid_samplerate_index(
            static_cast<std::uint8_t>(sr_idx))) {
        return std::unexpected(FrameError::InvalidSampleRate);  // Descriptive error
    }
    h.samplerate_idx = mask_to<std::uint8_t, 2>(sr_idx);

    // ---- Padding (bit 9) -------------------------------------------------
    h.padding = kMaskPadding.is_on(word);

    // ---- Private (bit 8) -------------------------------------------------
    h.is_private = kMaskPrivate.is_on(word);

    // ---- Channel mode (bits 7..6) ----------------------------------------
    const std::uint32_t mode_bits = kMaskChannelMode.get(word);
    h.mode = static_cast<ChannelMode>(mode_bits);

    // ---- Mode extension (bits 5..4) --------------------------------------
    const std::uint32_t ext_bits = kMaskModeExt.get(word);
    h.mode_ext = mask_to<std::uint8_t, 2>(ext_bits);

    // Mode extension is only meaningful for Joint Stereo. For other modes
    // the field is reserved and should be zero, but real encoders sometimes
    // set it. We tolerate it silently.

    // ---- Copyright (bit 3) -----------------------------------------------
    h.copyright = kMaskCopyright.is_on(word);

    // ---- Original (bit 2) ------------------------------------------------
    h.original = kMaskOriginal.is_on(word);

    // ---- Emphasis (bits 1..0) --------------------------------------------
    const std::uint32_t emph_bits = kMaskEmphasis.get(word);
    if (emph_bits == 0x2) {
        return std::unexpected(FrameError::InvalidEmphasis);  // Descriptive error
    }
    h.emphasis = static_cast<Emphasis>(emph_bits);

    // ---- Sanity: frame size must be non-zero -----------------------------
    if (h.frame_bytes() == 0) {
        return std::unexpected(FrameError::InvalidBitrate);  // Descriptive error
    }

    return h;
}

// ============================================================================
//  FrameHeader::from_bytes
// ============================================================================

std::expected<FrameHeader, FrameError>
FrameHeader::from_bytes(std::span<const std::uint8_t, 4> data) noexcept
{
    const std::uint32_t word =
          (static_cast<std::uint32_t>(data[0]) << 24)
        | (static_cast<std::uint32_t>(data[1]) << 16)
        | (static_cast<std::uint32_t>(data[2]) <<  8)
        | (static_cast<std::uint32_t>(data[3]));

    return from_u32(word);
}

// ============================================================================
//  FramePacker::pack_frame
// ============================================================================
//
//  Pack a single `DecodedFrame` into a contiguous byte buffer.
//
//  Layout:
//      [0..4)                    : 4-byte header
//      [4..6)                    : 2-byte CRC (if `has_crc`)
//      [4+has_crc*2 .. +si)      : side info
//      [main_offset .. frame_end): main data (scalefactors + Huffman)
//
//  On success, returns the number of bytes written (== `header.frame_bytes()`).
//

std::expected<std::size_t, FrameError>
FramePacker::pack_frame(const DecodedFrame&           frame,
                        std::uint16_t                 main_data_begin,
                        std::span<std::uint8_t>       output,
                        const FrameHeader*            header_override,
                        std::span<const std::uint8_t> preencoded_audio) noexcept
{
    // Если caller передал override (например, после bitrate_ctrl
    // или VBR→CBR), используем его. Иначе — заголовок самого кадра.
    FrameHeader h_eff = header_override ? *header_override
                                        : frame.header;
    // Honour cfg_.force_no_padding before any downstream computation:
    // clearing the padding bit shrinks frame_bytes() by 1 when set.
    if (cfg_.force_no_padding) {
        if (h_eff.padding) stats_.padding_removed++;
        h_eff.padding = false;
    }
    // Safety: strip_crc must be honoured even when the caller did
    // not pre-clear has_crc in the header override. The 2-byte CRC
    // field becomes main-data capacity (frame_bytes is unchanged).
    if (cfg_.strip_crc) {
        h_eff.has_crc = false;
    }
    const FrameHeader& h = h_eff;

    // ---- Validate header --------------------------------------------------
    //  Single source of truth: FrameHeader::is_structurally_valid().
    //  The detailed breakdown below only runs on failure, preserving
    //  the specific FrameError code for diagnostics.
    if (!h.is_structurally_valid()) {
        if (h.layer != MpegLayer::Layer3) {
            return std::unexpected(FrameError::InvalidLayer);
        }
        if (h.version == MpegVersion::Reserved) {
            return std::unexpected(FrameError::InvalidVersion);
        }
        if (!mpeg_tables::is_valid_bitrate_index(h.bitrate_idx)) {
            return std::unexpected(FrameError::InvalidBitrate);
        }
        if (!mpeg_tables::is_valid_samplerate_index(h.samplerate_idx)) {
            return std::unexpected(FrameError::InvalidSampleRate);
        }
        return std::unexpected(FrameError::InvalidEmphasis);
    }
    // Version-aware reservoir limit: 511 (MPEG-1) / 255 (LSF).
    if (main_data_begin > max_main_data_begin(h.version)) {
        return std::unexpected(FrameError::ReservoirViolation);
    }

    // ---- Compute frame size ----------------------------------------------
    const std::size_t frame_bytes = h.frame_bytes();
    if (output.size() < frame_bytes) {
        return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
    }

    // Single-pass mode cannot honour a non-zero main_data_begin:
    // the borrowed prefix must be stitched from the previous frames'
    // audio, which only the two-pass preencoded_audio path can do.
    if (preencoded_audio.empty() && main_data_begin != 0) {
        return std::unexpected(FrameError::ReservoirViolation);  // Descriptive error
    }

    // Streamable output must be self-contained: a non-zero borrow
    // would contradict the forced main_data_begin = 0 below.
    if (cfg_.streamable && main_data_begin != 0) {
        return std::unexpected(FrameError::ReservoirViolation);
    }

    // ---- Write 4-byte header (big-endian) --------------------------------
    const std::uint32_t header_word = h.to_u32();
    output[0] = static_cast<std::uint8_t>(header_word >> 24);
    output[1] = static_cast<std::uint8_t>(header_word >> 16);
    output[2] = static_cast<std::uint8_t>(header_word >>  8);
    output[3] = static_cast<std::uint8_t>(header_word      );

    // ---- Reserve CRC slot (to be filled later) ---------------------------
    std::size_t write_pos = 4;
    if (h.has_crc) {
        write_pos += 2;
    }

    // ---- Write side info ------------------------------------------------
    {
        // Honour the caller-supplied main_data_begin (bit-reservoir
        // solver output) instead of the source side-info value.
        SideInfo si_out = frame.side_info;
        if (cfg_.streamable) {
            // API extension activation: force main_data_begin = 0
            // on every frame so a decoder can start at any frame
            // boundary without buffering the preceding reservoir.
            si_out.main_data_begin = 0;
        } else if (cfg_.rewrite_main_data_begin) {
            si_out.main_data_begin =
                mask_to<std::uint16_t, 9>(main_data_begin);
        }
        BitWriter sw{output.subspan(write_pos, h.side_info_bytes())};
        auto rc = write_side_info(sw, si_out, h);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        sw.align_to_byte();
        if (!sw.ok()) {
            return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
        }
    }
    write_pos += h.side_info_bytes();

    // ---- Write main data --------------------------------------------------
    const std::size_t main_data_bytes = frame_bytes - write_pos;
    if (!preencoded_audio.empty()) {
        // Two-pass reservoir packing: copy caller-supplied bytes.
        if (preencoded_audio.size() > main_data_bytes) {
            return std::unexpected(FrameError::MainDataTruncated);  // Descriptive error
        }
        std::memcpy(output.data() + write_pos,
                    preencoded_audio.data(),
                    preencoded_audio.size());
        if (preencoded_audio.size() < main_data_bytes) {
            std::memset(
                output.data() + write_pos + preencoded_audio.size(),
                0,
                main_data_bytes - preencoded_audio.size());
        }
    } else {
        // Single-pass mode: encode inline (correct only when mdb == 0).
        BitWriter mw{output.subspan(write_pos, main_data_bytes)};
        auto rc = write_main_data(mw, frame, h);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        mw.align_to_byte();
        if (!mw.ok()) {
            return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
        }
        const std::size_t actual_main_bytes = mw.byte_position();
        if (actual_main_bytes > main_data_bytes) {
            return std::unexpected(FrameError::MainDataTruncated);  // Descriptive error
        }
        if (actual_main_bytes < main_data_bytes) {
            std::memset(output.data() + write_pos + actual_main_bytes,
                        0, main_data_bytes - actual_main_bytes);
        }
    }

    // ---- CRC (optional) ---------------------------------------------------
    //
    //  Precedence:
    //    1. recompute_crc ON  → compute a fresh CRC (MPEG-1 only).
    //    2. source CRC present → preserve it verbatim.
    //    3. source CRC missing and MPEG-1 → compute fresh. Strict
    //       decoders reject frames with a stale/zero CRC, so writing
    //       0x0000 is not a safe default.
    //    4. source CRC missing and MPEG-2 LSF → write 0x0000 (Layer III
    //       LSF has no CRC by spec; has_crc should be false here).
    //
    if (h.has_crc) {
        auto crc_from_output = [&]() -> std::uint16_t {
            return crc16::frame_crc(output.data(), output.data() + 6,
                                    h.side_info_bytes());
        };

        std::uint16_t crc = 0;
        const bool can_compute = (h.version == MpegVersion::Mpeg1);

        if (cfg_.recompute_crc && can_compute) {
            crc = crc_from_output();
            stats_.crc_recomputed++;
        } else if (frame.crc.has_value()) {
            crc = *frame.crc;
        } else if (can_compute) {
            crc = crc_from_output();
            stats_.crc_fallback_computed++;
        } else {
            crc = 0;
        }

        output[4] = static_cast<std::uint8_t>(crc >> 8);
        output[5] = static_cast<std::uint8_t>(crc);
    }

    // ---- Update statistics ------------------------------------------------
    stats_.frames_packed++;
    stats_.bytes_written += frame_bytes;

    if (cfg_.rewrite_main_data_begin
        && main_data_begin != frame.side_info.main_data_begin)
    {
        stats_.main_data_begin_rewritten++;
    }

    // ---- Optional verification --------------------------------------------
    if (cfg_.verify_round_trip) {
        auto vrc = verify_packed_frame(output.first(frame_bytes),
                                        main_data_begin);
        if (!vrc.has_value()) {
            return std::unexpected(vrc.error());
        }
    }

    return frame_bytes;
}

// ============================================================================
//  FramePacker::pack_stream
// ============================================================================

std::expected<std::size_t, FrameError>
FramePacker::pack_stream(std::span<const DecodedFrame> frames,
                         std::span<const std::uint16_t> main_data_begins,
                         std::span<std::uint8_t>        output) noexcept
{
    if (frames.size() != main_data_begins.size()) {
        return std::unexpected(FrameError::HeaderMismatch);  // Descriptive error
    }

    std::size_t offset = 0;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (offset >= output.size()) {
            return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
        }

        auto rc = pack_frame(frames[i], main_data_begins[i],
                             output.subspan(offset));
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        offset += *rc;
    }
    return offset;
}

// ============================================================================
//  FramePacker::write_side_info
// ============================================================================

std::expected<void, FrameError>
FramePacker::write_side_info(BitWriter&         w,
                             const SideInfo&    si,
                             const FrameHeader& h) const noexcept
{
    // ---- main_data_begin : 9 bits (MPEG-1) / 8 bits (LSF) ----
    w.write(si.main_data_begin, main_data_begin_bits(h.version));

    // ---- private_bits ----------------------------------------------------
    //   MPEG-1 mono:   5 bits
    //   MPEG-1 stereo: 3 bits (per ISO 11172-3 §2.4.3.4)
    //   MPEG-2 mono:   1 bit
    //   MPEG-2 stereo: 2 bits
    //
    if (h.version == MpegVersion::Mpeg1) {
        w.write(si.private_bits, h.channels() == 1 ? 5u : 3u);
    } else {
        w.write(si.private_bits, h.channels() == 1 ? 1u : 2u);
    }

    // ---- scfsi : 4 bits per channel (MPEG-1 only) ------------------------
    if (h.version == MpegVersion::Mpeg1) {
        for (std::size_t ch = 0; ch < h.channels(); ++ch) {
            w.write(si.scfsi[ch], 4);
        }
    }

    // ---- Per-granule, per-channel side info ------------------------------
    for (std::size_t gr = 0; gr < h.granules(); ++gr) {
        for (std::size_t ch = 0; ch < h.channels(); ++ch) {
            const auto& gc = si.gr_ch[gr][ch];
            auto rc = write_granule_channel(w, gc, h);
            if (!rc.has_value()) {
                return rc;
            }
        }
    }

    if (!w.ok()) {
        return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
    }
    return {};
}

// ============================================================================
//  FramePacker::write_granule_channel
// ============================================================================

std::expected<void, FrameError>
FramePacker::write_granule_channel(BitWriter&                    w,
                                   const GranuleChannelSideInfo& gc,
                                   const FrameHeader&            h) const noexcept
{
    // ---- part2_3_length : 12 bits ----------------------------------------
    w.write(gc.part2_3_length, 12);

    // ---- big_values : 9 bits ---------------------------------------------
    w.write(gc.big_values, 9);

    // ---- global_gain : 8 bits --------------------------------------------
    w.write(gc.global_gain, 8);

    if (h.version == MpegVersion::Mpeg1) {
        // ---- scalefac_compress : 4 bits ----------------------------------
        w.write(gc.scalefac_compress, 4);

        // ---- window_switching_flag : 1 bit -------------------------------
        w.write_bit(gc.window_switching ? 1u : 0u);

        if (gc.window_switching) {
            // ---- block_type : 2 bits ------------------------------------
            w.write(gc.block_type, 2);

            // ---- mixed_block_flag : 1 bit -------------------------------
            w.write_bit(gc.mixed_block_flag);

            // ---- table_select : 5 bits × 2 ------------------------------
            //  Short blocks carry two independent tables: region 0 and
            //  region 1 of the big_values split.
            w.write(gc.table_select,   5);
            w.write(gc.table_select_b, 5);

            // ---- subblock_gain : 3 bits × 3 -----------------------------
            for (int i = 0; i < 3; ++i) {
                w.write((gc.subblock_gain >> ((2 - i) * 3)) & 0x7u, 3);
            }
        } else {
            // ---- table_select : 5 bits × 3 ------------------------------
            w.write(gc.table_select,   5);
            w.write(gc.table_select_b, 5);
            w.write(gc.table_select_c, 5);

            // ---- region0_count : 4 bits, region1_count : 3 bits ---------
            w.write(gc.region0_count, 4);
            w.write(gc.region1_count, 3);
        }

        // ---- preflag : 1 bit --------------------------------------------
        w.write_bit(gc.preflag ? 1u : 0u);

        // ---- scalefac_scale : 1 bit -------------------------------------
        w.write_bit(gc.scalefac_scale);

        // ---- count1table_select : 1 bit ---------------------------------
        w.write_bit(gc.count1table_select ? 1u : 0u);

    } else {
        // ---- MPEG-2 LSF: simplified side info ---------------------------
        w.write(gc.scalefac_compress, 9);   // 9 bits in MPEG-2
        w.write_bit(gc.window_switching ? 1u : 0u);

        if (gc.window_switching) {
            w.write(gc.block_type, 2);
            w.write_bit(gc.mixed_block_flag);
            w.write(gc.table_select,   5);
            w.write(gc.table_select_b, 5);
            for (int i = 0; i < 3; ++i) {
                w.write((gc.subblock_gain >> ((2 - i) * 3)) & 0x7u, 3);
            }
        } else {
            w.write(gc.table_select,   5);
            w.write(gc.table_select_b, 5);
            w.write(gc.table_select_c, 5);
            w.write(gc.region0_count, 4);
            w.write(gc.region1_count, 3);
        }
        w.write_bit(gc.scalefac_scale);
        w.write_bit(gc.count1table_select ? 1u : 0u);
    }

    if (!w.ok()) {
        return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
    }
    return {};
}

// ============================================================================
//  FramePacker::write_main_data
// ============================================================================

std::expected<void, FrameError>
FramePacker::write_main_data(BitWriter&          w,
                             const DecodedFrame& frame,
                             const FrameHeader&  h) const noexcept
{
    for (std::size_t gr = 0; gr < h.granules(); ++gr) {
        for (std::size_t ch = 0; ch < h.channels(); ++ch) {

            // ---- 1. Scalefactors (part 2) --------------------------------
            //  We preserve the raw scalefactor bits verbatim. This is
            //  bit-exact and avoids reimplementing the entire scalefactor
            //  codec (which has subtle interactions with the region
            //  boundaries).
            //
            const auto sf_bits = frame.scalefac_bits_view(gr, ch);
            const std::uint16_t sf_total =
                frame.scalefac_bit_count[gr][ch];
            std::uint16_t bits_left = sf_total;
            for (std::size_t bi = 0;
                 bi < sf_bits.size() && bits_left > 0; ++bi)
            {
                const std::uint16_t n =
                    (bits_left >= 8u) ? std::uint16_t{8} : bits_left;
                const std::uint32_t v = (n == 8u)
                    ? static_cast<std::uint32_t>(sf_bits[bi])
                    : static_cast<std::uint32_t>(
                          sf_bits[bi] >> (8u - n));
                w.write(v, n);
                bits_left = static_cast<std::uint16_t>(bits_left - n);
            }

            // ---- 2. Huffman data (part 3): big_values --------------------
            //  Region-aware: разбиваем на 3 подрегиона по region0/1_count
            //  и кодируем каждый своей таблицей.
            const auto bv = frame.big_values_view(gr, ch);
            const auto& gc = frame.side_info.gr_ch[gr][ch];
            const BigValuesRegions regs = compute_big_values_regions(
                static_cast<std::uint16_t>(gc.big_values),
                gc.window_switching != 0,
                gc.block_type,
                gc.table_select,
                gc.table_select_b,
                gc.table_select_c,
                gc.region0_count,
                gc.region1_count,
                h.sample_rate_hz());

            auto rc = encode_big_values_regions(w, regs, bv);
            if (!rc.has_value()) {
                return std::unexpected(FrameError::MainDataTruncated);  // Descriptive error
            }

            // ---- 3. Huffman data (part 3): count1 ------------------------
            const auto c1 = frame.count1_view(gr, ch);
            if (!c1.empty()) {
                rc = encode_count1(w, gc.count1table_select, c1);
                if (!rc.has_value()) {
                    return std::unexpected(FrameError::MainDataTruncated);  // Descriptive error
                }
            }
        }
    }

    if (!w.ok()) {
        return std::unexpected(FrameError::OutputBufferTooSmall);  // Descriptive error
    }
    return {};
}

// ============================================================================
//  FramePacker::verify_packed_frame
// ============================================================================
//
//  CRC computation is handled by crc16::frame_crc() in core/crc_table.hpp;
//  there is no separate CRC helper on FramePacker. The checksum is written
//  in pack_frame() and re-checked here.
//
//  Round-trip verification: after packing, re-parse the frame header and
//  read back the main_data_begin field. This catches:
//
//    * Header serialization bugs (wrong bit positions).
//    * Frame size miscalculation (padding bit inconsistent).
//    * Side info offset errors.
//
//  Only called in Debug builds or when `cfg_.verify_round_trip` is true.
//

std::expected<void, FrameError>
FramePacker::verify_packed_frame(std::span<const std::uint8_t> frame,
                                 std::uint16_t expected_mdb) const noexcept
{
    if (frame.size() < 4) {
        return std::unexpected(FrameError::MainDataTruncated);  // Descriptive error
    }

    // ---- Re-parse header --------------------------------------------------
    auto hdr = FrameHeader::from_bytes(frame.first<4>());
    if (!hdr.has_value()) {
        return std::unexpected(hdr.error());
    }

    if (hdr->frame_bytes() != frame.size()) {
        return std::unexpected(FrameError::PaddingViolation);  // Descriptive error
    }

    // ---- Read back main_data_begin ----------------------------------------
    //  main_data_begin is the first 9 bits of the side info, which begins
    //  immediately after the 4-byte header and the optional 2-byte CRC.
    //
    const std::size_t mdb_pos = 4 + (hdr->has_crc ? 2 : 0);
    if (mdb_pos + 2 > frame.size()) {
        return std::unexpected(FrameError::SideInfoTruncated);  // Descriptive error
    }

    // MPEG-1: 9 bits (byte[mdb_pos] + high bit of the next byte).
    // MPEG-2 LSF: 8 bits (byte[mdb_pos] alone).
    const std::uint16_t mdb =
        main_data_begin_bits(hdr->version) == 9u
            ? static_cast<std::uint16_t>(
                  (static_cast<std::uint16_t>(frame[mdb_pos]) << 1)
                  | (static_cast<std::uint16_t>(frame[mdb_pos + 1] >> 7)))
            : static_cast<std::uint16_t>(frame[mdb_pos]);

    if (mdb != expected_mdb) {
        return std::unexpected(FrameError::ReservoirViolation);  // Descriptive error
    }

    // ---- CRC verification (MPEG-1 only) ---------------------------------
    //  Recomputed CRC is compared against the 2-byte field embedded
    //  immediately after the 4-byte header. Without this check a
    //  corrupted CRC silently passes round-trip verification.
    if (hdr->has_crc && hdr->version == MpegVersion::Mpeg1) {
        if (frame.size() < 6) {
            return std::unexpected(FrameError::TruncatedHeader);  // Descriptive error
        }
        const std::uint16_t expected_crc =
            static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(frame[4]) << 8)
                | static_cast<std::uint16_t>(frame[5]));

        const std::size_t si_size = hdr->side_info_bytes();
        if (6 + si_size > frame.size()) {
            return std::unexpected(FrameError::SideInfoTruncated);  // Descriptive error
        }

        const std::uint16_t computed =
            crc16::frame_crc(frame.data(), frame.data() + 6, si_size);
        if (computed != expected_crc) {
            return std::unexpected(FrameError::CrcMismatch);  // Descriptive error
        }
    }

    return {};
}

// ============================================================================
//  FramePacker::encode_frame_audio
// ============================================================================
//
//  Encode the audio payload (scalefactors + Huffman) of a single frame
//  into a standalone byte buffer. The result is byte-padded: trailing
//  bits are zero-filled so the caller can concatenate without extra
//  alignment work.
//
//  Returns an error if the audio exceeds main_data_bytes(); in a valid
//  stream the bitrate controller guarantees this cannot happen.
//
std::expected<ByteVector, FrameError>
FramePacker::encode_frame_audio(const DecodedFrame& frame,
const FrameHeader&  h) noexcept
{
    // ONE encoder; the allocating variant is a thin shell.
    ByteVector out;
    auto rc = encode_frame_audio_into(frame, h, out);
    if (!rc.has_value()) return std::unexpected(rc.error());
    return out;
}

// ============================================================================
//  FramePacker::encode_frame_audio_into
// ============================================================================
//
//  Appends the frame's audio payload to an existing buffer instead of
//  allocating a fresh one. Used by pack_all_frames() to build the
//  concatenated chunk audio without a per-frame temporary. Mirrors
//  encode_frame_audio() bit-for-bit; only the output destination differs.
//
std::expected<std::size_t, FrameError>
FramePacker::encode_frame_audio_into(const DecodedFrame& frame,
                                     const FrameHeader&  h,
                                     ByteVector&         out) noexcept
{
    const std::size_t frame_bytes = h.frame_bytes();
    if (frame_bytes == 0) {
        return std::unexpected(FrameError::InvalidBitrate);
    }
    const std::size_t overhead = main_data_offset(h);
    if (frame_bytes <= overhead) {
        return std::unexpected(FrameError::InvalidBitrate);
    }
    const std::size_t slot_main = frame_bytes - overhead;
    const std::size_t audio_bits = total_main_data_bits(frame, h);
    const std::size_t audio_bytes = (audio_bits + 7u) / 8u;
    const std::size_t max_main =
        (slot_main > audio_bytes) ? slot_main : audio_bytes;

    const std::size_t base = out.size();
    try {
        out.resize(base + max_main, 0);
    } catch (...) {
        return std::unexpected(FrameError::OutputBufferTooSmall);
    }
    BitWriter w{std::span<u8>{out.data() + base, max_main}};
    auto rc = write_main_data(w, frame, h);
    if (!rc.has_value()) {
        out.resize(base);
        return std::unexpected(rc.error());
    }
    w.align_to_byte();
    if (!w.ok()) {
        out.resize(base);
        return std::unexpected(FrameError::OutputBufferTooSmall);
    }
    const std::size_t written = w.byte_position();
    out.resize(base + written);
    return written;
}

// ============================================================================
//  Free functions
// ============================================================================

std::expected<FrameHeader, FrameError>
parse_frame_header(std::span<const std::uint8_t> data,
                   std::size_t                   offset) noexcept
{
    if (offset + 4 > data.size()) {
        return std::unexpected(FrameError::TruncatedHeader);  // Descriptive error
    }

    // Build a fixed-extent span from the raw bytes.
    std::array<std::uint8_t, 4> buf{
        data[offset + 0],
        data[offset + 1],
        data[offset + 2],
        data[offset + 3],
    };
    return FrameHeader::from_bytes(std::span<const std::uint8_t, 4>{buf});
}

std::size_t
find_next_sync(std::span<const std::uint8_t> data,
               std::size_t                   start) noexcept
{
    // The sync word is 11 bits of 1s: `0xFFE0..0xFFFF` in the top 16 bits
    // of the header. We scan for the byte pattern `0xFF (data[1] & 0xE0 == 0xE0)`,
    // then validate the full header at that position — this eliminates
    // false positives (which are common: 0xFFE0 can appear inside Huffman
    // data by chance).
    //
    std::size_t first_valid = data.size();
    std::size_t i = start;
    while (i + 4 <= data.size()) {
        // Jump straight to the next 0xFF byte (memchr is vectorised in
        // libc) instead of testing every byte position.
        const void* hit = std::memchr(data.data() + i, 0xFF,
                                      data.size() - i - 3);
        if (hit == nullptr) break;
        i = static_cast<const u8*>(hit) - data.data();
        const u16 w16 = read_be16(data.data() + i);
        if ((w16 & kMpegSyncPrefix16) != kMpegSyncPrefix16) { ++i; continue; }

        auto hdr = parse_frame_header(data, i);
        if (hdr.has_value()) {
            // mp3val-style confirmation: prefer a candidate whose next
            // frame also starts with a valid sync (or a known tag / EOF).
            if (first_valid == data.size()) first_valid = i;
            const std::size_t next = i + hdr->frame_bytes();
            if (next + 4 > data.size()) return i;
            const u16 n16 = read_be16(data.data() + next);
            if ((n16 & kMpegSyncPrefix16) == kMpegSyncPrefix16) {
                auto nh = parse_frame_header(data, next);
                if (nh.has_value()) return i;
            }
            const ByteView tail{data.data() + next, data.size() - next};
                const auto starts = [&](const auto& magic) noexcept {
                    return tail.size() >= magic.size()
                        && std::memcmp(tail.data(), magic.data(),
                                       magic.size()) == 0;
                };
                if (starts(kId3v1Magic) || starts(kId3v2Magic)
                    || starts(kApeMagic) || starts(kLyricsBegin)) {
                    return i;
                }
        }
        ++i;
    }
    return first_valid;
}

std::size_t
main_data_offset(const FrameHeader& h) noexcept
{
    return 4
         + (h.has_crc ? 2 : 0)
         + h.side_info_bytes();
}

namespace detail {

bool
prepare_metadata_frame(std::span<std::uint8_t> frame_bytes,
                       const FrameHeader&      header) noexcept
{
    if (frame_bytes.size() < 4) return false;

    const std::uint32_t word = header.to_u32();
    frame_bytes[0] = static_cast<std::uint8_t>(word >> 24);
    frame_bytes[1] = static_cast<std::uint8_t>(word >> 16);
    frame_bytes[2] = static_cast<std::uint8_t>(word >>  8);
    frame_bytes[3] = static_cast<std::uint8_t>(word      );

    const std::size_t si_start = 4 + (header.has_crc ? 2u : 0u);
    const std::size_t si_size  = header.side_info_bytes();
    if (si_start + si_size <= frame_bytes.size()) {
        std::fill(
            frame_bytes.begin()
                + static_cast<std::ptrdiff_t>(si_start),
            frame_bytes.begin()
                + static_cast<std::ptrdiff_t>(si_start + si_size),
            static_cast<std::uint8_t>(0));
    }
    return true;
}

void
zero_fill_range(std::span<std::uint8_t> buf, usize from, usize to) noexcept
{
    if (from >= buf.size()) return;
    const usize end = (to > buf.size()) ? buf.size() : to;
    if (end <= from) return;
    std::fill(buf.begin() + static_cast<std::ptrdiff_t>(from),
              buf.begin() + static_cast<std::ptrdiff_t>(end),
              static_cast<std::uint8_t>(0));
}
} // namespace detail
// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(mpeg_tables::kBitrateTableMpeg1.size() == 16);
static_assert(mpeg_tables::kBitrateTableMpeg2.size() == 16);
static_assert(mpeg_tables::kSampleRateTableMpeg1.size() == 4);
static_assert(mpeg_tables::kSampleRateTableMpeg2.size() == 4);
static_assert(mpeg_tables::kBitrateTableMpeg1[0]  == 0);
static_assert(mpeg_tables::kBitrateTableMpeg1[15] == 0);
static_assert(mpeg_tables::kBitrateTableMpeg2[0]  == 0);
static_assert(mpeg_tables::kBitrateTableMpeg2[15] == 0);
static_assert(mpeg_tables::kBitrateTableMpeg1[14] == 320);
static_assert(mpeg_tables::kBitrateTableMpeg2[14] == 160);
static_assert(mpeg_tables::kSampleRateTableMpeg1[3] == 0);
static_assert(mpeg_tables::kSampleRateTableMpeg2[3] == 0);

// Multiplier sanity: 1152 samples / 8 bits = 144, 576 / 8 = 72.
static_assert(mpeg_tables::kLayer3MultiplierMpeg1 == 144);
static_assert(mpeg_tables::kLayer3MultiplierMpeg2 == 72);

// Verify frame_bytes at a reference point at compile time.
//   128 kbps @ 44.1 kHz, MPEG-1, no padding → 417 bytes.
consteval bool test_frame_bytes_128_44k() noexcept {
    // Проверяем формулу frame_bytes напрямую — сам FrameHeader
    // не нужен, поскольку `frame_bytes()` не constexpr.
    constexpr std::uint32_t mult = 144u;
    constexpr std::uint32_t br   = 128u;
    constexpr std::uint32_t sr   = 44100u;
    constexpr std::uint64_t num  = static_cast<std::uint64_t>(mult)
                                 * br * 1000ull;
    constexpr std::uint64_t base = num / sr;
    return base == 417;
}
static_assert(test_frame_bytes_128_44k(),
    "128 kbps @ 44.1 kHz must yield 417 bytes (MPEG-1 Layer III)");

// Verify 128 kbps @ 32 kHz → exactly 576 bytes (no padding needed).
consteval bool test_frame_bytes_128_32k() noexcept {
    constexpr std::uint32_t mult = 144u;
    constexpr std::uint32_t br   = 128u;
    constexpr std::uint32_t sr   = 32000u;
    constexpr std::uint64_t num  = static_cast<std::uint64_t>(mult)
                                 * br * 1000ull;
    constexpr std::uint64_t base = num / sr;
    return base == 576 && (num % sr) == 0;
}
static_assert(test_frame_bytes_128_32k(),
    "128 kbps @ 32 kHz must yield exactly 576 bytes with no padding");

} // namespace mp3packer::core

// Restore the diagnostic state pushed at the top of this TU.
MP3PACKER_WARN_CONVERSION_POP