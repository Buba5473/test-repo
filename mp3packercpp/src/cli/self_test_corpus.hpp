// ============================================================================
//  mp3packercpp — synthetic MP3 corpus for the built-in self-test
//  ---------------------------------------------------------------------------
//  TEST SUPPORT. Not part of the optimization pipeline.
//
//  Independence contract
//  ---------------------
//  Frames are assembled from raw bits using a LOCAL bit writer, a LOCAL ISO
//  frame-size formula and a LOCAL CRC-16 reference loop. They are deliberately
//  NOT built through core::FramePacker / core::BitWriter: a round-trip that
//  generates its input with the very code under test cannot detect a matching
//  bug on both sides. Tier 0 of the self-test cross-checks these independent
//  implementations against the production ones, which turns the intentional
//  duplication into an equivalence test rather than a maintenance hazard.
//
//  Huffman codewords ARE read from core::get_huffman_table(): that data is
//  pinned independently by Tier 0 (Kraft equality, prefix-freeness and ISO
//  known-answer vectors), so emitting with it does not weaken the corpus.
//
//  Reproducibility
//  ---------------
//  xorshift32 + modulo, not std::mt19937 + uniform_int_distribution: the
//  latter's mapping is implementation-defined and would make --seed produce
//  different corpora on libstdc++ vs libc++ vs MSVC STL.
//
//  Coverage boundary (honest)
//  --------------------------
//  Every generated frame is self-contained (main_data_begin = 0), so the
//  corpus exercises parse -> recompress -> shrink -> pack -> tags -> modes.
//  Reservoir BORROW arithmetic is covered by Tier 0 directly on FrameInput
//  arrays; real-encoder reservoir layouts remain the job of scripts/*.sh.
//
//  License: MIT
// ============================================================================
#ifndef MP3PACKER_CLI_SELF_TEST_CORPUS_HPP
#define MP3PACKER_CLI_SELF_TEST_CORPUS_HPP

#include "core/huffman.hpp"
#include "core/mpeg_tables.hpp"
#include "core/types.hpp"
#include <algorithm>
#include <cstddef>
#include <vector>

namespace mp3packer::cli::selftest {

using mp3packer::u8;
using mp3packer::u16;
using mp3packer::u32;
using mp3packer::usize;
using mp3packer::core::ChannelMode;
using mp3packer::core::MpegVersion;

// ---------------------------------------------------------------------------
//  Deterministic PRNG (portable across standard libraries)
// ---------------------------------------------------------------------------
struct Rng {
    u32 s;
    explicit Rng(u32 seed) noexcept : s(seed ? seed : 1u) {}
    u32 next() noexcept {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return s;
    }
    /// Deterministic, NOT uniform: modulo is biased toward small values
    /// for non-power-of-two n. Reproducibility across STLs is the goal.
    u32 below(u32 n) noexcept { return n ? next() % n : 0u; }
};

// ---------------------------------------------------------------------------
//  Independent MSB-first bit writer
// ---------------------------------------------------------------------------
class RawBits {
public:
    explicit RawBits(usize reserve_bytes = 512) { b_.assign(reserve_bytes, 0); }
    void put(u32 v, u32 n) {
        for (u32 i = n; i-- > 0;) {
            if ((pos_ >> 3) >= b_.size()) b_.push_back(0);
            if ((v >> i) & 1u) {
                b_[pos_ >> 3] |= static_cast<u8>(0x80u >> (pos_ & 7u));
            }
            ++pos_;
        }
    }
    [[nodiscard]] usize bits() const noexcept { return pos_; }
    [[nodiscard]] std::vector<u8> take() const {
        return std::vector<u8>(
            b_.begin(),
            b_.begin() + static_cast<std::ptrdiff_t>((pos_ + 7) / 8));
    }
private:
    std::vector<u8> b_;
    usize pos_{0};
};

// ---------------------------------------------------------------------------
//  ISO/IEC 11172-3 §2.4.1.4 reference CRC-16 (bit-by-bit, no table)
// ---------------------------------------------------------------------------
[[nodiscard]] inline u16
crc16_reference(u16 crc, const u8* p, usize n) noexcept
{
    for (usize i = 0; i < n; ++i) {
        crc ^= static_cast<u16>(static_cast<u16>(p[i]) << 8);
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t shifted = static_cast<std::uint32_t>(crc) << 1;
            crc = (crc & 0x8000u)
                ? static_cast<u16>(shifted ^ 0x8005u)
                : static_cast<u16>(shifted);
        }
    }
    return crc;
}

