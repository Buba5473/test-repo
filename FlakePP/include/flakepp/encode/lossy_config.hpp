// Flake++ — encode/lossy_config.hpp
// Lossy pre-processing options, extracted from the CLI so the
// option surface stays in one place.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <string>

namespace flakepp::encode {

// Bundle of CLI-driven lossy options. Kept in a separate module
// so the CLI can construct it without pulling in the lossy
// preprocessing internals (lossy.hpp, vad.hpp, mdct.hpp, etc.).
struct LossyOptions {
    bool        enabled = false;
    std::string profile;             // named preset; empty = none
    int         quality = -1;        // -1 = keep default; 0..10 overrides
    std::string mode    = "auto";    // auto|fixed|white
    int         bits    = 2;         // for fixed mode

    bool   noise_shaping     = true;
    bool   a_weighting       = false;
    double a_weight_strength = 0.5;
    bool   spectral_weighting = false;
    double spectral_strength  = 0.5;
    bool   exhaustive_k       = false;
    bool   vad_gate           = false;
    bool   psychoacoustic     = false;
    bool   psychoacoustic_multiscale = false;
    bool   banded_lsb         = false;
    bool   mdct_psycho        = false;
    bool   mdct_vad           = false;
    bool   gradient_lsb       = false;
    bool   parcor_noise_floor = true;
    bool   use_fast           = false;
    double target_ratio       = 0.0;
};

// Apply `opts` to `cfg`. Throws FlakeError on invalid input.
// No-op when `opts.enabled` is false, except that `cfg.lossy` is
// always synced to `opts.enabled`.
void apply_lossy_options(EncoderConfig& cfg, const LossyOptions& opts);

} // namespace flakepp::encode
