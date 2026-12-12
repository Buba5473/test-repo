// Flake++ — wav_reader.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"
#include "flakepp/io.hpp"
#include "flakepp/pcm_common.hpp"
#include "flakepp/pcm_header.hpp"

#include <algorithm>
#include <vector>

namespace flakepp::encode {

AudioBuffer read_wav(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_wav(*src);

    // Clamp pcm_size to what is actually present in the span;
    // truncated files decode as far as possible.
    const std::size_t avail = data.size() - hdr.pcm_offset;
    const std::size_t pcm_size = std::min(hdr.pcm_size, avail);

    const int container_bytes = hdr.container_bits / 8;
    const int shift = hdr.container_bits - hdr.valid_bits;
    const std::size_t frame_bytes = static_cast<std::size_t>(container_bytes)
                                  * static_cast<std::size_t>(hdr.channels);
    const std::size_t total_frames = pcm_size / frame_bytes;

    AudioBuffer out;
    out.channels        = hdr.channels;
    out.bits_per_sample = hdr.valid_bits;
    out.sample_rate     = hdr.sample_rate;
    out.total_frames    = total_frames;
    out.samples.resize(total_frames * static_cast<std::size_t>(hdr.channels));

    // Preserve non-PCM chunks: iterate the original RIFF
    // structure; stash every chunk except 'fmt ' and
    // 'data' into wave_head (before) / wave_tail (after).
    {
        std::size_t rp = 12;
        const std::size_t data_off = hdr.pcm_offset;
        while (rp + 8 <= data.size()) {
            const u32 csize = static_cast<u32>(data[rp + 4])
                            | (static_cast<u32>(data[rp + 5]) <<  8)
                            | (static_cast<u32>(data[rp + 6]) << 16)
                            | (static_cast<u32>(data[rp + 7]) << 24);
            const std::size_t ct = 8 + csize + (csize & 1);
            if (rp + ct > data.size()) break;
            const bool is_fmt  = std::memcmp(data.data() + rp, "fmt ", 4) == 0;
            const bool is_data = std::memcmp(data.data() + rp, "data", 4) == 0;
            if (!is_fmt && !is_data) {
                auto& dst = (rp < data_off) ? out.wave_head : out.wave_tail;
                dst.insert(dst.end(),
                           data.begin() + static_cast<std::ptrdiff_t>(rp),
                           data.begin() + static_cast<std::ptrdiff_t>(rp + ct));
            }
            rp += ct;
        }
    }
    out.samples = pcm_common::decode_frames(
        data.subspan(hdr.pcm_offset,
                     std::min(pcm_size,
                              data.size() - hdr.pcm_offset)),
        hdr.channels, hdr.container_bits, hdr.valid_bits,
        /*big_endian=*/false, /*signed_8bit=*/false,
        total_frames);
    return out;
}

AudioBuffer read_wav(const std::filesystem::path& path) {
    const auto data = io::read_all(path);
    return read_wav(std::span<const u8>(data.data(), data.size()));
}

} // namespace flakepp::encode