// ---------------------------------------------------------------------------
//  Frame specification
// ---------------------------------------------------------------------------
struct FrameSpec {
    MpegVersion version{MpegVersion::Mpeg1};
    ChannelMode mode{ChannelMode::Stereo};
    // Audio-critical header bits. mode_ext carries MS-stereo / intensity
    // stereo for JointStereo; emphasis 2 is RESERVED and must never be
    // emitted (make_frame() rejects it, mirroring FrameHeader::from_u32).
    u8   mode_ext{0};
    u8   emphasis{0};          // 0 none | 1 50/15 ms | 3 CCIT J.17
    bool copyright{false};
    bool original{true};
    bool is_private{false};
    u8  bitrate_idx{9};        // 128 kbps (MPEG-1)
    u8  samplerate_idx{0};
    bool padding{false};
    bool has_crc{false};
    u8  block_kind{0};         // 0 = long, 1 = short, 2 = mixed
    u8  table{1};
    u8  table_b{1};
    u16 big_values{32};        // pairs; <= 78 for long blocks (see below)
    u16 count1_quads{0};
    bool count1_b{false};
    u16 scalefac_compress{5};  // MPEG-1: 0 or 5; LSF: 0 or 5
    u8  global_gain{100};
    u32 seed{1};
};

[[nodiscard]] inline u32 kbps_of(const FrameSpec& s) noexcept {
    return mp3packer::core::mpeg_tables::bitrate_kbps(s.version, s.bitrate_idx);
}
[[nodiscard]] inline u32 sr_of(const FrameSpec& s) noexcept {
    return mp3packer::core::mpeg_tables::sample_rate_hz(s.version, s.samplerate_idx);
}

// Independent ISO frame-size formula (Tier 0 compares it to FrameHeader).
[[nodiscard]] inline u32 frame_bytes_of(const FrameSpec& s) noexcept {
    const u32 mult = (s.version == MpegVersion::Mpeg1) ? 144u : 72u;
    const u32 br = kbps_of(s), sr = sr_of(s);
    if (br == 0 || sr == 0) return 0;
    return (mult * br * 1000u) / sr + (s.padding ? 1u : 0u);
}
[[nodiscard]] inline u32 side_info_bytes_of(const FrameSpec& s) noexcept {
    const bool mono = (s.mode == ChannelMode::Mono);
    if (s.version == MpegVersion::Mpeg1) return mono ? 17u : 32u;
    return mono ? 9u : 17u;
}

// Scalefactor bit count for the two scalefac_compress values we emit.
//   MPEG-1 idx 0 -> slen1=slen2=0 ; idx 5 -> slen1=slen2=1, slen3=slen4=0
//   LSF    sfc 0 -> all zero      ; sfc 5 -> s0=s1=s3=0, s2=1
// Every active slen is 1 bit, so the payload writes one bit per scalefactor.
[[nodiscard]] inline u32 sf_bits_of(const FrameSpec& s) noexcept {
    if (s.scalefac_compress == 0) return 0;
    if (s.version == MpegVersion::Mpeg1) {
        if (s.block_kind == 0) return 22u;  // 21 bands + sfb21
        if (s.block_kind == 1) return 33u;  // 11 nonzero bands x 3 windows
        return 26u;                         // 2 long + 8 x 3 windows
    }
    return (s.block_kind == 0) ? 5u : 6u;
}

