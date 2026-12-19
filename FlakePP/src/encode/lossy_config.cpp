// Flake++ — encode/lossy_config.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode/lossy_config.hpp"
#include "flakepp/core.hpp"
#include "flakepp/presets.hpp"

namespace flakepp::encode {

void apply_lossy_options(EncoderConfig& cfg, const LossyOptions& opts) {
    cfg.lossy = opts.enabled;
    if (!opts.enabled) return;
    const bool has_profile = !opts.profile.empty();
    if (has_profile && !presets::apply_lossy(cfg, opts.profile)) {
        throw FlakeError("--lossy-profile: unknown preset: " + opts.profile,
                         ErrorCode::InvalidArgument);
    }
    // Only explicitly provided flags override preset fields.
    auto ex = [&](const char* flag) {
        return !has_profile || opts.explicit_flags.count(flag) != 0;
    };
    if (opts.quality >= 0) {
        if (opts.quality > 10)
            throw FlakeError("--lossy-quality: expected 0..10",
                             ErrorCode::InvalidArgument);
        cfg.lossy_quality = opts.quality;
    }
    if (ex("--a-weighting") || ex("--a-weight-strength")) {
        cfg.lossy_a_weighting       = opts.a_weighting;
        cfg.lossy_a_weight_strength = opts.a_weight_strength;
    }
    if (ex("--spectral-weighting") || ex("--spectral-strength")) {
        cfg.lossy_spectral_weighting = opts.spectral_weighting;
        cfg.lossy_spectral_strength  = opts.spectral_strength;
    }
    if (ex("--lossy-exhaustive-k")) cfg.lossy_exhaustive_k = opts.exhaustive_k;
    if (ex("--vad-gate") || ex("--mdct-vad")) cfg.lossy_vad_gate = opts.vad_gate;
    if (ex("--lossy-target-ratio")) cfg.lossy_target_ratio = opts.target_ratio;
    if (ex("--no-noise-shaping"))   cfg.lossy_noise_shaping = opts.noise_shaping;
    if (ex("--psychoacoustic") || ex("--multiscale-psycho") || ex("--mdct-psycho"))
        cfg.lossy_psychoacoustic = opts.psychoacoustic;
    if (ex("--multiscale-psycho"))
        cfg.lossy_psychoacoustic_multiscale = opts.psychoacoustic_multiscale;
    if (ex("--banded-lsb"))   cfg.lossy_banded_lsb   = opts.banded_lsb;
    if (ex("--mdct-psycho"))  cfg.lossy_mdct_psycho  = opts.mdct_psycho;
    if (ex("--mdct-vad"))     cfg.lossy_mdct_vad     = opts.mdct_vad;
    if (ex("--use-gradient-lsb")) cfg.lossy_gradient_lsb = opts.gradient_lsb;
    if (ex("--no-parcor-noise-floor"))
        cfg.lossy_parcor_noise_floor = opts.parcor_noise_floor;
    if (ex("--lossy-fast")) cfg.lossy_fast_energy = opts.use_fast;
    if (ex("--lossy-bits")) cfg.lossy_bits = opts.bits;
    if (ex("--lossy-mode")) {
        using LM = EncoderConfig::LossyMode;
        if (opts.mode == "fixed")      cfg.lossy_mode = LM::Fixed;
        else if (opts.mode == "white") { cfg.lossy_mode = LM::White;
                                         cfg.lossy_noise_shaping = false; }
        else if (opts.mode == "auto")  cfg.lossy_mode = LM::Auto;
        else throw FlakeError("--lossy-mode: expected auto|fixed|white",
                              ErrorCode::InvalidArgument);
    }
}
} // namespace flakepp::encode