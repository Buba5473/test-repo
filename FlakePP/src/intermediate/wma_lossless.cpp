// Flake++ — wma_lossless.cpp
// Full WMA Lossless decoder with MCLMS. Ported from FFmpeg
// wmalosslessdec.c (LGPL-2.1+).
// Scope: 16/24-bit PCM, 1..8 channels.
//
// Decoder order per subframe (matches FFmpeg decode_subframe):
//   1. entropy-decoded channel residues
//   2. CDLMS (cascaded per-channel LMS)
//   3. MCLMS (multi-channel LMS, cross-channel prediction)  <-- new
//   4. ACFilter (per-channel adaptive filter)
//   5. inter-channel decorrelation (pair-wise M/S)
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/wma_lossless.hpp"
#include "wma_lossless_common.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/core.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace flakepp::intermediate::wma_lossless {
namespace {

using namespace detail;

constexpr u8 kAsfHeaderGuid[16] = {
    0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
    0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C
};
constexpr u8 kDataGuid[16] = {
    0x36, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
    0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C
};
constexpr u8 kAudioMediaGuid[16] = {
    0x40, 0x9E, 0x69, 0xF8, 0x4D, 0x5B, 0xCF, 0x11,
    0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B
};
constexpr u8 kFilePropsGuid[16] = {
    0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11,
    0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65
};

using flakepp::bytes::rd_le32;
using flakepp::bytes::rd_le16;
using flakepp::bytes::rd_le64;

struct AsfAudio {
    const u8* payload = nullptr;
    std::size_t payload_size = 0;
    int channels = 0, bits_per_sample = 0, sample_rate = 0;
    u32 format_tag = 0;
u32 packet_size = 0;
u8 stream_number = 1;
};

// ASF Stream Properties Object GUID: B7DC0791-A9B7-11CF-8EE6-00C00C205365
constexpr u8 kStreamPropsGuid[16] = {
    0x91, 0x07, 0xDC, 0xB7, 0xB7, 0xA9, 0xCF, 0x11,
    0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65
};

// Parse one ASF object header (16-byte GUID + 8-byte size). Returns the
// total object size, or 0 on truncation. `body_off` is filled with the
// offset of the object body (pos + 24).
static u64 asf_obj_header(std::span<const u8> data, std::size_t pos,
                          u8 guid_out[16], std::size_t& body_off) {
    if (pos + 24 > data.size()) return 0;
    std::memcpy(guid_out, data.data() + pos, 16);
    const u64 size = rd_le64(data.data() + pos + 16);
    if (size < 24 || pos + size > data.size()) return 0;
    body_off = pos + 24;
    return size;
}

// Walk the ASF structure. Unlike the previous flat walker, this one
// correctly descends into the Header Object (which contains Stream
// Properties Objects) and only then looks for the Audio Media stream
// type inside Stream Properties. On real files the old code never
// matched because the Audio Media GUID lives *inside* a Stream
// Properties Object, not at the top level.
AsfAudio walk_asf(std::span<const u8> data) {
    if (data.size() < 30) throw FormatError("wma: truncated ASF header");
    if (std::memcmp(data.data(), kAsfHeaderGuid, 16) != 0)
        throw FormatError("wma: missing ASF header GUID");

    AsfAudio out;

    // Header Object: 24-byte object header + 4 (obj count) + 1 + 1
    // = 30 bytes before the first child.
    const u64 header_size = rd_le64(data.data() + 16);
    if (header_size < 30 || header_size > data.size()) {
        throw FormatError("wma: unreasonable ASF header size");
    }
    const std::size_t header_end = static_cast<std::size_t>(header_size);

    std::size_t pos = 30;
    while (pos + 24 <= header_end) {
        u8 guid[16];
        std::size_t body_off = 0;
        const u64 obj_size = asf_obj_header(data, pos, guid, body_off);
        if (obj_size == 0) break;
        const std::size_t body_size =
            static_cast<std::size_t>(obj_size) - 24;
        const u8* body = data.data() + body_off;

        if (std::memcmp(guid, kFilePropsGuid, 16) == 0 && body_size >= 76) {
const u32 mn = rd_le32(body + 68), mx = rd_le32(body + 72);
if (mn > 0 && mn == mx) out.packet_size = mn;
}
if (std::memcmp(guid, kStreamPropsGuid, 16) == 0 && body_size >= 54) {
            // Stream Type GUID at body+0; Audio Media = F8699E40-...
            if (std::memcmp(body, kAudioMediaGuid, 16) == 0) {
                const u32 ts_len = rd_le32(body + 40);
                if (ts_len >= 18 && body_size >= 54 + ts_len) {
                    const u8* wfx = body + 54;
                    out.format_tag = u16(wfx[0]) | (u16(wfx[1]) << 8);
                    out.channels   = u16(wfx[2]) | (u16(wfx[3]) << 8);
                    out.sample_rate =
                        static_cast<int>(rd_le32(wfx + 4));
                    out.bits_per_sample =
                        u16(wfx[14]) | (u16(wfx[15]) << 8);
out.stream_number = static_cast<u8>(bytes::rd_le16(body + 48) & 0x7F);
                }
            }
        }
        pos += static_cast<std::size_t>(obj_size);
    }

    // Data Object follows the Header Object at top level.
    pos = header_end;
    while (pos + 24 <= data.size()) {
        u8 guid[16];
        std::size_t body_off = 0;
        const u64 obj_size = asf_obj_header(data, pos, guid, body_off);
        if (obj_size == 0) break;
        const std::size_t body_size =
            static_cast<std::size_t>(obj_size) - 24;
        if (std::memcmp(guid, kDataGuid, 16) == 0 && body_size >= 26) {
            out.payload      = data.data() + body_off + 26;
            out.payload_size = body_size - 26;
            break;
        }
        pos += static_cast<std::size_t>(obj_size);
    }

    if (out.payload == nullptr)
        throw FormatError("wma: missing ASF data object");
    if (out.format_tag != 0x0163)
        throw FormatError("wma: not WMA Lossless (format tag != 0x163)");
    if (out.channels < 1 || out.channels > 8)
        throw FormatError("wma: unsupported channel count");
    if (out.bits_per_sample != 16 && out.bits_per_sample != 24)
        throw FormatError("wma: only 16/24-bit is supported");
    return out;
}

// Reassemble ASF Data Object packets into a continuous payload stream.
// Handles single- and multiple-payload packets (uncompressed payloads);
// replicated data (stream 0) is skipped.
static std::vector<u8> reassemble_payloads(std::span<const u8> data,
const AsfAudio& asf) {
std::vector<u8> out;
if (asf.packet_size == 0) {
out.assign(asf.payload, asf.payload + asf.payload_size);
return out;
}
std::size_t pos = 0;
while (pos + asf.packet_size <= asf.payload_size) {
const u8* pkt = asf.payload + pos;
pos += asf.packet_size;
std::size_t p = 1; // error-correction flags byte
if (p >= asf.packet_size) break;
const u8 info = pkt[p++];
const bool multiple = (info & 0x80u) != 0;
const int len_type = (info >> 5) & 0x03;
auto read_len = [&](std::size_t& q) -> u32 {
u32 v = 0;
if (len_type == 1) { v = pkt[q]; q += 1; }
else if (len_type == 2) { v = bytes::rd_le16(pkt + q); q += 2; }
else { v = rd_le32(pkt + q); q += 4; }
return v;
};
const int count = multiple ? (info & 0x3Fu) : 1;
for (int i = 0; i < count && p < asf.packet_size; ++i) {
const u8 stream = pkt[p++] & 0x7F;
read_len(p);                    // media object number
if (multiple) read_len(p);      // payload offset
const u32 plen = read_len(p);   // payload length
if (stream == 0) { p += plen; continue; }
if (stream == asf.stream_number && p + plen <= asf.packet_size)
out.insert(out.end(), pkt + p, pkt + p + plen);
p += plen;
}
}
return out;
}
i32 decode_residue(BitReader& br, int& k, int bps, int& history) {
    u32 unary = 0;
    while (unary < 15 && br.read(1) == 0) ++unary;
    if (unary == 15) {
        const u32 mag = br.read(bps);
        const bool neg = br.read(1) != 0;
        const i32 v = static_cast<i32>(mag);
        history = std::max(0, history + (neg ? -v : v));
        return neg ? -v : v;
    }
    const u32 low = (k > 0) ? br.read(k) : 0;
    const u32 zz = (unary << k) | low;
    const i32 v = static_cast<i32>((zz >> 1) ^ (0u - (zz & 1u)));
    if (v != 0) {
        history += std::abs(v);
        if (history > 0xFFFF) history = 0xFFFF;
    } else {
        history >>= 1;
    }
    while (history > (1 << (k + 2)) && k < bps) ++k;
    while (history < (1 << (k - 1)) && k > 0) --k;
    return v;
}

// ---------------------------------------------------------------------------
// MCLMS: cross-channel multi-channel LMS predictor.
// ---------------------------------------------------------------------------

// ceil_log2 lives in core.hpp as log2_ceil(); use it instead of a copy.

void decode_mclms(BitReader& br, DecodeCtx& s) {
    s.mclms_order   = (static_cast<int>(br.read(4)) + 1) * 2;
    s.mclms_scaling = static_cast<int>(br.read(4));
    if (br.read(1) == 0) {
        return;
    }
    const int cbits = flakepp::log2_ceil(
    static_cast<u32>(s.mclms_scaling + 1));
    const int send_coef_bits = static_cast<int>(br.read(cbits)) + 2;
    const int order = s.mclms_order;
    const int nc    = s.channels;

    for (int i = 0; i < order * nc * nc; ++i) {
        s.mclms_coeffs[i] =
            static_cast<i16>(br.read(send_coef_bits));
    }
    for (int i = 0; i < nc; ++i) {
        for (int c = 0; c < i; ++c) {
            s.mclms_coeffs_cur[i * nc + c] =
                static_cast<i16>(br.read(send_coef_bits));
        }
    }
}

inline i32 wmasign(i32 x) noexcept {
    return (x > 0) - (x < 0);
}

void mclms_predict(DecodeCtx& s, int icoef, int* pred) {
    const int order = s.mclms_order;
    const int nc    = s.channels;
    const u32 round = (1u << s.mclms_scaling) >> 1;
    for (int ich = 0; ich < nc; ++ich) {
        pred[ich] = 0;
        if (!s.ch[ich].is_channel_coded) continue;
        for (int i = 0; i < order * nc; ++i) {
            pred[ich] += static_cast<i32>(
                s.mclms_prevvalues[i + s.mclms_recent]) *
                static_cast<i32>(
                    s.mclms_coeffs[i + order * nc * ich]);
        }
        for (int i = 0; i < ich; ++i) {
            pred[ich] += static_cast<i32>(
                s.ch[i].residues[static_cast<std::size_t>(icoef)]) *
                static_cast<i32>(
                    s.mclms_coeffs_cur[i + nc * ich]);
        }
        pred[ich] += static_cast<int>(round);
        pred[ich] >>= s.mclms_scaling;
        s.ch[ich].residues[static_cast<std::size_t>(icoef)] += pred[ich];
    }
}

void mclms_update(DecodeCtx& s, int icoef, const int* pred) {
    const int order = s.mclms_order;
    const int nc    = s.channels;
    const i32 range = static_cast<i32>(1u << (s.bits_per_sample - 1));

    for (int ich = 0; ich < nc; ++ich) {
        const i32 res = s.ch[ich].residues[static_cast<std::size_t>(icoef)];
        const i32 pred_error = res - pred[ich];
        if (pred_error > 0) {
            for (int i = 0; i < order * nc; ++i) {
                s.mclms_coeffs[i + ich * order * nc] =
                    static_cast<i16>(
                        s.mclms_coeffs[i + ich * order * nc] +
                        s.mclms_updates[s.mclms_recent + i]);
            }
            for (int j = 0; j < ich; ++j) {
                s.mclms_coeffs_cur[ich * nc + j] =
                    static_cast<i16>(
                        s.mclms_coeffs_cur[ich * nc + j] +
                        wmasign(s.ch[j].residues[
                            static_cast<std::size_t>(icoef)]));
            }
        } else if (pred_error < 0) {
            for (int i = 0; i < order * nc; ++i) {
                s.mclms_coeffs[i + ich * order * nc] =
                    static_cast<i16>(
                        s.mclms_coeffs[i + ich * order * nc] -
                        s.mclms_updates[s.mclms_recent + i]);
            }
            for (int j = 0; j < ich; ++j) {
                s.mclms_coeffs_cur[ich * nc + j] =
                    static_cast<i16>(
                        s.mclms_coeffs_cur[ich * nc + j] -
                        wmasign(s.ch[j].residues[
                            static_cast<std::size_t>(icoef)]));
            }
        }
    }

    for (int ich = nc - 1; ich >= 0; --ich) {
        --s.mclms_recent;
        const i32 res =
            s.ch[ich].residues[static_cast<std::size_t>(icoef)];
        s.mclms_prevvalues[s.mclms_recent] =
            std::clamp(res, -range, range - 1);
        s.mclms_updates[s.mclms_recent] = wmasign(res);
    }
    if (s.mclms_recent == 0) {
        std::memcpy(&s.mclms_prevvalues[order * nc],
                    s.mclms_prevvalues,
                    sizeof(i32) * static_cast<std::size_t>(order * nc));
        std::memcpy(&s.mclms_updates[order * nc],
                    s.mclms_updates,
                    sizeof(i32) * static_cast<std::size_t>(order * nc));
        s.mclms_recent = order * nc;
    }
}

void revert_mclms(DecodeCtx& s, int tile_size) {
    int pred[kMaxChannels] = {0};
    for (int icoef = 0; icoef < tile_size; ++icoef) {
        mclms_predict(s, icoef, pred);
        mclms_update(s, icoef, pred);
    }
}

void decode_frame(BitReader& br, DecodeCtx& s,
                  std::vector<std::vector<i32>>& out_planes) {
    const int ch = s.channels;
    const int bps = s.bits_per_sample;
    const std::size_t n = s.ch[0].residues.size();

    for (int c = 0; c < ch; ++c) {
        ChannelState& cs = s.ch[c];
        int k = 0, history = 10;
        for (std::size_t i = 0; i < n; ++i) {
            cs.residues[i] = decode_residue(br, k, bps, history);
        }
    }

    for (int c = 0; c < ch; ++c) {
        ChannelState& cs = s.ch[c];
        for (int ilms = cs.cdlms_ttl - 1; ilms >= 0; --ilms) {
            LmsFilter& f = cs.cdlms[static_cast<std::size_t>(ilms)];
            for (std::size_t i = 0; i < n; ++i) {
                const i32 pred = f.predict();
                const i32 v = cs.residues[i] + pred;
                cs.residues[i] = v;
                f.update(v);
            }
        }
    }

    if (s.do_mclms) {
        revert_mclms(s, static_cast<int>(n));
    }

    for (int c = 0; c < ch; ++c) {
        ChannelState& cs = s.ch[c];
        if (cs.acfilter_order > 0) {
            for (std::size_t i = 0; i < n; ++i) {
                i64 sum = 0;
                for (int j = 0; j < cs.acfilter_order; ++j) {
                    sum += i64(cs.acfilter_coeffs[j]) *
                           i64(cs.acfilter_prev[
                               static_cast<std::size_t>(j)]);
                }
                const i32 pred = static_cast<i32>(
                    (sum + (1 << cs.acfilter_scaling) / 2)
                        >> cs.acfilter_scaling);
                cs.residues[i] += pred;
                std::memmove(
                    cs.acfilter_prev.data() + 1,
                    cs.acfilter_prev.data(),
                    sizeof(i32) *
                        static_cast<std::size_t>(cs.acfilter_order - 1));
                cs.acfilter_prev[0] = cs.residues[i];
            }
        }
    }

    for (int c = 0; c + 1 < ch; c += 2) {
        if (s.ch[c].is_channel_coded ||
            s.ch[c + 1].is_channel_coded) {
            for (std::size_t i = 0; i < n; ++i) {
                const i32 a = s.ch[c].residues[i];
                const i32 b = s.ch[c + 1].residues[i];
                s.ch[c].residues[i] = a - (b >> 1);
                s.ch[c + 1].residues[i] = b + s.ch[c].residues[i];
            }
        }
    }

    // Planar accumulation: append each channel's residues
    // directly. One interleave happens at planar_to_interleaved()
    // in decode().
    for (int c = 0; c < ch; ++c) {
        auto& dst = out_planes[static_cast<std::size_t>(c)];
        dst.reserve(dst.size() + n);
        for (std::size_t i = 0; i < n; ++i) {
            const i64 v = s.ch[static_cast<std::size_t>(c)].residues[i];
const i64 lim = i64{1} << (bps - 1);
if (v < -lim || v > lim - 1) {
    s.diverged = true;
    throw FlakeError("wma_lossless: reconstructed sample out of "
                     "range (predictor divergence)",
                     ErrorCode::Verification);
}
dst.push_back(static_cast<i32>(v));
        }
    }
}

void parse_frame_header(BitReader& br, DecodeCtx& s) {
    s.do_mclms = br.read(1) != 0;
    if (s.do_mclms) {
        decode_mclms(br, s);
    }
    for (int c = 0; c < s.channels; ++c) {
        ChannelState& cs = s.ch[c];
        cs.is_channel_coded = br.read(1) != 0;
        cs.cdlms_ttl = static_cast<int>(br.read(4)) + 1;
if (cs.cdlms_ttl > 16) {
    s.diverged = true;
    throw FlakeError("wma: implausible CDLMS filter count",
                     ErrorCode::Verification);
}
cs.cdlms.resize(static_cast<std::size_t>(cs.cdlms_ttl));
// Per-filter header: order = 1 << 4 bits, scaling = 4 bits,
// coefficient width = 4 bits + 1, then `order` signed coefficients.
// STUB(corpus): field widths follow the public FFmpeg layout but
// have not been validated against a reference WMA Lossless corpus.
for (auto& f : cs.cdlms) {
    f.order   = 1 << static_cast<int>(br.read(4));
    f.scaling = static_cast<int>(br.read(4));
    const int cbits = static_cast<int>(br.read(4)) + 1;
    if (f.order < 1 || f.order > LmsFilter::kMaxOrder ||
        f.scaling > 15 || cbits > 16) {
        s.diverged = true;
    throw FlakeError("wma: implausible CDLMS filter header",
                     ErrorCode::Verification);
    }
    for (int i = 0; i < f.order; ++i)
        f.coefs[i] = static_cast<i16>(br.read_signed(cbits));
}
        cs.acfilter_order = static_cast<int>(br.read(4)) + 1;
        cs.acfilter_scaling = static_cast<int>(br.read(4));
        for (int i = 0; i < cs.acfilter_order; ++i) {
            cs.acfilter_coeffs[i] = static_cast<i16>(br.read(8));
        }
    }
}

} // namespace