// ---------------------------------------------------------------------------
//  Payload emission
// ---------------------------------------------------------------------------
inline void put_pairs(RawBits& out, u8 table_index, u32 count,
                      u32 max_mag, Rng& rng)
{
    if (count == 0) return;
    const auto& t = mp3packer::core::get_huffman_table(table_index);
    if (t.encode.empty()) return;
    const u32 stride = static_cast<u32>(t.max_y) + 1u;
    const u32 ext = t.linbits ? ((1u << t.linbits) - 1u) : 0u;
    const u32 lim_x = static_cast<u32>(t.max_x) + ext;
    const u32 lim_y = static_cast<u32>(t.max_y) + ext;
    for (u32 i = 0; i < count; ++i) {
        u32 ax = std::min(rng.below(max_mag + 1u), lim_x);
        u32 ay = std::min(rng.below(max_mag + 1u), lim_y);
        const u32 cx = std::min(ax, static_cast<u32>(t.max_x));
        const u32 cy = std::min(ay, static_cast<u32>(t.max_y));
        const auto& e = t.encode[cx * stride + cy];
        if (e.length == 0) { ax = 0; ay = 0; }
        const auto& enc = (e.length != 0) ? e : t.encode[0];
        out.put(enc.code, enc.length);
        if (t.linbits && ax >= t.max_x) out.put(ax - t.max_x, t.linbits);
        if (ax != 0) out.put(rng.below(2), 1);
        if (t.linbits && ay >= t.max_y) out.put(ay - t.max_y, t.linbits);
        if (ay != 0) out.put(rng.below(2), 1);
    }
}

inline void put_quads(RawBits& out, bool use_b, u32 count, Rng& rng)
{
    if (count == 0) return;
    const auto& t = mp3packer::core::get_huffman_table(
        use_b ? mp3packer::core::kCount1TableB
              : mp3packer::core::kCount1TableA);
    for (u32 i = 0; i < count; ++i) {
        const u32 mag = rng.below(16);
        const auto& e = t.encode[mag];
        out.put(e.code, e.length);
        for (u32 k = 4; k-- > 0;) {
            if ((mag >> k) & 1u) out.put(rng.below(2), 1);
        }
    }
}

