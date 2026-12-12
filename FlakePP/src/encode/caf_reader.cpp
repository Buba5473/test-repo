// Flake++ — caf_reader.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/caf.hpp"
#include "flakepp/io.hpp"
#include "flakepp/pcm_common.hpp"
#include "flakepp/pcm_header.hpp"

#include <algorithm>
#include <vector>

namespace flakepp::caf {

FileInfo parse_info(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_caf(*src);

    FileInfo info;
    info.channels        = hdr.channels;
    info.bits_per_sample = hdr.valid_bits;
    info.sample_rate     = hdr.sample_rate;
    info.total_frames    = hdr.total_frames;
    info.pcm_offset      = hdr.pcm_offset;
    const std::size_t avail = (hdr.pcm_offset <= data.size())
        ? data.size() - hdr.pcm_offset : 0;
    info.pcm_size = hdr.pcm_size == 0
        ? avail
        : std::min(hdr.pcm_size, avail);
    info.big_endian  = hdr.big_endian;
    info.signed_8bit = hdr.signed_8bit;
    return info;
}

encode::AudioBuffer read_caf(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_caf(*src);

    const std::size_t avail = (hdr.pcm_offset <= data.size())
        ? data.size() - hdr.pcm_offset : 0;
    const std::size_t pcm_size = hdr.pcm_size_known
        ? std::min(hdr.pcm_size, avail)
        : avail;

    const int container_bits = hdr.container_bits;
    const int container_bytes = container_bits / 8;
    const int shift = container_bits - hdr.valid_bits;
    const std::size_t frame_bytes = static_cast<std::size_t>(container_bytes)
                                  * static_cast<std::size_t>(hdr.channels);
    const std::size_t total_frames = pcm_size / frame_bytes;

    encode::AudioBuffer out;
    out.channels        = hdr.channels;
    out.bits_per_sample = hdr.valid_bits;
    out.sample_rate     = hdr.sample_rate;
    out.total_frames    = total_frames;
    out.samples.resize(total_frames * static_cast<std::size_t>(hdr.channels));

    out.samples = pcm_common::decode_frames(
        data.subspan(hdr.pcm_offset,
                     std::min(pcm_size,
                              data.size() - hdr.pcm_offset)),
        hdr.channels, container_bits, hdr.valid_bits,
        hdr.big_endian, hdr.signed_8bit, total_frames);
    return out;
}

encode::AudioBuffer read_caf(const std::filesystem::path& path) {
    const auto data = io::read_all(path);
    return read_caf(std::span<const u8>(data.data(), data.size()));
}

} // namespace flakepp::caf