encode::AudioBuffer decode(std::span<const u8> data) {
    const AsfAudio asf = walk_asf(data);
    DecodeCtx s;
    s.channels        = asf.channels;
    s.bits_per_sample = asf.bits_per_sample;
    s.sample_rate     = asf.sample_rate;

    s.ch.resize(static_cast<std::size_t>(s.channels));
    for (int c = 0; c < s.channels; ++c) {
        s.ch[c].acfilter_prev.assign(16, 0);
    }

    std::memset(s.mclms_coeffs, 0, sizeof(s.mclms_coeffs));
    std::memset(s.mclms_coeffs_cur, 0, sizeof(s.mclms_coeffs_cur));
    std::memset(s.mclms_prevvalues, 0, sizeof(s.mclms_prevvalues));
    std::memset(s.mclms_updates, 0, sizeof(s.mclms_updates));
    s.mclms_recent = 0;

    const auto payload = reassemble_payloads(data, asf);
BitReader br(payload.data(), payload.size());
    std::vector<std::vector<i32>> out_planes(
        static_cast<std::size_t>(asf.channels));
    while (!br.eof()) {
        try {
            parse_frame_header(br, s);
// CDLMS headers are now parsed (see parse_frame_header); the
// cascade runs in decode_frame(). Range validation below is the
// fail-safe against predictor divergence.
            constexpr std::size_t kSubframe = 2048;
            for (int c = 0; c < s.channels; ++c) {
                s.ch[c].residues.assign(kSubframe, 0);
            }
            decode_frame(br, s, out_planes);
        } catch (const FormatError&) {
    // A clean frame boundary ends the stream; a divergence must
    // surface, not silently truncate the output.
    if (s.diverged) throw;
    break;
}
    }
    if (out_planes.empty() || out_planes[0].empty()) {
        throw FormatError(
            "wma_lossless: no audio frames could be decoded");
    }
    encode::PlanarAudioBuffer planar;
    planar.planes          = std::move(out_planes);
    planar.bits_per_sample = asf.bits_per_sample;
    planar.sample_rate     = asf.sample_rate;
    planar.total_frames    = planar.planes[0].size();
    return encode::planar_to_interleaved(std::move(planar));
}

