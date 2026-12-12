// Flake++ — test_abr_memory.cpp
// AetherCodec-inspired AIMD-with-memory tests.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/abr.hpp"
#include "test_util.hpp"

#include <cstdio>

using namespace flakepp::abr;

namespace {

Config make_cfg() {
    Config c;
    c.target_seconds_per_million = 1.0;
    c.initial_effort             = 8;
    c.min_effort                 = 0;
    c.max_effort                 = 12;
    c.steady_state_count         = 2;
    c.critical_threshold_pct     = 10;
    return c;
}

void test_ceiling_learns_from_failure() {
    auto cfg = make_cfg();
    State st;
    st.current_effort = 10;
    st.ceiling_effort = 12;

    for (int i = 0; i < 4; ++i) step(st, cfg, 3.0, true);
    CHECK(st.current_effort < 10);
    CHECK(st.ceiling_effort <= st.current_effort);
}

void test_probe_not_immediate_after_failure() {
    auto cfg = make_cfg();
    State st;
    st.current_effort = 10;
    st.ceiling_effort = 10;

    for (int i = 0; i < 2; ++i) step(st, cfg, 3.0, true);
    const int learned = st.ceiling_effort;
    CHECK(learned <= st.current_effort);

    // A single under-budget window must NOT climb back to the level
    // that just failed — a fresh-hysteresis controller would.
    step(st, cfg, 0.5, true);
    CHECK(st.current_effort <= learned);
}

void test_no_sawtooth_on_steady_failure() {
    // Link that cannot sustain effort > 8. A hysteresis-only
    // controller probes upward every ~2-4 windows; 500 windows would
    // be ~125 probes through the "cannot sustain" band. With backoff
    // it must stay well under 10.
    auto cfg = make_cfg();
    State st;
    st.current_effort = 8;
    st.ceiling_effort = 12;

    int probes_above_8 = 0;
    int prev = st.current_effort;
    for (int i = 0; i < 500; ++i) {
        const double measured = (st.current_effort > 8) ? 3.0 : 0.5;
        step(st, cfg, measured, true);
        if (prev <= 8 && st.current_effort > 8) ++probes_above_8;
        prev = st.current_effort;
    }
    CHECK(probes_above_8 < 10);
}

} // namespace

int main() {
    std::printf("test_abr_memory: running ...\n");
    test_ceiling_learns_from_failure();
    test_probe_not_immediate_after_failure();
    test_no_sawtooth_on_steady_failure();
    if (test_util::failures() == 0) {
        std::printf("test_abr_memory: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_abr_memory: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
