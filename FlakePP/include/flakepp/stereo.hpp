// Flake++ — stereo.hpp
// Mid/Side декорреляция стерео. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/lpc.hpp"

#include <span>
#include <vector>

namespace flakepp::stereo {

enum class Mode : int {
    Independent = 0,   // L, R как есть
    LeftSide    = 1,   // L, (L-R)
    RightSide   = 2,   // R, (L-R)
    MidSide     = 3,   // (L+R)>>1, (L-R)
};

// Соответствующий 4-битный код channel assignment в FLAC-фрейме.
//   0..7  — independent, N-1 каналов
//        (Independent stereo uses code 1: 2 channels - 1)
//   8     — left/side
//   9     — right/side
//   10    — mid/side
// FLAC frame header code: 0..7 independent (N-1 channels), 8/9/10 stereo
// decorrelation. Independent stereo therefore uses code 1 (2 channels).
inline int channel_code(Mode m) noexcept {
    switch (m) {
        case Mode::Independent: return 1;
        case Mode::LeftSide:    return 8;
        case Mode::RightSide:   return 9;
        case Mode::MidSide:     return 10;
    }
    return 0;
}

// Разбиение интерливных сэмплов на каналы. bits — знаковая битность
// каналов; для side-канала возвращается bits+1.
struct Splits {
    std::vector<i32> a;      // канал 0 (L / R / mid)
    std::vector<i32> b;      // канал 1 (R / side / side)
    int bits_a = 0;
    int bits_b = 0;
};

Splits split(std::span<const i32> interleaved, int channels, int bits,
             Mode mode);

// per-pair channel coupling analysis.
// Computes Pearson correlation between two channels and suggests
// the best stereo mode. For streams with more than two channels,
// FLAC requires Independent coding, so the suggestion is only
// advisory; the analysis is exposed for diagnostics and for
// two-channel streams where it directly informs mode selection.
struct PairInfo {
    double correlation = 0.0;   // [-1, 1]
    Mode suggested = Mode::Independent;
};

// Diagnostics only. choose_mode_adaptive() performs its own
// correlation prefilter.
// Diagnostic-only: the codec itself does not call this; it is
// exposed for tools (flacdiff, external analysers).
PairInfo analyze_channel_pair(std::span<const i32> a,
                              std::span<const i32> b);

// Fast stereo mode selection via channel covariance
// (HALAC-inspired). Evaluates the four standard FLAC modes in
// O(N) using covariance estimates instead of running the full
// LPC search for each candidate.
// Encoder-side helper: only used when the caller opts into the
// loose-stereo path (CLI --loose-stereo, EncoderConfig::loose_stereo).
Mode choose_mode_fast(std::span<const i32> interleaved, int bits);

// VLAK-inspired adaptive mode selection: evaluates all four FLAC
// stereo modes with real LPC bit-estimation and returns the best,
// together with the LPC results already computed for the winning
// mode's two channels. Callers can pass these as hints to
// plan_channel() to avoid a redundant LPC pass.
struct ModeChoice {
    Mode mode = Mode::Independent;
    lpc::LpcResult lpc_a;  // channel 0 of the winning mode
    lpc::LpcResult lpc_b;  // channel 1
};

[[nodiscard]] ModeChoice choose_mode_adaptive(
    std::span<const i32> interleaved, int bits,
    const lpc::SearchConfig& lpc_cfg);


// Обратное преобразование.
void merge(std::span<const i32> a, std::span<const i32> b, int bits,
           Mode mode, std::span<i32> interleaved_out);

} // namespace flakepp::stereo