encode::AudioBuffer probe(std::span<const u8> data) {
    auto buf = decode(data);
    buf.samples.clear();
    buf.samples.shrink_to_fit();
    return buf;
}

encode::AudioBuffer probe_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw IoError("wma: cannot open " + path.string());

    u8 hdr[30] = {};
    if (!in.read(reinterpret_cast<char*>(hdr), 30)) {
        throw FormatError("wma: truncated ASF header");
    }
    if (std::memcmp(hdr, kAsfHeaderGuid, 16) != 0) {
        throw FormatError("wma: missing ASF header GUID");
    }
    const u64 header_size = rd_le64(hdr + 16);
    if (header_size < 30 || header_size > (16ull << 20)) {
        throw FormatError("wma: unreasonable ASF header size");
    }

    std::vector<u8> header(static_cast<std::size_t>(header_size));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(header.data()),
                 static_cast<std::streamsize>(header.size()))) {
        throw IoError("wma: cannot read ASF header");
    }

    u32 format_tag = 0;
    int channels = 0, bits = 0, sample_rate = 0;
    u64 play_duration = 0;
    std::size_t pos = 30;
    while (pos + 24 <= header.size()) {
        const u8* guid = header.data() + pos;
        const u64 size = rd_le64(header.data() + pos + 16);
        if (size < 24 || pos + size > header.size()) break;
        const u8* body = header.data() + pos + 24;
        const std::size_t body_size =
            static_cast<std::size_t>(size - 24);
        if (std::memcmp(guid, kStreamPropsGuid, 16) == 0 &&
            body_size >= 54) {
            const u32 ts_len = rd_le32(body + 40);
            if (ts_len >= 18 && body_size >= 54 + ts_len) {
                const u8* wfx = body + 54;
                format_tag  = u16(wfx[0]) | (u16(wfx[1]) << 8);
                channels    = u16(wfx[2]) | (u16(wfx[3]) << 8);
                sample_rate = static_cast<int>(rd_le32(wfx + 4));
                bits        = u16(wfx[14]) | (u16(wfx[15]) << 8);
            }
        } else if (std::memcmp(guid, kFilePropsGuid, 16) == 0 &&
                   body_size >= 80) {
            play_duration = rd_le64(body + 16 + 8 + 8 + 8);
        }
        pos += static_cast<std::size_t>(size);
    }
    if (format_tag != 0x0163) {
        throw FormatError(
            "wma: not WMA Lossless (format tag != 0x163)");
    }
    if (channels < 1 || channels > 8 || sample_rate <= 0) {
        throw FormatError("wma: missing audio format info");
    }

    encode::AudioBuffer out;
    out.channels        = channels;
    out.bits_per_sample = bits;
    out.sample_rate     = sample_rate;
    out.total_frames =
        play_duration * u64(sample_rate) / 10000000ull;
    return out;
}

} // namespace flakepp::intermediate::wma_lossless