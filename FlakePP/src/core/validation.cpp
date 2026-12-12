// Flake++ — validation.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/validation.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_set>

namespace flakepp::validation {

std::vector<Problem> check_output_paths(
    const std::vector<std::filesystem::path>& output_paths) {
    std::vector<Problem> problems;
    std::unordered_set<std::string> seen;
    for (const auto& p : output_paths) {
        const std::string key = p.lexically_normal().string();
        if (!seen.insert(key).second) {
            problems.push_back({Problem::Severity::Error,
                "Two tracks map to the same output file: " + key});
        }
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) {
            problems.push_back({Problem::Severity::Warning,
                "Output file already exists: " + key});
        }
    }
    return problems;
}

std::vector<Problem> check_track_numbers(const cue::Album& album) {
    std::vector<Problem> problems;
    std::set<int> seen;
    for (const auto& t : album.tracks) {
        if (!seen.insert(t.number).second) {
            problems.push_back({Problem::Severity::Error,
                "Duplicate track number: " + std::to_string(t.number)});
        }
    }
    return problems;
}

std::vector<Problem> check_disc_mixing(const cue::Album& album,
                                       const std::vector<int>& disc_numbers) {
    std::vector<Problem> problems;
    if (disc_numbers.size() != album.tracks.size()) return problems;
    std::map<int, std::vector<int>> number_to_discs;
    for (std::size_t i = 0; i < album.tracks.size(); ++i) {
        number_to_discs[album.tracks[i].number].push_back(disc_numbers[i]);
    }
    for (const auto& [num, discs] : number_to_discs) {
        std::set<int> unique(discs.begin(), discs.end());
        if (unique.size() > 1) {
            std::string msg = "Track " + std::to_string(num) +
                " appears on multiple discs:";
            for (int d : unique) msg += " " + std::to_string(d);
            problems.push_back({Problem::Severity::Warning, msg});
        }
    }
    return problems;
}

std::vector<Problem> validate_before_split(
    const cue::Album& album,
    const std::vector<std::filesystem::path>& output_paths,
    const std::vector<int>& disc_numbers) {
    auto problems = check_output_paths(output_paths);
    auto tn = check_track_numbers(album);
    problems.insert(problems.end(), tn.begin(), tn.end());
    auto dm = check_disc_mixing(album, disc_numbers);
    problems.insert(problems.end(), dm.begin(), dm.end());

    for (const auto& p : problems) {
        if (p.severity == Problem::Severity::Error) {
            throw FlakeError("validation: " + p.message);
        }
    }
    return problems;  // only warnings remain
}

} // namespace flakepp::validation
