// Flake++ — main.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/region_decoder.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/encode/lossy_config.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/simd.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/stereo.hpp"
#include <iterator>
#if defined(_WIN32)
#  include <io.h>
#else
#  include <unistd.h>
#endif
#include "flakepp/metadata.hpp"
#include "flakepp/split.hpp"
#include "flakepp/config.hpp"
#include "flakepp/glob.hpp"
#include "flakepp/signal.hpp"
#include "flakepp/i18n.hpp"
#include "flakepp/presets.hpp"
#include "flakepp/replaygain.hpp"
#include "self_test.hpp"
#include "flakepp/wav_writer.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/cue.hpp"
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/io.hpp"
#include "flakepp/aiff.hpp"
#include "flakepp/caf.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/metadata/wave_metadata.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <map>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "options.hpp"
#include "output.hpp"
#include "batch.hpp"
#include "commands.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;

int cmd_split(const Options& opt) {
    ensure_input_exists(opt.input);
    if (opt.cue_path.empty()) {
        fail("split: --cue FILE is required");
    }
    if (opt.output.empty()) {
        fail("split: -o DIR is required");
    }

    flakepp::split::Config cfg;
    cfg.cue_path          = opt.cue_path;
    cfg.input_flac        = opt.input;
    cfg.output_dir        = opt.output;
    cfg.template_pattern  = opt.template_pattern;
    cfg.dry_run           = opt.dry_run;
    cfg.verify            = opt.verify;
    cfg.delete_source     = opt.delete_source;
    // CUE style mapping (--cue-style).
    if (opt.cue_style == "appended") {
        cfg.pregap = flakepp::split::Config::Pregap::Append;
    } else if (opt.cue_style == "prepended") {
        cfg.pregap = flakepp::split::Config::Pregap::Prepend;
    } else if (opt.cue_style == "left-out") {
        cfg.pregap = flakepp::split::Config::Pregap::Discard;
    } else {
        cfg.pregap = flakepp::split::Config::Pregap::Auto;
    }
    // HTOA mapping.
    if (opt.htoa_policy == "keep") {
        cfg.htoa = flakepp::split::Config::HtoaPolicy::Keep;
    } else if (opt.htoa_policy == "discard") {
        cfg.htoa = flakepp::split::Config::HtoaPolicy::Discard;
    } else {
        cfg.htoa = flakepp::split::Config::HtoaPolicy::Threshold;
    }
    cfg.htoa_threshold_samples =
        static_cast<flakepp::u64>(opt.htoa_threshold_ms) * 44100 / 1000;
    cfg.no_lock           = opt.no_lock;
    cfg.no_quota_check    = opt.no_quota_check;
    cfg.enable_journal    = opt.enable_journal;

    if (opt.overwrite_mode == "overwrite") {
        cfg.overwrite = flakepp::split::Config::Overwrite::Overwrite;
    } else if (opt.overwrite_mode == "fail") {
        cfg.overwrite = flakepp::split::Config::Overwrite::Fail;
    } else if (opt.overwrite_mode == "skip") {
        cfg.overwrite = flakepp::split::Config::Overwrite::Skip;
    } else {
        fail("split: --overwrite expects skip|overwrite|fail");
    }

    cfg.encoder.compression_level = (opt.effort < 0) ? 5 : opt.effort;
    cfg.encoder.block_size        = opt.block_size;

    if (!opt.quiet && !opt.json_output) {
        std::cerr << (opt.dry_run ? "Would split " : "Splitting ")
                  << opt.input << " by " << opt.cue_path
                  << " -> " << opt.output << "\n";
    }

    const auto stats = flakepp::split::split_image(cfg);

    if (opt.json_output) {
        std::printf("{\n  \"tracks\": [");
        for (std::size_t i = 0; i < stats.tracks.size(); ++i) {
            if (i > 0) std::printf(",");
            const auto& t = stats.tracks[i];
            std::printf("\n    {\"number\": %d, "
                        "\"title\": \"%s\", "
                        "\"path\": \"%s\", "
                        "\"bytes\": %llu%s}",
                        t.number,
                        escape_json(t.title).c_str(),
                        escape_json(t.output_path.string()).c_str(),
                        static_cast<unsigned long long>(t.output_bytes),
                        t.skipped ? ", \"skipped\": true" : "");
        }
        std::printf("\n  ],\n"
                    "  \"total_bytes\": %llu,\n"
                    "  \"elapsed_seconds\": %.6f\n}\n",
                    static_cast<unsigned long long>(
                        stats.total_output_bytes),
                    stats.elapsed_seconds);
        return 0;
    }

    if (!opt.quiet) {
        for (const auto& t : stats.tracks) {
            const auto name = t.output_path.filename().string();
            if (t.skipped) {
                std::printf("  [skip] %02d: %s\n",
                            t.number, name.c_str());
            } else {
                std::printf("  %02d: %-40s %8llu bytes\n", t.number,
                            name.c_str(),
                            static_cast<unsigned long long>(t.output_bytes));
            }
        }
        std::printf("  total: %zu track(s), %llu bytes, %.3f s\n",
                    stats.tracks.size(),
                    static_cast<unsigned long long>(stats.total_output_bytes),
                    stats.elapsed_seconds);
    }
    return 0;
}
} // namespace flakepp::cli
