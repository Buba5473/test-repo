// Flake++ — intermediate/multichannel.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/multichannel.hpp"

#include <algorithm>

namespace flakepp::intermediate::multichannel {

encode::AudioBuffer assemble(
    std::vector<std::span<const i32>> channels,
    int bits_per_sample,
    int sample_rate,
    u32 channel_mask) {
    encode::AudioBuffer out;
    out.channels        = static_cast<int>(channels.size());
    out.bits_per_sample = bits_per_sample;
    out.sample_rate     = sample_rate;
    out.channel_mask    = channel_mask;
    if (channels.empty()) {
        out.total_frames = 0;
        return out;
    }
    std::size_t n = channels.front().size();
    for (const auto& c : channels) n = std::min(n, c.size());
    out.total_frames = n;
    out.samples.resize(n * channels.size());
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t c = 0; c < channels.size(); ++c) {
            out.samples[i * channels.size() + c] = channels[c][i];
        }
    }
    return out;
}

encode::AudioBuffer assemble(
    const std::vector<std::vector<i32>>& channels,
    int bits_per_sample,
    int sample_rate,
    u32 channel_mask) {
    std::vector<std::span<const i32>> spans;
    spans.reserve(channels.size());
    for (const auto& c : channels) {
        spans.emplace_back(c.data(), c.size());
    }
    return assemble(spans, bits_per_sample, sample_rate, channel_mask);
}

u32 default_mask_for_channels(int channels) noexcept {
    switch (channels) {
        case 1: return kFrontCenter;
        case 2: return kFrontLeft | kFrontRight;
        case 3: return kFrontLeft | kFrontRight | kFrontCenter;
        case 4: return kFrontLeft | kFrontRight | kBackLeft | kBackRight;
        case 5: return kFrontLeft | kFrontRight | kFrontCenter |
                       kBackLeft | kBackRight;
        case 6: return kFrontLeft | kFrontRight | kFrontCenter | kLfe |
                       kBackLeft | kBackRight;
        case 7: return kFrontLeft | kFrontRight | kFrontCenter | kLfe |
                       kBackLeft | kBackRight | kBackCenter;
        case 8: return kFrontLeft | kFrontRight | kFrontCenter | kLfe |
                       kBackLeft | kBackRight | kSideLeft | kSideRight;
        default: return 0;
    }
}

encode::PlanarAudioBuffer assemble_planar(
    std::vector<std::vector<i32>> channels,
    int bits_per_sample,
    int sample_rate,
    u32 channel_mask) {
    encode::PlanarAudioBuffer out;
    out.planes          = std::move(channels);
    out.bits_per_sample = bits_per_sample;
    out.sample_rate     = sample_rate;
    out.channel_mask    = channel_mask;
    if (out.planes.empty()) {
        out.total_frames = 0;
    } else {
        std::size_t n = out.planes.front().size();
        for (const auto& pl : out.planes) n = std::min(n, pl.size());
        out.total_frames = n;
    }
    return out;
}

} // namespace flakepp::intermediate::multichannel
