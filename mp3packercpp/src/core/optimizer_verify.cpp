// ============================================================================
//  mp3packercpp — Optimizer verification routines
//  ---------------------------------------------------------------------------
//  Extracted from optimizer.cpp to keep the main orchestration file focused
//  on the pipeline stages.
//
//  License: MIT
// ============================================================================
#include "core/optimizer_verify.hpp"
#include "core/huffman.hpp"
#include "core/parse.hpp"
#include <array>
#include <cstring>
#include <vector>
#include "core/verify_report.hpp"
#include <cstdio>

// ---------------------------------------------------------------------------
//  Диагностика big_values: дамп side-info input/output при mismatch.
//  Включается только в trace-сборке; в обычной — no-op.
// ---------------------------------------------------------------------------
#if defined(MP3PACKER_SELFTEST_TRACE) && MP3PACKER_SELFTEST_TRACE
static void dump_bv_context(const mp3packer::core::DecodedFrame& a,
                            const mp3packer::core::DecodedFrame& b,
                            std::size_t frame, std::size_t gr, std::size_t ch,
                            std::size_t k) noexcept {
    const auto& ga = a.side_info.gr_ch[gr][ch];
    const auto& gb = b.side_info.gr_ch[gr][ch];
    std::fprintf(stderr,
        "[bv-ctx] frame=%zu gr=%zu ch=%zu k=%zu mdb=%u/%u\n"
        "  in : part2_3=%u big_values=%u gain=%u sfc=%u ts=%u/%u/%u "
        "r0=%u r1=%u bt=%u win=%u mix=%u c1t=%u\n"
        "  out: part2_3=%u big_values=%u gain=%u sfc=%u ts=%u/%u/%u "
        "r0=%u r1=%u bt=%u win=%u mix=%u c1t=%u\n",
        frame, gr, ch, k,
        static_cast<unsigned>(a.side_info.main_data_begin),
        static_cast<unsigned>(b.side_info.main_data_begin),
        static_cast<unsigned>(ga.part2_3_length),
        static_cast<unsigned>(ga.big_values),
        static_cast<unsigned>(ga.global_gain),
        static_cast<unsigned>(ga.scalefac_compress),
        static_cast<unsigned>(ga.table_select),
        static_cast<unsigned>(ga.table_select_b),
        static_cast<unsigned>(ga.table_select_c),
        static_cast<unsigned>(ga.region0_count),
        static_cast<unsigned>(ga.region1_count),
        static_cast<unsigned>(ga.block_type),
        static_cast<unsigned>(ga.window_switching),
        static_cast<unsigned>(ga.mixed_block_flag),
        static_cast<unsigned>(ga.count1table_select),
        static_cast<unsigned>(gb.part2_3_length),
        static_cast<unsigned>(gb.big_values),
        static_cast<unsigned>(gb.global_gain),
        static_cast<unsigned>(gb.scalefac_compress),
        static_cast<unsigned>(gb.table_select),
        static_cast<unsigned>(gb.table_select_b),
        static_cast<unsigned>(gb.table_select_c),
        static_cast<unsigned>(gb.region0_count),
        static_cast<unsigned>(gb.region1_count),
        static_cast<unsigned>(gb.block_type),
        static_cast<unsigned>(gb.window_switching),
        static_cast<unsigned>(gb.mixed_block_flag),
        static_cast<unsigned>(gb.count1table_select));
}
#else
static inline void dump_bv_context(const mp3packer::core::DecodedFrame&,
                                   const mp3packer::core::DecodedFrame&,
                                   std::size_t, std::size_t, std::size_t,
                                   std::size_t) noexcept {}
#endif

