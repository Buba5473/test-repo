// Flake++ — noise_shaping.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Standalone noise shaping entry point. The main encoder path uses
// lossy::quantize_with_shaping(), which fuses rounding, masking and
// [2, -1] error feedback into one pass. This function provides the
// same shaping loop for callers that do not want the full encoder
// pipeline.

#include "flakepp/lossy.hpp"

#include <algorithm>

namespace flakepp::lossy {

void apply_noise_shaping(std::span<i32> samples, int bits_per_sample,
                          const Config& cfg) {
    if (samples.empty() || bits_per_sample <= 1) return;

    int k = 0;
    if (cfg.fixed) {
        k = std::clamp(cfg.fixed_bits, 0, bits_per_sample - 1);
    } else {
        // Approximate the LPC residual with first-order differences
        // and map its variance through the ADPCM step-depth table.
        double energy = 0.0;
        for (std::size_t i = 1; i < samples.size(); ++i) {
            const double d = static_cast<double>(samples[i]) -
                             static_cast<double>(samples[i - 1]);
            energy += d * d;
        }
        const double variance = (samples.size() > 1)
            ? energy / static_cast<double>(samples.size() - 1)
            : 0.0;
        if (variance > 0.0) {
            k = stepsize_for_energy(variance, bits_per_sample,
                                     cfg.quality);
        }
    }

    // Single source of truth for rounding, masking and error feedback.
    quantize_with_shaping(samples, k, cfg.noise_shaping);
}

} // namespace flakepp::lossy