// Flake++ — cue.hpp
// Text CUE sheet parser. Distinct from the binary CUESHEET metadata
// block in flakepp::metadata::CueSheet.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace flakepp::cue {

struct Index {
    int number = 0;
    u64 samples = 0;
};

struct Track {
    int number = 0;
    std::string title;
    std::string performer;
    std::string songwriter;
    std::vector<Index> indices;

    // INDEX 00 is the pregap start; INDEX 01 is the track
    // start. pregap_start_sample is only meaningful when
    // has_pregap is true.
    u64 pregap_start_sample = 0;
    bool has_pregap = false;

    // INDEX 01 is the canonical track start (post-pregap).
    [[nodiscard]] u64 start_sample() const noexcept {
        for (const auto& idx : indices) {
            if (idx.number == 1) return idx.samples;
        }
        return indices.empty() ? 0 : indices.front().samples;
    }

    // Effective start, optionally including the pregap.
    [[nodiscard]] u64 effective_start(bool prepend_pregap) const
        noexcept {
        if (prepend_pregap && has_pregap) return pregap_start_sample;
        return start_sample();
    }
};

struct Album {
    std::string title;
    std::string performer;
    std::string genre;
    std::string date;
    int sample_rate = 44100;
    // CUE-style classification inputs.
    std::size_t file_count = 0;          // count of FILE directives
    bool has_pregap_directive = false;   // PREGAP seen (gap left-out)
    std::vector<Track> tracks;

    [[nodiscard]] std::size_t total_tracks() const noexcept {
        return tracks.size();
    }
};

// Parse a .cue file (UTF-8). Throws IoError on read failure.
Album parse_file(const std::filesystem::path& path,
                 int sample_rate = 44100);

// Parse an in-memory CUE sheet with the given sample rate.
Album parse_text(std::string_view text, int sample_rate = 44100);

// CUEStyle classification (ported from cuetools.net).
// Determines how gaps are encoded in the source image.
enum class Style {
    Unknown = 0,
    SingleFileWithCUE,
    SingleFileWithEmbeddedCUE,
    FilePerTrack,
    GapsAppended,   // EAC-style single-file
    GapsPrepended,  // gaps prepended to next track
    GapsLeftOut,    // PREGAP directive, gaps absent
};

// Heuristic classification: without audio analysis, we rely
// on structural cues (FILE count, PREGAP directive, HTOA-like
// pregap at sample 0). See the implementation for rationale.
[[nodiscard]] Style detect_style(const Album& album);

[[nodiscard]] const char* style_name(Style s) noexcept;

} // namespace flakepp::cue