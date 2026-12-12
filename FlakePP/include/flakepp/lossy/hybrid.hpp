// Flake++ — hybrid.hpp
// WavPack-inspired hybrid lossy + lossless correction sidecar.
//
// Format v2 (current): Rice-coded deltas, per-block parameter.
// Format v1 (legacy):  raw i32 deltas, no compression.
// The reader accepts both; the writer always emits v2.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"

#include <filesystem>
#include <span>
#include <vector>

namespace flakepp::lossy::hybrid {

inline constexpr u32 kFormatVersion = 2;

struct HybridCorrection {
    std::vector<i32> deltas;     // original[i] - lossy[i]
    int channels    = 0;         // 0 = unknown (v1 files)
    int sample_rate = 0;
};

// True iff at least one delta is non-zero. When the lossy path left
// the signal untouched (e.g. --lossy-bits 0), the sidecar is
// mathematically all zeros and should not be written.
[[nodiscard]] bool has_lossy_distortion(const HybridCorrection& corr);

HybridCorrection compute_hybrid(std::span<const i32> original,
                                 std::span<const i32> lossy);

void apply_hybrid(std::span<i32> lossy, const HybridCorrection& corr);

// Write v2 (Rice-coded) sidecar. Creates parent directories.
void write_correction_file(const std::filesystem::path& path,
                            const HybridCorrection& corr,
                            int channels, int sample_rate);

// Read v1 or v2 sidecar; auto-detects version from the header.
HybridCorrection read_correction_file(const std::filesystem::path& path);

} // namespace flakepp::lossy::hybrid
