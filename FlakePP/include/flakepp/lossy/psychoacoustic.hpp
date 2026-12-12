// Flake++ — psychoacoustic.hpp
// 24-band Bark-scale SMR cap for the lossy path (AetherCodec-inspired).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"
#include "flakepp/lpc.hpp"

#include <span>

namespace flakepp::lossy::psycho {

// Conservative SMR cap: returns k in [0, bits_per_sample - 1], an upper
// bound on how many LSBs may be zeroed on this block. Only reduces k
// relative to the caller's own heuristic; never increases it.
//
// `lpc` supplies the predictor whose residual spectrum drives the mask.
// Pass a default-constructed LpcResult when no predictor is available
// (the function then falls back to first-difference residuals).
//
// `sample_rate` sets the Bark-band edges; required so band centres land
// on physical frequencies rather than an assumed 44.1 kHz.
int smr_cap(std::span<const i32> samples,
            const lpc::LpcResult& lpc,
            int bits_per_sample,
            int sample_rate,
            bool use_multiscale = false,
            bool use_mdct_psd = false);

} // namespace flakepp::lossy::psycho
