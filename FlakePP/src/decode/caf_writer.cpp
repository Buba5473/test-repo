// Flake++ — caf_writer.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/caf.hpp"
#include "flakepp/core.hpp"
#include "flakepp/bytes.hpp"

#include <bit>
#include <fstream>
#include <vector>

namespace flakepp::caf {
namespace {

// Float wrapper stays local; all integer big-endian
// appenders come from flakepp::bytes.
void wr_f64_be(std::vector<u8>& o, double v) {
    bytes::append_be64(o, std::bit_cast<u64>(v));
}

} // namespace

void write_caf(const std::filesystem::path& path,
               std::span<const i32> samples,
               int channels, int bits_per_sample, int sample_rate) {
    if (channels < 1 || channels > 8) {
        throw FormatError("write_caf: invalid channel count");
    }
    if (bits_per_sample != 8 && bits_per_sample != 12 &&
        bits_per_sample != 16 && bits_per_sample != 20 &&
        bits_per_sample != 24 && bits_per_sample != 32) {
        throw FormatError(
            "write_caf: unsupported bits_per_sample "
            "(supported: 8/12/16/20/24/32)");
    }
    const int container_bits = ((bits_per_sample + 7) / 8) * 8;
    const int container_bytes = container_bits / 8;
    const int shift = container_bits - bits_per_sample;
    const std::size_t total_frames = samples.size()
        / static_cast<std::size_t>(channels);

    std::vector<u8> out;
    // File header: 'caff', version 1, flags 0.
    out.insert(out.end(), {'c', 'a', 'f', 'f'});
    bytes::append_be16(out, 1);
    bytes::append_be16(out, 0);

    // desc chunk (size = 32).
    out.insert(out.end(), {'d', 'e', 's', 'c'});
    bytes::append_be64(out, 32);
    wr_f64_be(out, static_cast<double>(sample_rate));
    out.insert(out.end(), {'l', 'p', 'c', 'm'});  // mFormatID
    // CAF lpcm: big-endian, interleaved, signed => mFormatFlags = 0.
bytes::append_be32(out, 0);
    bytes::append_be32(out, static_cast<u32>(channels)
                 * static_cast<u32>(container_bytes));  // bytesPerPacket
    bytes::append_be32(out, 1);                                    // framesPerPacket
    bytes::append_be32(out, static_cast<u32>(channels));
    bytes::append_be32(out, static_cast<u32>(bits_per_sample));

    // data chunk: size = 4 (mEditCount) + PCM bytes.
    const std::size_t data_bytes =
        total_frames * static_cast<std::size_t>(channels)
        * static_cast<std::size_t>(container_bytes);
    out.insert(out.end(), {'d', 'a', 't', 'a'});
    bytes::append_be64(out, static_cast<u64>(data_bytes + 4));
    bytes::append_be32(out, 0);  // mEditCount

    for (i32 s : samples) {
        const i32 v = (shift > 0) ? (s << shift) : s;
        const u32 u = static_cast<u32>(v);
        switch (container_bytes) {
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

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw IoError("write_caf: cannot open " + path.string());
    f.write(reinterpret_cast<const char*>(out.data()),
            static_cast<std::streamsize>(out.size()));
    if (!f) throw IoError("write_caf: write failed");
}

} // namespace flakepp::caf