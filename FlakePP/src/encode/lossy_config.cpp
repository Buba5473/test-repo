// Flake++ — encode/lossy_config.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode/lossy_config.hpp"
#include "flakepp/core.hpp"
#include "flakepp/presets.hpp"

namespace flakepp::encode {

void apply_lossy_options(EncoderConfig& cfg, const LossyOptions& opts) {
    // Always sync the master flag so toggling --lossy off is safe
    // even when a preset was previously applied.
    cfg.lossy = opts.enabled;
    if (!opts.enabled) return;

    // 1. Preset first: subsequent explicit flags override its fields.
    if (!opts.profile.empty()) {
        if (!presets::apply_lossy(cfg, opts.profile)) {
            throw FlakeError(
                "--lossy-profile: unknown preset: " + opts.profile,
                ErrorCode::InvalidArgument);
        }
    }
    if (opts.quality >= 0) {
        if (opts.quality > 10) {
            throw FlakeError(
                "--lossy-quality: expected 0..10",
                ErrorCode::InvalidArgument);
        }
        cfg.lossy_quality = opts.quality;
    }

    // 2. Flags.
    cfg.lossy_a_weighting          = opts.a_weighting;
    cfg.lossy_a_weight_strength    = opts.a_weight_strength;
    cfg.lossy_spectral_weighting   = opts.spectral_weighting;
    cfg.lossy_spectral_strength    = opts.spectral_strength;
    cfg.lossy_exhaustive_k         = opts.exhaustive_k;
    cfg.lossy_vad_gate             = opts.vad_gate;
    cfg.lossy_target_ratio         = opts.target_ratio;
    cfg.lossy_noise_shaping        = opts.noise_shaping;
    cfg.lossy_psychoacoustic       = opts.psychoacoustic;
    cfg.lossy_psychoacoustic_multiscale = opts.psychoacoustic_multiscale;
    cfg.lossy_banded_lsb           = opts.banded_lsb;
    cfg.lossy_mdct_psycho          = opts.mdct_psycho;
    cfg.lossy_mdct_vad             = opts.mdct_vad;
    cfg.lossy_gradient_lsb         = opts.gradient_lsb;
    cfg.lossy_parcor_noise_floor   = opts.parcor_noise_floor;
    cfg.lossy_fast_energy          = opts.use_fast;
    cfg.lossy_bits                 = opts.bits;

    // 3. Mode.
    using LM = EncoderConfig::LossyMode;
    if (opts.mode == "fixed") {
        cfg.lossy_mode = LM::Fixed;
    } else if (opts.mode == "white") {
        cfg.lossy_mode = LM::White;
        cfg.lossy_noise_shaping = false;  // white implies no shaping
    } else if (opts.mode == "auto") {
        cfg.lossy_mode = LM::Auto;
    } else {
        throw FlakeError(
            "--lossy-mode: expected auto|fixed|white",
            ErrorCode::InvalidArgument);
    }
}

} // namespace flakepp::encode
