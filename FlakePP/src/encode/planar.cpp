// Flake++ — src/encode/planar.cpp
// Planar-to-interleaved conversion. See PlanarAudioBuffer in encode.hpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"

#include <algorithm>

namespace flakepp::encode {

AudioBuffer planar_to_interleaved(PlanarAudioBuffer&& p) {
    AudioBuffer out;
    out.channels        = static_cast<int>(p.planes.size());
    out.bits_per_sample = p.bits_per_sample;
    out.sample_rate     = p.sample_rate;
    out.channel_mask    = p.channel_mask;

    if (p.planes.empty()) {
        out.total_frames = 0;
        return out;
    }

    // Match multichannel::assemble(): clip to the shortest plane.
    // In well-formed streams all planes are equal length; clipping
    // preserves the historical assemble() contract.
    std::size_t n = p.planes.front().size();
    for (const auto& pl : p.planes) n = std::min(n, pl.size());

    out.total_frames = n;
    out.samples.resize(n * p.planes.size());

    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t c = 0; c < p.planes.size(); ++c) {
            out.samples[i * p.planes.size() + c] = p.planes[c][i];
        }
    }
    return out;
}

} // namespace flakepp::encode