// ---------------------------------------------------------------------------
//  Frame assembly
// ---------------------------------------------------------------------------
//  Region split is rate-independent by construction:
//    * long blocks: region0_count = 15, region1_count = 0 -> region 0 starts
//      at sfb[16] (>= 156 coefficients on every layout), so big_values <= 78
//      pairs always land in region 0 with a single table.
//    * short/mixed: window_switching fixes the boundaries at 36 / 576, i.e.
//      18 pairs in region 0 and up to 270 in region 1, on every sample rate.
[[nodiscard]] inline std::vector<u8> make_frame(const FrameSpec& s)
{
    // Reserved emphasis (2) is not a legal header; refuse to emit it so the
    // corpus can never "verify" a frame no decoder would accept.
    if ((s.emphasis & 3u) == 2u) return {};
    const u32 gr_n = (s.version == MpegVersion::Mpeg1) ? 2u : 1u;
    const u32 ch_n = (s.mode == ChannelMode::Mono) ? 1u : 2u;
    const u32 fb   = frame_bytes_of(s);
    const u32 si   = side_info_bytes_of(s);
    const u32 crc  = s.has_crc ? 2u : 0u;
    const u32 overhead = 4u + crc + si;
    if (fb <= overhead) return {};
    const u32 main_cap = fb - overhead;

    const bool ws = (s.block_kind != 0);
    const u32 bv0 = ws ? std::min<u32>(s.big_values, 18u)
                       : std::min<u32>(s.big_values, 78u);
    const u32 bv1 = ws && s.big_values > 18u
                  ? static_cast<u32>(s.big_values) - 18u : 0u;
    const u32 sf = sf_bits_of(s);

    // Escape-heavy tables need a small magnitude cap to stay inside the slot.
    const auto& t0 = mp3packer::core::get_huffman_table(s.table);
    const u32 mag = t0.linbits ? (static_cast<u32>(t0.max_x)
                                  + ((1u << t0.linbits) - 1u))
                               : static_cast<u32>(t0.max_x);

    Rng rng{s.seed};
    RawBits md{main_cap + 64u};
    u16 part23[2][2] = {};
    for (u32 gr = 0; gr < gr_n; ++gr) {
        for (u32 ch = 0; ch < ch_n; ++ch) {
            const usize start = md.bits();
            for (u32 i = 0; i < sf; ++i) md.put(rng.below(2), 1);
            put_pairs(md, s.table,   bv0, mag, rng);
            put_pairs(md, s.table_b, bv1, mag, rng);
            put_quads(md, s.count1_b, s.count1_quads, rng);
            const usize n = md.bits() - start;
            if (n > 4095u) return {};
            part23[gr][ch] = static_cast<u16>(n);
        }
    }
    if ((md.bits() + 7u) / 8u > main_cap) return {};

    RawBits sib{si + 8u};
    const bool mpeg1 = (s.version == MpegVersion::Mpeg1);
    sib.put(0, mpeg1 ? 9u : 8u);                       // main_data_begin = 0
    sib.put(0, mpeg1 ? (ch_n == 1 ? 5u : 3u)
                     : (ch_n == 1 ? 1u : 2u));         // private_bits
    if (mpeg1) for (u32 c = 0; c < ch_n; ++c) sib.put(0, 4);  // scfsi

    for (u32 gr = 0; gr < gr_n; ++gr) {
        for (u32 ch = 0; ch < ch_n; ++ch) {
            sib.put(part23[gr][ch], 12);
            sib.put(s.big_values, 9);
            sib.put(s.global_gain, 8);
            sib.put(s.scalefac_compress, mpeg1 ? 4u : 9u);
            sib.put(ws ? 1u : 0u, 1);
            if (ws) {
                sib.put(2, 2);                              // block_type
                sib.put(s.block_kind == 2 ? 1u : 0u, 1);    // mixed_block
                sib.put(s.table, 5);
                sib.put(s.table_b, 5);
                for (int i = 0; i < 3; ++i) sib.put(0, 3);  // subblock_gain
            } else {
                sib.put(s.table, 5);
                sib.put(s.table_b, 5);
                sib.put(0, 5);
                sib.put(15, 4);                             // region0_count
                sib.put(0, 3);                              // region1_count
            }
            if (mpeg1) sib.put(0, 1);                       // preflag
            sib.put(0, 1);                                  // scalefac_scale
            sib.put(s.count1_b ? 1u : 0u, 1);
        }
    }

    std::vector<u8> out(fb, 0);
    const u32 word = 0xFFE00000u
        | (static_cast<u32>(mpeg1 ? 3 : 2) << 19)
        | (1u << 17)                                   // Layer III
        | ((s.has_crc ? 0u : 1u) << 16)
        | (static_cast<u32>(s.bitrate_idx) << 12)
        | (static_cast<u32>(s.samplerate_idx) << 10)
        | ((s.padding ? 1u : 0u) << 9)
        | ((s.is_private ? 1u : 0u) << 8)
        | (static_cast<u32>(s.mode) << 6)
        | ((static_cast<u32>(s.mode_ext) & 3u) << 4)
        | ((s.copyright ? 1u : 0u) << 3)
        | ((s.original ? 1u : 0u) << 2)
        | (static_cast<u32>(s.emphasis) & 3u);
    out[0] = static_cast<u8>(word >> 24);
    out[1] = static_cast<u8>(word >> 16);
    out[2] = static_cast<u8>(word >> 8);
    out[3] = static_cast<u8>(word);

    const auto side = sib.take();
    std::copy(side.begin(), side.end(), out.begin() + 4 + crc);
    const auto payload = md.take();
    std::copy(payload.begin(), payload.end(), out.begin() + overhead);

    if (s.has_crc) {
        u8 buf[2 + 32];
        buf[0] = out[2];
        buf[1] = out[3];
        for (u32 i = 0; i < si && i < 32u; ++i) buf[2 + i] = out[6 + i];
        const u16 c = crc16_reference(0xFFFFu, buf, 2u + si);
        out[4] = static_cast<u8>(c >> 8);
        out[5] = static_cast<u8>(c);
    }
    return out;
}

// ---------------------------------------------------------------------------
//  Stream assembly
// ---------------------------------------------------------------------------
[[nodiscard]] inline std::vector<u8>
make_stream(const std::vector<FrameSpec>& specs)
{
    std::vector<u8> out;
    for (const auto& s : specs) {
        const auto f = make_frame(s);
        if (f.empty()) return {};
        out.insert(out.end(), f.begin(), f.end());
    }
    return out;
}

