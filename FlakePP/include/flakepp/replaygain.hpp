// Flake++ — replaygain.hpp
// Built-in ReplayGain (EBU R128) analysis. Ported from Flacon,
// which dropped external metaflac/mp3gain dependencies in v10.0.0.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <string>
#include <vector>

namespace flakepp::replaygain {

struct TrackGain {
    double track_gain_db  = 0.0;
    double track_peak     = 0.0;
    double album_gain_db  = 0.0;
    double album_peak     = 0.0;
    bool   has_album      = false;
};

// Analyze a buffer of interleaved i32 samples.
// `target_loudness` is the reference level in LUFS (default -18, matching
// ReplayGain 2.0). Returns track gain/peak; album fields are left at 0.
[[nodiscard]] TrackGain analyze(std::span<const i32> samples,
                                int channels,
                                int bits_per_sample,
                                int sample_rate,
                                double target_loudness = -18.0);

// Combine per-track results into an album gain. `tracks` must all share
// the same sample rate and channel count.
[[nodiscard]] TrackGain combine_album(const std::vector<TrackGain>& tracks);

// Render ReplayGain 2.0 Vorbis Comment tags (key=value strings).
// The caller is responsible for inserting them into a VorbisComment.
[[nodiscard]] std::vector<std::pair<std::string, std::string>>
render_tags(const TrackGain& gain);

} // namespace flakepp::replaygain
