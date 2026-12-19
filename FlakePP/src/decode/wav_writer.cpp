// Flake++ — wav_writer.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/wav_writer.hpp"
#include "flakepp/bytes.hpp"

#include <fstream>
#include <vector>

namespace flakepp::decode {

namespace {

struct WavHeader {
    u32 riff_size    = 0;
    u32 data_size    = 0;
    int container_bits = 16;
    bool extensible  = false;
};

int pick_container_bits(int bits) {
    if (bits <= 8)  return 8;
    if (bits <= 16) return 16;
    if (bits <= 24) return 24;
    return 32;
}

WavHeader compute_header(std::size_t n_samples, int channels, int bits, u32 mask) {
    WavHeader h;
    h.container_bits = pick_container_bits(bits);
    h.extensible = (bits != h.container_bits) || (mask != 0);

    const std::size_t bytes_per_sample =
        static_cast<std::size_t>(h.container_bits / 8);
    const std::size_t frame_bytes = bytes_per_sample *
        static_cast<std::size_t>(channels);
    const std::size_t total = n_samples * frame_bytes;
    if (total > 0xFFFFFFFFu - 128u) {
        throw FormatError(
            "wav_writer: output exceeds 4 GiB; use 24-bit or split input");
    }
    h.data_size = static_cast<u32>(total);
    const u32 fmt_body = h.extensible ? 40u : 16u;
    h.riff_size = 4u + (8u + fmt_body) + (8u + h.data_size);
    return h;
}

void encode_pcm(std::vector<u8>& out, std::span<const i32> samples,
                int container_bits, int shift) {
    // 12/20-bit FLAC samples are left-justified in a 16/24-bit
    // container. Shift here so the byte packer below stays simple.
    std::vector<i32> shifted_buf;
    if (shift > 0) {
        shifted_buf.resize(samples.size());
        for (std::size_t i = 0; i < samples.size(); ++i) {
            shifted_buf[i] = samples[i] << shift;
        }
        samples = std::span<const i32>(shifted_buf.data(),
                                        shifted_buf.size());
    }
    const std::size_t n = samples.size();
    switch (container_bits) {
        case 8:
            out.resize(n);
            for (std::size_t i = 0; i < n; ++i) {
                out[i] = static_cast<u8>(
                    static_cast<u32>(samples[i]) + 0x80u);
            }
            break;
        case 16:
            out.resize(n * 2);
            for (std::size_t i = 0; i < n; ++i) {
                const u16 v = static_cast<u16>(samples[i]);
                out[i * 2]     = static_cast<u8>(v & 0xFFu);
                out[i * 2 + 1] = static_cast<u8>(v >> 8);
            }
            break;
        case 24:
            out.resize(n * 3);
            for (std::size_t i = 0; i < n; ++i) {
                const u32 v = static_cast<u32>(samples[i]);
                out[i * 3]     = static_cast<u8>(v & 0xFFu);
                out[i * 3 + 1] = static_cast<u8>((v >> 8) & 0xFFu);
                out[i * 3 + 2] = static_cast<u8>((v >> 16) & 0xFFu);
            }
            break;
        case 32:
            out.resize(n * 4);
            for (std::size_t i = 0; i < n; ++i) {
                const u32 v = static_cast<u32>(samples[i]);
                out[i * 4]     = static_cast<u8>(v & 0xFFu);
                out[i * 4 + 1] = static_cast<u8>((v >> 8) & 0xFFu);
                out[i * 4 + 2] = static_cast<u8>((v >> 16) & 0xFFu);
                out[i * 4 + 3] = static_cast<u8>((v >> 24) & 0xFFu);
            }
            break;
        default:
            throw FormatError("wav_writer: unsupported container size");
    }
}

std::vector<u8> build_bytes(std::span<const i32> samples,
                             const WavWriteOptions& opts,
                             std::span<const u8> wave_head = {},
                             std::span<const u8> wave_tail = {}) {
    if (opts.channels < 1 || opts.channels > 32) {
        throw FormatError("wav_writer: invalid channel count");
    }
    if (opts.bits_per_sample < 1 || opts.bits_per_sample > 32) {
        throw FormatError("wav_writer: unsupported bits_per_sample");
    }

    const WavHeader h = compute_header(samples.size(), opts.channels,
opts.bits_per_sample, opts.channel_mask);
    const u16 block_align = static_cast<u16>(
        (h.container_bits / 8) * opts.channels);
    const u32 byte_rate = static_cast<u32>(opts.sample_rate) *
                          block_align;

    std::vector<u8> out;
    out.reserve(68 + h.data_size);

    const u32 head_size = static_cast<u32>(wave_head.size());
    const u32 tail_size = static_cast<u32>(wave_tail.size());
    const u32 riff_payload = h.riff_size + head_size + tail_size;
    out.push_back('R'); out.push_back('I');
    out.push_back('F'); out.push_back('F');
    bytes::append_le32(out, riff_payload);
    out.push_back('W'); out.push_back('A');
    out.push_back('V'); out.push_back('E');
    // Non-PCM chunks that originally preceded data.
    out.insert(out.end(), wave_head.begin(), wave_head.end());

    out.push_back('f'); out.push_back('m');
    out.push_back('t'); out.push_back(' ');
    if (!h.extensible) {
        bytes::append_le32(out, 16);
        bytes::append_le16(out, 1);  // PCM
        bytes::append_le16(out, static_cast<u16>(opts.channels));
        bytes::append_le32(out, static_cast<u32>(opts.sample_rate));
        bytes::append_le32(out, byte_rate);
        bytes::append_le16(out, block_align);
        bytes::append_le16(out,
            static_cast<u16>(h.container_bits));
    } else {
        bytes::append_le32(out, 40);
        bytes::append_le16(out, 0xFFFE);  // WAVE_FORMAT_EXTENSIBLE
        bytes::append_le16(out, static_cast<u16>(opts.channels));
        bytes::append_le32(out, static_cast<u32>(opts.sample_rate));
        bytes::append_le32(out, byte_rate);
        bytes::append_le16(out, block_align);
        bytes::append_le16(out,
            static_cast<u16>(h.container_bits));
        bytes::append_le16(out, 22);  // cbSize
        bytes::append_le16(out,
            static_cast<u16>(opts.bits_per_sample));
        bytes::append_le32(out, opts.channel_mask);
        // PCM subformat GUID.
        static constexpr u8 kPcmGuid[16] = {
            0x01, 0x00, 0x00, 0x00,
            0x00, 0x00,
            0x10, 0x00,
            0x80, 0x00,
            0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
        };
        out.insert(out.end(), kPcmGuid, kPcmGuid + 16);
    }

    out.push_back('d'); out.push_back('a');
    out.push_back('t'); out.push_back('a');
    bytes::append_le32(out, h.data_size);

    const int shift = h.container_bits - opts.bits_per_sample;
    std::vector<u8> pcm;
    encode_pcm(pcm, samples, h.container_bits, shift);
    out.insert(out.end(), pcm.begin(), pcm.end());
    // Non-PCM chunks that originally followed data.
    out.insert(out.end(), wave_tail.begin(), wave_tail.end());
    return out;
}

} // namespace

void write_wav(const std::filesystem::path& path,
               std::span<const i32> samples,
               const WavWriteOptions& opts,
               std::span<const u8> wave_head,
               std::span<const u8> wave_tail) {
    const auto bytes = build_bytes(
        samples, opts, wave_head, wave_tail);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw IoError("write_wav: cannot open " + path.string());
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        throw IoError("write_wav: write failed for " + path.string());
    }
}

// ostream overload preserves wave chunks.
void write_wav(std::ostream& os,
std::span<const i32> samples,
const WavWriteOptions& opts,
std::span<const u8> wave_head,
std::span<const u8> wave_tail) {
const auto bytes = build_bytes(samples, opts, wave_head, wave_tail);
os.write(reinterpret_cast<const char*>(bytes.data()),
static_cast<std::streamsize>(bytes.size()));
}


} // namespace flakepp::decode