namespace mp3packer::core {

// ============================================================================
//  Per-granule round-trip verification
// ============================================================================
//
//  Encode the granule-channel to a scratch buffer, decode it back, and
//  compare against the input big_values / count1. Any mismatch signals
//  a recompression bug; the caller rolls back.
//
[[nodiscard]] std::expected<void, OptimizeError>
verify_granule_recompression(
    const GranuleChannelSideInfo& gc,
    std::span<const QuantPair>    big_values,
    std::span<const Count1Quad>   count1,
    u32                           sample_rate_hz) noexcept
    {
    const BigValuesRegions regs = compute_big_values_regions(
        gc.big_values,
        gc.window_switching != 0,
        gc.block_type,
        gc.table_select,
        gc.table_select_b,
        gc.table_select_c,
        gc.region0_count,
        gc.region1_count,
        sample_rate_hz);

    // Max main data of one granule-channel is well below 1024 bytes
    // even for 320 kbps @ 44.1 kHz.
    std::array<u8, 1024> scratch{};
    BitWriter writer{std::span<u8>{scratch.data(), scratch.size()}};

    // Scalar per-region encode: an independent reference for the
    // batched production encoder (mirrors the scalar decode below).
    std::size_t enc_cursor = 0;
    bool enc_ok = true;
    for (std::size_t r = 0; r < 3 && enc_ok; ++r) {
    const std::size_t cnt = regs.count[r];
    if (cnt == 0) continue;
    auto rc = encode_big_values_scalar_from(
    writer, regs.table[r],
    big_values.subspan(enc_cursor, cnt));
    if (!rc.has_value()) enc_ok = false;
    enc_cursor += cnt;
    }
    if (!enc_ok) {
    return std::unexpected(OptimizeError::HuffmanRecompressFailed);
    }

    if (!count1.empty()) {
        auto c1_rc = encode_count1(writer, gc.count1table_select, count1);
        if (!c1_rc.has_value()) {
            return std::unexpected(OptimizeError::HuffmanRecompressFailed);
        }
    }

    if (!writer.ok()) {
        return std::unexpected(OptimizeError::HuffmanRecompressFailed);
    }

    writer.flush();

    BitReader reader{std::span<const u8>{scratch.data(), scratch.size()}};

    std::vector<QuantPair> decoded;
        try { decoded.resize(big_values.size()); } catch (...) {
            return std::unexpected(OptimizeError::HuffmanRecompressFailed);
        }
        std::size_t cursor = 0;
        bool scalar_ok = true;
        for (std::size_t r = 0; r < 3 && scalar_ok; ++r) {
            const std::size_t cnt = regs.count[r];
            if (cnt == 0) continue;
            auto rc = decode_big_values_scalar_into(
                reader, regs.table[r], cnt,
                std::span<QuantPair>{decoded.data() + cursor, cnt});
            if (!rc.has_value()) scalar_ok = false;
            cursor += cnt;
        }
        auto dec_rc = scalar_ok
            ? std::expected<std::vector<QuantPair>, HuffmanError>{std::move(decoded)}
            : std::expected<std::vector<QuantPair>, HuffmanError>{
                  std::unexpected(HuffmanError::InvalidCode)};
    if (!dec_rc.has_value()) {
        return std::unexpected(OptimizeError::HuffmanRecompressFailed);
    }
    if (dec_rc->size() != big_values.size()) {
        return std::unexpected(OptimizeError::HuffmanRecompressFailed);
    }
    for (std::size_t i = 0; i < big_values.size(); ++i) {
        if ((*dec_rc)[i] != big_values[i]) {
            return std::unexpected(OptimizeError::HuffmanRecompressFailed);
        }
    }

    if (!count1.empty()) {
        auto c1_dec = decode_count1(
            reader, gc.count1table_select, count1.size());
        if (!c1_dec.has_value() || c1_dec->size() != count1.size()) {
            return std::unexpected(OptimizeError::HuffmanRecompressFailed);
        }
        for (std::size_t i = 0; i < count1.size(); ++i) {
            if ((*c1_dec)[i] != count1[i]) {
                return std::unexpected(OptimizeError::HuffmanRecompressFailed);
            }
        }
    }

    return {};
}

// ============================================================================
//  Verification: structural round-trip
// ============================================================================
//
//  Re-parses the produced byte stream and compares it frame-by-frame
//  against the input's decoded representation.
//
std::expected<void, OptimizeError>
Mp3Optimizer::verify_round_trip(const ParsedStream& original,
                                ByteView            output) noexcept
{
    ::mp3packer::core::reset_verify_mismatch();
    // Verification must be STRICT and independent of the input
    // tolerance settings: a tolerant parser could repair or skip a
    // frame the packer just corrupted, hiding the bug.
    ParseConfig vcfg = cfg_.parse;
    vcfg.tolerate_bad_frames = false;
    vcfg.repair_part2_3      = false;
    // Only check CRC when we actually recomputed it; preserving a
    // stale source CRC is a legitimate library configuration.
    vcfg.verify_crc          = cfg_.packer.recompute_crc;
    vcfg.decode_huffman      = true;
    Mp3Parser vparser{vcfg};
auto reparsed_rc = vparser.parse(output);
if (!reparsed_rc.has_value()) {
return std::unexpected(OptimizeError::ParseFailed);
}
const ParsedStream& reparsed = *reparsed_rc;

    MP3PACKER_VERIFY_NE_CTX(reparsed.frames.size(), original.frames.size(), ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex);

    for (std::size_t i = 0; i < original.frames.size(); ++i) {
        const DecodedFrame& a = original.frames[i];
        const DecodedFrame& b = reparsed.frames[i];

        MP3PACKER_VERIFY_NE_CTX(a.header.version, b.header.version, i, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(a.header.mode, b.header.mode, i, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex);

        // Audio-critical header bits: mode_ext carries the MS-stereo flag
        // for joint stereo, emphasis selects the decoder's de-emphasis
        // filter, and the flag bits belong to the lossless contract.
#define MP3PACKER_VERIFY_HDR(F)                                               \
        MP3PACKER_VERIFY_NE_CTX(a.header.F, b.header.F, i,                    \
            ::mp3packer::core::kNoVerifyIndex,                                \
            ::mp3packer::core::kNoVerifyIndex,                                \
            ::mp3packer::core::kNoVerifyIndex)
        MP3PACKER_VERIFY_HDR(layer);
        MP3PACKER_VERIFY_HDR(samplerate_idx);
        MP3PACKER_VERIFY_HDR(mode_ext);
        MP3PACKER_VERIFY_HDR(emphasis);
        MP3PACKER_VERIFY_HDR(copyright);
        MP3PACKER_VERIFY_HDR(original);
        MP3PACKER_VERIFY_HDR(is_private);
#undef MP3PACKER_VERIFY_HDR
        // scfsi must survive — it is not touched by any optimization stage.
        MP3PACKER_VERIFY_NE_CTX(a.side_info.scfsi[0], b.side_info.scfsi[0], i, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(a.side_info.scfsi[1], b.side_info.scfsi[1], i, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex);
        MP3PACKER_VERIFY_COND_CTX(b.side_info.main_data_begin > max_main_data_begin(b.header.version), i, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex, ::mp3packer::core::kNoVerifyIndex);

        for (usize gr = 0; gr < a.header.granules(); ++gr) {
            for (usize ch = 0; ch < a.header.channels(); ++ch) {
                // ---- side-info fields that MUST survive recompression ----
                const auto& sa = a.side_info.gr_ch[gr][ch];
                const auto& sb = b.side_info.gr_ch[gr][ch];

                MP3PACKER_VERIFY_NE_CTX(sa.window_switching, sb.window_switching, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.block_type, sb.block_type, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.mixed_block_flag, sb.mixed_block_flag, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.global_gain, sb.global_gain, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.scalefac_compress, sb.scalefac_compress, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.big_values, sb.big_values, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.subblock_gain, sb.subblock_gain, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.preflag, sb.preflag, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.scalefac_scale, sb.scalefac_scale, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.region0_count, sb.region0_count, i, gr, ch, ::mp3packer::core::kNoVerifyIndex); MP3PACKER_VERIFY_NE_CTX(sa.region1_count, sb.region1_count, i, gr, ch, ::mp3packer::core::kNoVerifyIndex);

                // ---- big_values -----------------------------------------
                const auto a_bv = a.big_values_view(gr, ch);
            const auto b_bv = b.big_values_view(gr, ch);
            MP3PACKER_VERIFY_NE_CTX(a_bv.size(), b_bv.size(), i, gr, ch, ::mp3packer::core::kNoVerifyIndex);
                for (std::size_t k = 0; k < a_bv.size(); ++k) {
                if (a_bv[k] != b_bv[k]) dump_bv_context(a, b, i, gr, ch, k);

                MP3PACKER_VERIFY_NE_CTX(a_bv[k], b_bv[k], i, gr, ch, k);
                }

                // ---- count1 ---------------------------------------------
                const auto a_c1 = a.count1_view(gr, ch);
            const auto b_c1 = b.count1_view(gr, ch);
            MP3PACKER_VERIFY_NE_CTX(a_c1.size(), b_c1.size(), i, gr, ch, ::mp3packer::core::kNoVerifyIndex);
                for (std::size_t k = 0; k < a_c1.size(); ++k) {
                MP3PACKER_VERIFY_NE_CTX(a_c1[k], b_c1[k], i, gr, ch, k);
                }

                // ---- raw scalefactor bits -------------------------------
                const auto a_sf = a.scalefac_bits_view(gr, ch);
            const auto b_sf = b.scalefac_bits_view(gr, ch);
            MP3PACKER_VERIFY_NE_CTX(a_sf.size(), b_sf.size(), i, gr, ch, ::mp3packer::core::kNoVerifyIndex);
                for (std::size_t k = 0; k < a_sf.size(); ++k) {
                MP3PACKER_VERIFY_NE_CTX(a_sf[k], b_sf[k], i, gr, ch, k);
                }

                // ---- scalefactor bit count ------------------------------
                MP3PACKER_VERIFY_NE_CTX(a.scalefac_bit_count[gr][ch], b.scalefac_bit_count[gr][ch], i, gr, ch, ::mp3packer::core::kNoVerifyIndex);

                // ---- decoded scalefactor values -------------------------
                {
                    const auto& sfa = a.scalefactors[gr][ch];
                    const auto& sfb = b.scalefactors[gr][ch];
                    MP3PACKER_VERIFY_NE_CTX(sfa.count, sfb.count, i, gr, ch, ::mp3packer::core::kNoVerifyIndex);
                    for (u8 k = 0; k < sfa.count; ++k) {
                        MP3PACKER_VERIFY_NE_CTX(sfa.values[k], sfb.values[k], i, gr, ch, k);
                    }
                }
            }
        }
    }
    return {};
}

} // namespace mp3packer::core