// ID3v2 header with a syncsafe size, body filled with a harmless pattern.
[[nodiscard]] inline std::vector<u8> id3v2_prefix(u32 body_bytes)
{
    std::vector<u8> v(10u + body_bytes, 0);
    v[0] = 'I'; v[1] = 'D'; v[2] = '3';
    v[3] = 3; v[4] = 0; v[5] = 0;
    v[6] = static_cast<u8>((body_bytes >> 21) & 0x7Fu);
    v[7] = static_cast<u8>((body_bytes >> 14) & 0x7Fu);
    v[8] = static_cast<u8>((body_bytes >> 7) & 0x7Fu);
    v[9] = static_cast<u8>(body_bytes & 0x7Fu);
    for (u32 i = 0; i < body_bytes; ++i) v[10u + i] = static_cast<u8>(i & 0x7Fu);
    return v;
}

[[nodiscard]] inline std::vector<u8> id3v1_trailer()
{
    std::vector<u8> v(128u, 0);
    v[0] = 'T'; v[1] = 'A'; v[2] = 'G';
    for (usize i = 3; i < 33; ++i) v[i] = static_cast<u8>('a' + (i % 26));
    return v;
}

[[nodiscard]] inline std::vector<u8> apev2_trailer()
{
    // One valid APEv2 item ("T"="X", 11 bytes) + a 32-byte footer.
    // Per spec the footer `size` field counts items + footer (= 43).
    std::vector<u8> v;
    v.insert(v.end(), {0, 0, 0, 1});            // item value size = 1
    v.insert(v.end(), {0, 0, 0, 0});            // item flags = 0
    v.push_back(static_cast<u8>('T')); v.push_back(0);  // key "T\0"
    v.push_back(static_cast<u8>('X'));          // value
    const u32 tag_size = static_cast<u32>(v.size() + 32u);
    const usize f = v.size();
    v.resize(f + 32u, 0);
    const char* magic = "APETAGEX";
    for (u32 i = 0; i < 8; ++i) v[f + i] = static_cast<u8>(magic[i]);
    v[f + 10] = 0x07; v[f + 11] = 0xD0;         // version 2000
    v[f + 12] = static_cast<u8>(tag_size >> 24);
    v[f + 13] = static_cast<u8>(tag_size >> 16);
    v[f + 14] = static_cast<u8>(tag_size >> 8);
    v[f + 15] = static_cast<u8>(tag_size);
    v[f + 19] = 1;                              // item count = 1
    return v;
}

/// One XING/VBRI metadata frame decodes to a full silence frame in
/// minimp3 (external decoders skip it). When the two PCM vectors differ
/// by exactly N whole frames and that block is verifiably all-zero on
/// the longer side, drop it so PCM identity compares AUDIO only.
/// No-op otherwise: a real divergence still fails loudly.
inline void drop_metadata_silence(std::vector<std::int16_t>& a,
                                  std::vector<std::int16_t>& b,
                                  int sample_rate, int channels) noexcept
{
    // Defensive guards: prevent division by zero or wild shifts on
    // corrupted decoder output (which previously caused SEGFAULTs in
    // the Golden test when minimp3 returned garbage sample_rate/channels).
    if (sample_rate <= 0 || sample_rate > 96000) return;
    if (channels <= 0 || channels > 8) return;
    if (a.empty() || b.empty()) return;

    const std::size_t spf = (sample_rate > 0 && sample_rate <= 24000)
        ? 576u : 1152u;
    const std::size_t ch = static_cast<std::size_t>(channels);
    const std::size_t frame_samples = spf * ch;
    if (frame_samples == 0 || a.size() == b.size()) return;
    std::vector<std::int16_t>& big = (a.size() > b.size()) ? a : b;
    const std::size_t extra = (a.size() > b.size())
        ? a.size() - b.size() : b.size() - a.size();
    if (extra % frame_samples != 0 || big.size() < extra) return;
    auto all_zero = [&](std::size_t from, std::size_t to) noexcept {
        for (std::size_t i = from; i < to; ++i)
            if (big[i] != 0) return false;
        return true;
    };
    const auto extra_off = static_cast<std::ptrdiff_t>(extra);
    if (all_zero(0, extra)) big.erase(big.begin(), big.begin() + extra_off);
    else if (all_zero(big.size() - extra, big.size()))
        big.resize(big.size() - extra);
}
} // namespace mp3packer::cli::selftest
#endif // MP3PACKER_CLI_SELF_TEST_CORPUS_HPP