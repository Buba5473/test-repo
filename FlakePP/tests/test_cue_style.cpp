// Flake++ — test_cue_style.cpp
// Tests for cue::detect_style() (ported from cuetools.net heuristics).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/cue.hpp"
#include "test_util.hpp"

#include <cstdio>

namespace {

using namespace flakepp;

void test_left_out_no_pregap() {
    const auto a = cue::parse_text(
        "FILE \"x.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    INDEX 01 03:00:00\n",
        44100);
    CHECK(a.tracks.size() == 2);
    CHECK(a.file_count == 1);
    CHECK(!a.has_pregap_directive);
    CHECK(cue::detect_style(a) == cue::Style::GapsLeftOut);
}

void test_left_out_pregap_directive() {
    const auto a = cue::parse_text(
        "FILE \"x.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    PREGAP 00:02:00\n"
        "    INDEX 01 00:00:00\n",
        44100);
    CHECK(a.has_pregap_directive);
    CHECK(cue::detect_style(a) == cue::Style::GapsLeftOut);
}

void test_file_per_track() {
    const auto a = cue::parse_text(
        "FILE \"t1.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    INDEX 01 00:00:00\n"
        "FILE \"t2.wav\" WAVE\n"
        "  TRACK 02 AUDIO\n"
        "    INDEX 01 00:00:00\n",
        44100);
    CHECK(a.file_count == 2);
    CHECK(cue::detect_style(a) == cue::Style::FilePerTrack);
}

void test_gaps_appended_htoa() {
    // Pregap of track 0 at sample 0 + subsequent pregaps → appended.
    const auto a = cue::parse_text(
        "FILE \"x.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    INDEX 00 00:00:00\n"
        "    INDEX 01 00:02:00\n"
        "  TRACK 02 AUDIO\n"
        "    INDEX 00 03:00:00\n"
        "    INDEX 01 03:02:00\n",
        44100);
    CHECK(a.file_count == 1);
    CHECK(a.tracks[0].has_pregap);
    CHECK(a.tracks[0].pregap_start_sample == 0);
    CHECK(cue::detect_style(a) == cue::Style::GapsAppended);
}

void test_gaps_prepended() {
    // No pregap on track 0, pregap on track 1 → prepended.
    const auto a = cue::parse_text(
        "FILE \"x.wav\" WAVE\n"
        "  TRACK 01 AUDIO\n"
        "    INDEX 01 00:00:00\n"
        "  TRACK 02 AUDIO\n"
        "    INDEX 00 03:00:00\n"
        "    INDEX 01 03:02:00\n",
        44100);
    CHECK(a.tracks[0].has_pregap == false);
    CHECK(a.tracks[1].has_pregap == true);
    CHECK(cue::detect_style(a) == cue::Style::GapsPrepended);
}

void test_unknown_empty() {
    const auto a = cue::parse_text("", 44100);
    CHECK(cue::detect_style(a) == cue::Style::Unknown);
}

void test_style_names() {
    CHECK(std::string(cue::style_name(cue::Style::GapsAppended)) == "appended");
    CHECK(std::string(cue::style_name(cue::Style::GapsPrepended)) == "prepended");
    CHECK(std::string(cue::style_name(cue::Style::GapsLeftOut)) == "left-out");
    CHECK(std::string(cue::style_name(cue::Style::FilePerTrack)) == "file-per-track");
    CHECK(std::string(cue::style_name(cue::Style::Unknown)) == "unknown");
}

} // namespace

int main() {
    std::printf("test_cue_style: running ...\n");
    test_left_out_no_pregap();
    test_left_out_pregap_directive();
    test_file_per_track();
    test_gaps_appended_htoa();
    test_gaps_prepended();
    test_unknown_empty();
    test_style_names();
    if (test_util::failures() == 0) {
        std::printf("test_cue_style: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_cue_style: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
