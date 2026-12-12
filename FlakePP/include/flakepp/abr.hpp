// Flake++ — abr.hpp
// Adaptive effort control inspired by libldac's ABR (Apache-2.0).
// The name is a misnomer for Flake++: FLAC output size is not a
// controllable parameter — it is determined by the signal and the
// chosen effort. What this module adapts is *computational effort*
// to hit a time budget without touching the bitstream.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

namespace flakepp::abr {

struct Config {
    // Target wall-clock seconds per million input samples.
    // 0 disables ABR entirely (fixed effort is used).
    double target_seconds_per_million = 0.0;

    int initial_effort = 5;
    int min_effort     = 0;
    int max_effort     = 12;

    // Calibration: how many blocks to plan before the first adjustment.
    int calibration_blocks = 8;

    // Hysteresis (from libldac): require N consecutive over-budget
    // windows before dropping effort, and N consecutive under-budget
    // windows before raising it.
    int steady_state_count = 3;

    // Percentage over/under target before a window is counted.
    int critical_threshold_pct = 10;
};

struct State {
    int current_effort = 5;
    int steady_count   = 0;
    int direction      = 0;   // +1 = up, -1 = down, 0 = undecided

    // AIMD with congestion memory (AetherCodec SmrCtrl pattern).
    //
    // The plain hysteresis loop above has no memory of failure: it
    // climbs back to max_effort whenever the link is quiet, overruns,
    // cuts, and repeats. On a real link that is a ~25 s sawtooth, with
    // every peak costing a burst of dropped frames. These fields
    // remember where the link actually failed and refuse to climb back
    // into it until demonstrated capacity returns.
    int ceiling_effort              = 12; // learned upper bound
    int consecutive_failures        = 0;  // reset on a clean probe
    int probe_interval_windows      = 1;  // doubles per failed probe
    int clean_windows_since_failure = 0;  // resets on failure
};

// Given measured throughput, decide the next effort value.
int step(State& state, const Config& cfg,
         double measured_seconds_per_million, bool calibration_done);

// Compile-time invariant: the default effort range must match the
// encoder's accepted ladder (0..12, from lpc_order_for_effort and the
// CLI -e flag). A stray edit to Config's defaults is caught here, not
// as a mysterious clamp in step().
static_assert(Config{}.min_effort >= 0,
              "ABR min_effort must be non-negative");
static_assert(Config{}.max_effort <= 12,
              "ABR max_effort must fit the FLAC effort ladder (0..12)");
static_assert(Config{}.min_effort <= Config{}.max_effort,
              "ABR effort range is inverted");


} // namespace flakepp::abr