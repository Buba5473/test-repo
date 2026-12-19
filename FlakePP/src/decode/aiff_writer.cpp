// Flake++ — aiff_writer.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/aiff.hpp"
#include "flakepp/core.hpp"

#include <cmath>
#include <fstream>
#include <vector>
#include "flakepp/extended80.hpp"
#include "flakepp/bytes.hpp"

namespace flakepp::aiff {
namespace {

// AIFF sample rate is 80-bit IEEE 754 extended precision:
//   value = (-1)^s * (M / 2^63) * 2^(E - 16383)
void write_extended(std::vector<u8>& out, double value) {
    flakepp::extended80::write(out, value);
}

} // namespace

void write_aiff(const std::filesystem::path& path,
                std::span<const i32> samples,
                int channels, int bits_per_sample, int sample_rate) {
    if (channels < 1 || channels > 8) {
        throw FormatError("write_aiff: invalid channel count");
    }
    if (bits_per_sample != 8 && bits_per_sample != 12 &&
        bits_per_sample != 16 && bits_per_sample != 20 &&
        bits_per_sample != 24 && bits_per_sample != 32) {
        throw FormatError(
            "write_aiff: unsupported bits_per_sample "
            "(supported: 8/12/16/20/24/32)");
    }
    // AIFF PCM samples are left-justified within ceil(bits/8) bytes.
    const int bps = (bits_per_sample + 7) / 8;
    const int shift = bps * 8 - bits_per_sample;
    const std::size_t total_samples = samples.size();
    const std::size_t total_frames  = total_samples
                                    / static_cast<std::size_t>(channels);
    const std::size_t data_size = total_samples
                                * static_cast<std::size_t>(bps);

    // FORM size is a 32-bit field; without this guard huge streams wrap
    // silently (wav_writer already refuses them).
    if (data_size > 0xFFFFFFFFu - 128u) {
    throw FormatError(
    "write_aiff: output exceeds 4 GiB; use CAF/W64 or split input");
    }
    std::vector<u8> out;
        out.reserve(12 + 8 + 18 + 8 + 8 + data_size + 1);

    out.insert(out.end(), {'F', 'O', 'R', 'M'});
    const u32 form_size = 4u + (8u + 18u) + (8u + 8u)
                        + static_cast<u32>(data_size);
    bytes::append_be32(out, form_size);
    out.insert(out.end(), {'A', 'I', 'F', 'F'});

    out.insert(out.end(), {'C', 'O', 'M', 'M'});
    bytes::append_be32(out, 18);
    bytes::append_be16(out, static_cast<u16>(channels));
    bytes::append_be32(out, static_cast<u32>(total_frames));
    bytes::append_be16(out, static_cast<u16>(bits_per_sample));
    write_extended(out, static_cast<double>(sample_rate));

    out.insert(out.end(), {'S', 'S', 'N', 'D'});
    bytes::append_be32(out, static_cast<u32>(8 + data_size));
    bytes::append_be32(out, 0);  // offset
    bytes::append_be32(out, 0);  // block size

    for (i32 s : samples) {
        const i32 v = shift > 0 ? (s << shift) : s;
        const u32 u = static_cast<u32>(v);
        switch (bps) {
            case 1:
                out.push_back(static_cast<u8>(u & 0xFFu));
                break;
            case 2:
                out.push_back(static_cast<u8>((u >> 8) & 0xFFu));
                out.push_back(static_cast<u8>( u       & 0xFFu));
                break;
            case 3:
                out.push_back(static_cast<u8>((u >> 16) & 0xFFu));
                out.push_back(static_cast<u8>((u >>  8) & 0xFFu));
                out.push_back(static_cast<u8>( u        & 0xFFu));
                break;
            case 4:
                out.push_back(static_cast<u8>((u >> 24) & 0xFFu));
                out.push_back(static_cast<u8>((u >> 16) & 0xFFu));
                out.push_back(static_cast<u8>((u >>  8) & 0xFFu));
                out.push_back(static_cast<u8>( u        & 0xFFu));
                break;
        }
    }
    if (data_size & 1) out.push_back(0);

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw IoError("write_aiff: cannot open " + path.string());
    f.write(reinterpret_cast<const char*>(out.data()),
            static_cast<std::streamsize>(out.size()));
    if (!f) throw IoError("write_aiff: write failed");
}

} // namespace flakepp::aiff