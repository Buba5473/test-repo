// Flake++ — abr.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/abr.hpp"

#include <algorithm>

namespace flakepp::abr {

int step(State& state, const Config& cfg,
         double measured_seconds_per_million, bool calibration_done) {
    const int lo = std::clamp(cfg.min_effort, 0, 12);
    const int hi = std::clamp(cfg.max_effort, lo, 12);

    // Sanity-clamp the learned ceiling to the caller's range: a fresh
    // State starts at 12, which may exceed a lower cfg.max_effort.
    if (state.ceiling_effort > hi || state.ceiling_effort < lo) {
        state.ceiling_effort = hi;
    }
    if (state.probe_interval_windows < 1) {
        state.probe_interval_windows = 1;
    }

    if (!(cfg.target_seconds_per_million > 0.0) || hi <= lo) {
        state.current_effort = std::clamp(cfg.initial_effort, lo, hi);
        return state.current_effort;
    }
    if (!calibration_done) {
        state.current_effort = std::clamp(cfg.initial_effort, lo, hi);
        state.steady_count = 0;
        state.direction = 0;
        return state.current_effort;
    }

    const double ratio =
        measured_seconds_per_million / cfg.target_seconds_per_million;
    const double threshold = 1.0 + cfg.critical_threshold_pct / 100.0;

    if (ratio > threshold) {
        // Over budget: this effort level is too expensive. After the
        // steady-state hysteresis, drop one and remember that the
        // level we just left is not sustainable on this link.
        if (state.direction != -1) {
            state.direction = -1;
            state.steady_count = 1;
        } else {
            ++state.steady_count;
        }
        if (state.steady_count >= cfg.steady_state_count) {
            state.current_effort = std::max(lo, state.current_effort - 1);
            if (state.current_effort < state.ceiling_effort) {
                state.ceiling_effort = state.current_effort;
            }
            ++state.consecutive_failures;
            // Each repeated failure doubles the wait before the next
            // upward probe, capped so a permanent failure does not stall
            // the controller forever. A fixed interval would re-probe a
            // rung that cannot fit on every cycle — one audible overrun
            // per cycle, forever. Doubling converges instead.
            if (state.consecutive_failures >= 2) {
                state.probe_interval_windows =
                    std::min(state.probe_interval_windows * 2, 320);
            }
            state.clean_windows_since_failure = 0;
            state.steady_count = 0;
        }
    } else if (ratio < 1.0 / threshold) {
        // Under budget: room to climb, but only after "paying" for the
        // last failure if we are at or above the learned ceiling.
        ++state.clean_windows_since_failure;
        const int clean_limit = (state.current_effort >= state.ceiling_effort)
            ? state.probe_interval_windows : 1;
        if (state.clean_windows_since_failure < clean_limit) {
            state.direction = 0;
            state.steady_count = 0;
            return state.current_effort;
        }

        if (state.direction != +1) {
            state.direction = +1;
            state.steady_count = 1;
        } else {
            ++state.steady_count;
        }
        if (state.steady_count >= cfg.steady_state_count) {
            if (state.current_effort < hi) {
                state.current_effort =
                    std::min(hi, state.current_effort + 1);
                if (state.current_effort > state.ceiling_effort) {
                    // Successful probe above the learned ceiling: the
                    // link has genuinely improved. Raise the ceiling,
                    // reset the backoff, halve the probe interval.
                    state.ceiling_effort = state.current_effort;
                    state.consecutive_failures = 0;
                    state.probe_interval_windows =
                        std::max(1, state.probe_interval_windows / 2);
                }
            }
            state.clean_windows_since_failure = 0;
            state.steady_count = 0;
            state.direction = 0;
        }
    } else {
        // Within the acceptable band — reset progress counters but let
        // clean_windows_since_failure keep accumulating so a link that
        // sits quietly within the band still unlocks the next probe.
        state.steady_count = 0;
        state.direction = 0;
        ++state.clean_windows_since_failure;
    }
    return state.current_effort;
}

} // namespace flakepp::abr