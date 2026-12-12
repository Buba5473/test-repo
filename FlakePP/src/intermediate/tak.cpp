// Flake++ — tak.cpp
// TAK container parser (metadata chain, StreamInfo, all meta objects).
// Audio decoder in tak_decode.cpp.
// Reference: takStream.pas (TAK SDK 2.3.3, 2006).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/intermediate/tak_decode.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/core.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::tak {

namespace {

constexpr int kMaxChannels = 16;

inline u32 crc24_rfc2440(const u8* data, std::size_t len) {
    static constexpr std::array<u32, 256> table = []() {
        std::array<u32, 256> t{};
        for (int i = 0; i < 256; ++i) {
            u32 crc = static_cast<u32>(i) << 16;
            for (int j = 0; j < 8; ++j) {
                crc <<= 1;
                if (crc & 0x1000000u) crc ^= 0x1864CFBu;
            }
            t[static_cast<std::size_t>(i)] = crc & 0xFFFFFFu;
        }
        return t;
    }();
    u32 crc = 0xB704CEu;
    for (std::size_t i = 0; i < len; ++i) {
        crc = ((crc << 8) & 0xFFFFFFu)
            ^ table[((crc >> 16) ^ data[i]) & 0xFF];
    }
    return crc & 0xFFFFFFu;
}

// API-HOOK: local BitReader — интерфейс read/unary отличается от LsbReaderBase (использует read() вместо read_bits())
// FLAKEPP_REFACTOR:tak_bitreader_hook
class BitReader {
public:
    explicit BitReader(std::span<const u8> d, std::size_t pos = 0)
        : d_(d), pos_(pos * 8) {}

    u32 read(int n) {
        u32 v = 0;
        for (int i = 0; i < n; ++i) {
            if (pos_ >= d_.size() * 8u)
                throw FormatError("tak: truncated bitstream");
            const std::size_t byte_idx = pos_ >> 3;
            const int bit = static_cast<int>(pos_ & 7u);
            ++pos_;
            v |= (static_cast<u32>(d_[byte_idx] >> bit) & 1u)
                 << static_cast<unsigned>(i);
        }
        return v;
    }

private:
    std::span<const u8> d_;
    std::size_t pos_;
};

struct StreamInfo {
    int  codec = 0;
    int  profile = 0;
    int  frame_type = 0;
    u64  total_samples = 0;
    int  data_type = 0;
    int  sample_rate = 0;
    int  bits = 0;
    int  channels = 0;
    bool has_ext = false;
    int  valid_bits = 0;
    bool has_speaker = false;
    std::array<u8, kMaxChannels> speaker{};
};

struct EncoderInfo { int version = 0; int preset = -1; int evaluation = -1; };
struct LastFrameInfo { u64 pos = 0; u32 size = 0; };

struct ParsedChain {
    StreamInfo stream;
    EncoderInfo encoder;
    LastFrameInfo last_frame;
    std::array<u8, 16> md5{};
    bool has_md5 = false;
    bool has_enc = false;
    bool has_lfi = false;
    std::size_t audio_start = 0;
    // SimpleWaveData: original WAV non-PCM chunks.
    std::vector<u8> wave_head;
    std::vector<u8> wave_tail;
};

void decode_stream_info(BitReader& br, StreamInfo& si) {
    si.codec        = static_cast<int>(br.read(6));
    si.profile      = static_cast<int>(br.read(4));
    si.frame_type   = static_cast<int>(br.read(4));
    si.total_samples = static_cast<u64>(br.read(24))
                     | (static_cast<u64>(br.read(11)) << 24);
    si.data_type    = static_cast<int>(br.read(3));
    si.sample_rate  = static_cast<int>(br.read(18)) + 6000;
    si.bits         = static_cast<int>(br.read(5)) + 8;
    si.channels     = static_cast<int>(br.read(4)) + 1;
    si.has_ext      = br.read(1) != 0;
    if (si.has_ext) {
        si.valid_bits = static_cast<int>(br.read(5)) + 1;
        si.has_speaker = br.read(1) != 0;
        if (si.has_speaker) {
            for (int i = 0; i < si.channels && i < kMaxChannels; ++i) {
                si.speaker[static_cast<std::size_t>(i)] =
                    static_cast<u8>(br.read(6));
            }
        }
    } else {
        si.valid_bits = si.bits;
    }
    if (si.channels < 1 || si.channels > kMaxChannels)
        throw FormatError("tak: invalid channel count");
    if (si.sample_rate < 6000 || si.sample_rate > 262144)
        throw FormatError("tak: invalid sample rate");
    if (si.bits < 8 || si.bits > 24)
        throw FormatError("tak: invalid bits per sample");
}

ParsedChain parse_chain(std::span<const u8> data) {
    if (data.size() < 4) throw FormatError("tak: file too small");
    if (std::memcmp(data.data(), "tBaK", 4) != 0)
        throw FormatError("tak: missing 'tBaK' magic");

    ParsedChain out;
    std::size_t pos = 4;

    while (true) {
        if (pos + 4 > data.size())
            throw FormatError("tak: truncated metadata chain");
        const u32 hdr = static_cast<u32>(data[pos])
                      | (static_cast<u32>(data[pos + 1]) << 8)
                      | (static_cast<u32>(data[pos + 2]) << 16)
                      | (static_cast<u32>(data[pos + 3]) << 24);
        const int id = static_cast<int>(hdr & 0x7Fu);
        const u32 sz = hdr >> 8;
        pos += 4;
        if (pos + sz + 3 > data.size())
            throw FormatError("tak: metadata object truncated");
        const auto body = data.subspan(pos, sz);
        const u32 crc_stored = static_cast<u32>(data[pos + sz])
                             | (static_cast<u32>(data[pos + sz + 1]) << 8)
                             | (static_cast<u32>(data[pos + sz + 2]) << 16);
        if (crc24_rfc2440(body.data(), body.size()) != crc_stored) {
            throw FormatError("tak: metadata CRC24 mismatch");
        }
        pos += sz + 3;

        BitReader br(body, 0);
        switch (id) {
            case 0:
                out.audio_start = pos;
                return out;
            case 1:
                decode_stream_info(br, out.stream);
                break;
            case 3: {  // SimpleWaveData
                if (sz < 6) {
                    throw FormatError("tak: short SimpleWaveData");
                }
                const u32 hl = (static_cast<u32>(body[0]) << 0)
                             | (static_cast<u32>(body[1]) << 8)
                             | (static_cast<u32>(body[2]) << 16);
                const u32 tl = (static_cast<u32>(body[3]) << 0)
                             | (static_cast<u32>(body[4]) << 8)
                             | (static_cast<u32>(body[5]) << 16);
                if (6u + hl + tl > sz) {
                    throw FormatError("tak: SimpleWaveData overruns");
                }
                out.wave_head.assign(
                    body.begin() + 6,
                    body.begin() + 6 + static_cast<std::ptrdiff_t>(hl));
                out.wave_tail.assign(
                    body.begin() + 6 + static_cast<std::ptrdiff_t>(hl),
                    body.begin() + 6 + static_cast<std::ptrdiff_t>(hl + tl));
                break;
            }
            case 4: {  // EncoderInfo
                out.encoder.version    = static_cast<int>(br.read(24));
                out.encoder.preset     = static_cast<int>(br.read(4));
                out.encoder.evaluation = static_cast<int>(br.read(2));
                (void)br.read(2);
                out.has_enc = true;
                break;
            }
            case 6:
                if (sz >= 16) {
                    std::memcpy(out.md5.data(), body.data(), 16);
                    out.has_md5 = true;
                }
                break;
            case 7:
                out.last_frame.pos  = static_cast<u64>(br.read(24))
                                    | (static_cast<u64>(br.read(16)) << 24);
                out.last_frame.size = br.read(24);
                out.has_lfi = true;
                break;
            default:
                break;
        }
    }
}

} // namespace

