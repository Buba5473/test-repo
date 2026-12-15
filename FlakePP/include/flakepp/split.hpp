// Flake++ — split.hpp
// Split a monolithic FLAC image into one file per CUE track.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/cue.hpp"
#include "flakepp/encode.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace flakepp::split {

struct Config {
    std::filesystem::path cue_path;
    std::filesystem::path input_flac;
    std::filesystem::path output_dir;
    std::string template_pattern = "{n:02d} - {title}.flac";

    enum class Overwrite { Skip, Overwrite, Fail };
    Overwrite overwrite = Overwrite::Skip;

    enum class Pregap { Auto, Discard, Prepend, Append };
    // Auto-detect the source CUE style (cuetools.net heuristic).
    Pregap pregap = Pregap::Auto;

    // HTOA (Hidden Track One Audio) policy for the gap at the
    // very start of the image (track 0's pregap at sample 0).
    enum class HtoaPolicy { Keep, Discard, Threshold };
    HtoaPolicy htoa = HtoaPolicy::Threshold;
    u64 htoa_threshold_samples = 5 * 44100;
    // Rate-independent threshold (preferred). When > 0, split_image
    // computes samples from the actual STREAMINFO sample rate.
    int htoa_threshold_ms = 5000;

    bool no_lock = false;
    bool no_quota_check = false;
    bool enable_journal = false;

    bool dry_run = false;
    bool verify = false;
    bool delete_source = false;

    encode::EncoderConfig encoder;
    std::function<void(int, int, const std::string&)> progress;
};

struct TrackResult {
    int number = 0;
    std::string title;
    std::filesystem::path output_path;
    u64 start_sample = 0;
    u64 length_samples = 0;
    u64 output_bytes = 0;
    bool skipped = false;
};

struct Stats {
    std::vector<TrackResult> tracks;
    double elapsed_seconds = 0.0;
    u64 total_input_bytes = 0;
    u64 total_output_bytes = 0;
};

Stats split_image(const Config& cfg);

std::string expand_template(const std::string& pattern,
                            const cue::Album& album,
                            const cue::Track& track,
                            int track_index);

} // namespace flakepp::split