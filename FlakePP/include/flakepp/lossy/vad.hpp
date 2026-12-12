// Flake++ — vad.hpp
// Voice Activity Detection gate for the lossy path.
//
// Idea ported from X-Codec-2.0 / NeuCodec: classify each block as
// silence, speech, or music, and adapt the LSB-zeroing depth. Speech
// gets a conservative k (formants at 300-3400 Hz are perceptually
// critical); silence gets an aggressive k (nothing to protect);
// music is left to the caller's own decision.
//
// Pure heuristic — no neural network, no external dependency. Reuses
// the LHDC V5-inspired `analyze_spectrum` from lossy.hpp. Only the
// lossy path is affected; the lossless path is untouched.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"

#include <span>

namespace flakepp::lossy::vad {

enum class Content {
    Unknown = 0,
    Silence,
    Speech,
    Music,
};

struct Profile {
    Content content = Content::Unknown;
    double speech_score = 0.0;   // [0, 1]
    double music_score = 0.0;    // [0, 1]
    bool   is_silent = false;
};

// Classify a block. Combines RMS (silence), spectral centroid and
// high-band ratio (from analyze_spectrum), and zero-crossing rate.
//
// Speech:  low-mid centroid + low HF + moderate ZCR → score >= 0.9.
// Music:   any deviation (broadband, percussion, high HF).
// Silence: RMS below -55 dBFS.
//
// `sample_rate` is reserved for future frequency-aware thresholds;
// the current heuristic is sample-rate-agnostic.
Profile analyze(std::span<const i32> samples,
                int bits_per_sample,
                int sample_rate,
                bool use_mdct = false);

// Convert a profile into a k adjustment in [-1, +3]:
//
//     Silence  → +3  (aggressive)
//     Speech   → -1  (conservative; protect formants)
//     Music    →  0  (or +1 at quality <= 4)
//     Unknown  →  0
//
// The result is always added to the caller's k and clamped to
// [0, bits_per_sample - 1].
int k_adjustment(const Profile& p, int quality);

} // namespace flakepp::lossy::vad
