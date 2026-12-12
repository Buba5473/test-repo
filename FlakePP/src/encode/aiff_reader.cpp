// Flake++ — aiff_reader.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/aiff.hpp"
#include "flakepp/io.hpp"
#include "flakepp/pcm_common.hpp"
#include "flakepp/pcm_header.hpp"

#include <algorithm>
#include <vector>

namespace flakepp::aiff {

FileInfo parse_info(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_aiff(*src);

    FileInfo info;
    info.channels        = hdr.channels;
    info.bits_per_sample = hdr.valid_bits;
    info.sample_rate     = hdr.sample_rate;
    info.total_frames    = hdr.total_frames;
    info.pcm_offset      = hdr.pcm_offset;
    if (hdr.pcm_offset > data.size()) {
        throw FormatError(
            "aiff: pcm_offset exceeds buffer size");
    }
    // Clamp to the caller's span, so slicing is safe.
    const std::size_t avail = data.size() - hdr.pcm_offset;
    info.pcm_size = std::min(hdr.pcm_size, avail);
    info.is_aifc  = hdr.is_aifc;
    return info;
}

encode::AudioBuffer read_aiff(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_aiff(*src);

    if (hdr.pcm_offset > data.size()) {
        throw FormatError(
            "aiff: pcm_offset exceeds buffer size");
    }
    const std::size_t avail = data.size() - hdr.pcm_offset;
    const std::size_t pcm_size = std::min(hdr.pcm_size, avail);

    const int container_bits = ((hdr.valid_bits + 7) / 8) * 8;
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
        /*big_endian=*/!hdr.little_endian, /*signed_8bit=*/true,
        total_frames);
    return out;
}

encode::AudioBuffer read_aiff(const std::filesystem::path& path) {
    const auto data = io::read_all(path);
    return read_aiff(std::span<const u8>(data.data(), data.size()));
}

} // namespace flakepp::aiff
