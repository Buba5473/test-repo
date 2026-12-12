// Flake++ — validation.hpp
// Pre-flight integrity checks for split and recompress, ported from
// Flacon. Catches the three failure modes that users hit most often:
//   * output file overwrite;
//   * duplicate track numbers in the same directory;
//   * mixed-disc tracks (same track number from different source discs).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/cue.hpp"
#include <filesystem>
#include <string>
#include <vector>

namespace flakepp::validation {

struct Problem {
    enum class Severity { Error, Warning };
    Severity severity = Severity::Error;
    std::string message;
};

// Check that `output_paths` do not overwrite each other or existing files.
// Returns a list of problems; empty means OK.
[[nodiscard]] std::vector<Problem> check_output_paths(
    const std::vector<std::filesystem::path>& output_paths);

// Check that no two tracks have the same number in the same output dir.
[[nodiscard]] std::vector<Problem> check_track_numbers(
    const cue::Album& album);

// Check that tracks from different discs are not mixed in one output dir.
// `disc_numbers` is parallel to `album.tracks`.
[[nodiscard]] std::vector<Problem> check_disc_mixing(
    const cue::Album& album,
    const std::vector<int>& disc_numbers);

// Convenience: run all three checks. Throws FlakeError on the first
// Error-severity problem; returns warnings (if any) to the caller.
[[nodiscard]] std::vector<Problem> validate_before_split(
    const cue::Album& album,
    const std::vector<std::filesystem::path>& output_paths,
    const std::vector<int>& disc_numbers);

} // namespace flakepp::validation
