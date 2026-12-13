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

int cmd_recompress(const Options& opt) {
    if (opt.dry_run) {
        if (opt.recursive && fs::is_directory(opt.input)) {
            std::size_t n = 0;
            for (const auto& e :
                 fs::recursive_directory_iterator(opt.input)) {
                if (!e.is_regular_file()) continue;
                if (path_excluded(opt, e.path())) continue;
                const auto ext = e.path().extension().string();
                if (ext == ".flac" || ext == ".FLAC") {
                    ++n;
                    if (!opt.quiet) std::printf(
                        "  would recompress %s\n",
                        e.path().string().c_str());
                }
            }
            if (!opt.quiet) std::printf("  total: %zu file(s)\n", n);
            return 0;
        }
        ensure_input_exists(opt.input);
        const auto parsed =
            flakepp::recompress::parse_flac(opt.input);
        if (!opt.quiet) {
            std::printf("  would recompress %llu samples, %d ch, %d bps\n",
                static_cast<unsigned long long>(parsed.total_samples),
                parsed.channels, parsed.bits_per_sample);
        }
        return 0;
    }

    // Batch-режим: если --recursive и вход — каталог.
    if (opt.recursive && fs::is_directory(opt.input)) {
        std::vector<fs::path> flacs;
        for (auto& entry : fs::recursive_directory_iterator(opt.input)) {
            if (!entry.is_regular_file()) continue;
            if (path_excluded(opt, entry.path())) continue;
            const auto ext = entry.path().extension().string();
            if (ext == ".flac" || ext == ".FLAC") {
                flacs.push_back(entry.path());
            }
        }
        if (!opt.quiet) {
            std::cerr << "Batch mode: " << flacs.size()
                      << " FLAC file(s)\n";
        }

        return parallel_batch(flacs, opt.jobs,
                              [&](const fs::path& f) -> int {
            Options sub = opt;
            sub.recursive = false;
            sub.input = f.string();
            if (!opt.in_place) {
                if (sub.output.empty()) {
                    std::cerr << "skip " << f
                              << ": --recursive requires "
                              << "--in-place or -o DIR\n";
                    return 1;
                }
                sub.output =
                    (fs::path(opt.output) / f.filename()).string();
            }
            return cmd_recompress(sub);
        });
    }

    ensure_input_exists(opt.input);

    const int effort = (opt.effort < 0) ? 10 : opt.effort;
    ensure_effort(effort);

    flakepp::recompress::RecompressConfig cfg;
    cfg.effort         = effort;
    cfg.max_candidates = (effort >= 10) ? 16 : (effort >= 6 ? 8 : 4);
    cfg.patience       = (effort >= 10);
    cfg.exhaustive     = (effort >= 12);
    cfg.reuse_frames   = !opt.no_reuse;
    cfg.keep_metadata  = !opt.drop_metadata;
    cfg.verify         = opt.verify;
    cfg.block_size     = opt.block_size;

    if (opt.in_place) {
        if (!opt.quiet) {
            std::cerr << "Recompressing " << opt.input
                      << " in place (effort " << effort << ")\n";
        }
        const auto stats =
            flakepp::recompress::recompress_in_place(opt.input, cfg);
        if (!opt.quiet) {
            std::printf("  input size   : %llu bytes\n",
                static_cast<unsigned long long>(stats.input_bytes));
            std::printf("  output size  : %llu bytes\n",
                static_cast<unsigned long long>(stats.output_bytes));
            std::printf("  elapsed      : %.3f s\n", stats.elapsed_seconds);
        }
        return 0;
    }

    if (opt.output.empty()) fail("recompress: missing output file");
    ensure_output_writable(opt.output, opt.force);

    if (!opt.quiet) {
        std::cerr << "Recompressing " << opt.input << " -> " << opt.output
                  << " (effort " << effort << ")\n";
    }

    const auto stats =
        flakepp::recompress::recompress_file(opt.input, opt.output, cfg);

    if (opt.tag_compression && !opt.dry_run) {
        try {
auto parsed = flakepp::recompress::parse_flac(opt.output);
flakepp::metadata::MetadataChain chain =
flakepp::metadata::MetadataChain::parse(
std::span<const flakepp::u8>(
parsed.metadata_blocks.data(),
parsed.metadata_blocks.size()));
// Merge into the existing VC block instead of
// creating a second one (most readers only see
// the first VC block).
chain.merge_or_add_vorbis(
"COMPRESSION", std::to_string(effort));
            const auto tag_tmp = std::filesystem::path(
                opt.output + ".flakepp.tagtmp");
            chain.write_new_file(opt.output, tag_tmp);
            std::error_code tag_ec;
            std::filesystem::rename(tag_tmp, opt.output, tag_ec);
            if (tag_ec) {
                std::filesystem::remove(tag_tmp, tag_ec);
                throw IoError(
                    "cannot replace " + opt.output +
                    " after tagging");
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr,
                "flakepp: warning: cannot add COMPRESSION tag: %s\n",
                e.what());
        }
    }

    if (!opt.quiet) {
        std::printf("  input size      : %llu bytes\n",
            static_cast<unsigned long long>(stats.input_bytes));
        std::printf("  output size     : %llu bytes\n",
            static_cast<unsigned long long>(stats.output_bytes));
        std::printf("  frames reused   : %llu\n",
            static_cast<unsigned long long>(stats.frames_reused));
        std::printf("  frames recoded  : %llu\n",
            static_cast<unsigned long long>(stats.frames_reencoded));
        std::printf("  elapsed         : %.3f s\n", stats.elapsed_seconds);
    }

    return 0;
}
} // namespace flakepp::cli
