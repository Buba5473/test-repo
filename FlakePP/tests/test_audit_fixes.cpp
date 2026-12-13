// Flake++ — test_audit_fixes.cpp
// Integration tests for encode / recompress / find_total_samples.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/core.hpp"
#include "flakepp/presets.hpp"

#include <cstdio>
#include <filesystem>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace fs = std::filesystem;

namespace {

void test_apply_profile_effort() {
    using E = flakepp::encode::EncoderConfig;
    E cfg;
    cfg.partition.effort = 0;
    cfg.apply_profile(E::Profile::Fast);
    CHECK(cfg.partition.effort == 2);
    CHECK(cfg.compression_level == 2);
    CHECK(cfg.lpc.max_order == 4);
    // After unification with presets::apply_lossless("fast"),
    // max_candidates comes from the preset table (4), not the
    // historical 2.
    CHECK(cfg.lpc.max_candidates == 4);
    cfg.apply_profile(E::Profile::Normal);
    CHECK(cfg.partition.effort == 5);
    cfg.apply_profile(E::Profile::High);
    CHECK(cfg.partition.effort == 8);
    CHECK(cfg.compression_level == 8);
    CHECK(cfg.lpc.max_order == 12);
    CHECK(cfg.lpc.patience == true);
    cfg.apply_profile(E::Profile::VeryHigh);
    CHECK(cfg.partition.effort == 10);
    cfg.apply_profile(E::Profile::Best);
    CHECK(cfg.partition.effort == 12);
}

void test_block_count_and_find_total() {
    const auto dir = fs::temp_directory_path() / "flakepp_audit_test";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto flac = dir / "out.flac";

    std::vector<flakepp::i32> samples(4096);
    std::mt19937 rng(7);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    }
    test_util::write_wav(wav, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig ecfg;
    ecfg.block_size = 2048;
    ecfg.write_padding = true;
    flakepp::encode::encode_file(wav, flac, ecfg);

    const auto parsed = flakepp::recompress::parse_flac(flac);
    CHECK(parsed.total_samples == 4096);
    CHECK(parsed.block_count >= 2);

    const auto fast = flakepp::recompress::find_total_samples(flac);
    CHECK(fast == parsed.total_samples);
    CHECK(fast == 4096);

    fs::remove_all(dir);
}

void test_encode_roundtrip() {
    // Exercises the fixed / LPC / verbatim dispatch in encode_channel.
    const auto dir = fs::temp_directory_path() / "flakepp_audit_rt";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto flac = dir / "out.flac";

    const std::size_t n = 8192;
    std::vector<flakepp::i32> samples(n);
    double prev = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        prev = 0.95 * prev + 0.05 * (static_cast<int>(i * 37) % 200 - 100);
        samples[i] = static_cast<flakepp::i32>(prev * 500.0);
    }
    test_util::write_wav(wav, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig ecfg;
    ecfg.block_size = 2048;
    flakepp::encode::encode_file(wav, flac, ecfg);
    CHECK(flakepp::encode::verify_flac(flac));

    fs::remove_all(dir);
}


void test_preset_full_description() {
    const auto fast = flakepp::presets::describe_lossless_full("fast", false);
    CHECK(!fast.empty());
    CHECK(fast.find("fast") != std::string::npos);
    CHECK(fast.find("compression_level") != std::string::npos);

    const auto best = flakepp::presets::describe_lossless_full("best", false);
    CHECK(!best.empty());

    const auto music = flakepp::presets::describe_lossy_full("music", false);
    CHECK(!music.empty());
    CHECK(music.find("lossy") != std::string::npos);

    CHECK(flakepp::presets::describe_lossless_full("nope", false).empty());
    CHECK(flakepp::presets::describe_lossy_full("nope", false).empty());
}

void test_build_lossless_preset() {
    const auto cfg = flakepp::presets::build_lossless("high");
    CHECK(cfg.has_value());
    if (cfg) {
        CHECK(cfg->compression_level == 8);
        CHECK(cfg->lpc.max_order == 12);
        CHECK(cfg->lpc.patience == true);
        CHECK(cfg->lossy == false);
    }
    CHECK(!flakepp::presets::build_lossless("nope").has_value());
}

void test_build_lossy_preset() {
    const auto cfg = flakepp::presets::build_lossy("music");
    CHECK(cfg.has_value());
    if (cfg) {
        CHECK(cfg->lossy == true);
        CHECK(cfg->lossy_quality >= 0 && cfg->lossy_quality <= 10);
    }
    CHECK(!flakepp::presets::build_lossy("nope").has_value());
}

void test_format_encoder_config() {
    flakepp::encode::EncoderConfig cfg;
    cfg.compression_level = 7;
    cfg.block_size = 2048;
    cfg.lossy = true;
    cfg.lossy_quality = 3;

    const auto text = flakepp::presets::format_encoder_config(cfg, false);
    CHECK(!text.empty());
    CHECK(text.find("compression_level = 7") != std::string::npos);
    CHECK(text.find("block_size = 2048") != std::string::npos);
    CHECK(text.find("lossy = true") != std::string::npos);
    CHECK(text.find("lossy_quality = 3") != std::string::npos);
}

} // namespace

int main() {
    std::printf("test_audit_fixes: running ...\n");
    test_apply_profile_effort();
    test_block_count_and_find_total();
    test_encode_roundtrip();
    test_preset_full_description();
    test_build_lossless_preset();
    test_build_lossy_preset();
    test_format_encoder_config();
    if (test_util::failures() == 0) {
        std::printf("test_audit_fixes: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_audit_fixes: %d failure(s)\n",
                 test_util::failures());
    return 1;
}