// FLAKEPP_PATCH:tak_probe
DecoderProperties TakInfo::to_decoder_properties() const noexcept {
    DecoderProperties p;
    p.channels        = channels;
    p.bits_per_sample = bits_per_sample;
    p.sample_rate     = sample_rate;
    p.total_frames    = total_samples;
    p.encoder_version = encoder_version;
    p.preset          = preset;
    if (has_md5) p.md5 = md5;
    if (has_last_frame) {
        p.last_frame_pos  = last_frame_pos;
        p.last_frame_size = last_frame_size;
    }
    return p;
}

encode::AudioBuffer probe(std::span<const u8> data) {
const ParsedChain pc = parse_chain(data);
    encode::AudioBuffer buf;
    buf.channels        = pc.stream.channels;
    buf.bits_per_sample = pc.stream.valid_bits > 0
                            ? pc.stream.valid_bits : pc.stream.bits;
    buf.sample_rate     = pc.stream.sample_rate;
    buf.total_frames    = pc.stream.total_samples;
    if (pc.stream.has_speaker) {
        u32 mask = 0;
        for (int i = 0; i < pc.stream.channels; ++i) {
            const int spk = pc.stream.speaker[static_cast<std::size_t>(i)];
            if (spk > 0 && spk <= 18) mask |= (1u << (spk - 1));
        }
        buf.channel_mask = mask;
    }
    return buf;
}

TakInfo probe_info(std::span<const u8> data) {
    const ParsedChain pc = parse_chain(data);
    TakInfo out;
    out.channels        = pc.stream.channels;
    out.bits_per_sample = pc.stream.valid_bits > 0
                            ? pc.stream.valid_bits : pc.stream.bits;
    out.sample_rate     = pc.stream.sample_rate;
    out.total_samples   = pc.stream.total_samples;
    out.encoder_version = pc.has_enc ? pc.encoder.version : 0;
    out.preset          = pc.has_enc ? pc.encoder.preset : -1;
    out.evaluation      = pc.has_enc ? pc.encoder.evaluation : -1;
    out.has_md5         = pc.has_md5;
    out.md5             = pc.md5;
    out.has_last_frame  = pc.has_lfi;
    out.last_frame_pos  = pc.last_frame.pos;
    out.last_frame_size = pc.last_frame.size;
    return out;
}

encode::AudioBuffer decode(std::span<const u8> data) {
    const ParsedChain pc = parse_chain(data);
    auto audio = ::flakepp::intermediate::tak_decode::decode_audio(
        data, pc.audio_start,
        pc.stream.channels,
        pc.stream.valid_bits > 0 ? pc.stream.valid_bits
                                 : pc.stream.bits,
        pc.stream.sample_rate,
        pc.stream.total_samples);
    audio.wave_head = pc.wave_head;
    audio.wave_tail = pc.wave_tail;
    return audio;
}

} // namespace flakepp::intermediate::tak
