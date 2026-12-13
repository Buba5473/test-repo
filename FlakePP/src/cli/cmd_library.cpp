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
#include "flakepp/process.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;



namespace {

// External tools are launched via flakepp::process::run(): no shell
// is involved, so no argument quoting is needed here.
#if defined(_WIN32)
std::string shell_quote(std::string_view s) {
    if (s.find_first_of("%!\n\r") != std::string_view::npos) {
        throw FlakeError(
            "shell_quote: Windows path contains cmd.exe "
            "metacharacters (%% ! or newline)");
    }
    if (s.find_first_of(" \t\"") == std::string_view::npos) {
        return std::string(s);
    }
    std::string out = "\"";
    for (auto it = s.begin(); ; ++it) {
        unsigned backslashes = 0;
        while (it != s.end() && *it == '\\') {
            ++it;
            ++backslashes;
        }
        if (it == s.end()) {
            out.append(backslashes * 2, '\\');
            break;
        }
        if (*it == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out += '"';
        } else {
            out.append(backslashes, '\\');
            out += *it;
        }
    }
    out += '"';
    return out;
}
#else
std::string shell_quote(std::string_view s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}
#endif

struct LibStats {
    std::size_t total_files = 0;
    std::size_t verify_ok = 0;
    std::size_t verify_fail = 0;
    std::size_t recompressed = 0;
    std::size_t tagged = 0;
    flakepp::u64 total_before = 0;
    flakepp::u64 total_after = 0;
    double elapsed_seconds = 0.0;
};

LibStats run_library(const Options& opt) {
    LibStats stats;
    std::map<std::string, flakepp::replaygain::TrackGain> rg_gains;
    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;

    std::vector<fs::path> files;
    if (fs::is_directory(opt.input, ec)) {
        for (auto& entry : fs::recursive_directory_iterator(opt.input, ec)) {
            if (!entry.is_regular_file()) continue;
            if (path_excluded(opt, entry.path())) continue;
            auto ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
            if (ext == ".flac") files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    if (!opt.quiet) {
        std::cerr << "Library mode: " << files.size()
                  << " FLAC file(s)\n";
    }

    for (const auto& f : files) {
        if (flakepp::signal::is_cancelled()) break;
        ++stats.total_files;
        std::error_code size_ec;
        stats.total_before += fs::file_size(f, size_ec);

        try {
            const auto parsed = flakepp::recompress::parse_flac(f);
            if (opt.verify) {
                if (flakepp::encode::verify_flac(f)) {
                    ++stats.verify_ok;
                } else {
                    ++stats.verify_fail;
                }
            }

            if (!opt.dry_run) {
                if (opt.prune) {
                    // Drop every block except STREAMINFO and SEEKTABLE.
                    try {
                        auto parsed = flakepp::recompress::parse_flac(f);
                        const auto& mb = parsed.metadata_blocks;
                        std::vector<flakepp::u8> kept;
                        std::size_t pos = 0;
                        while (pos + 4 <= mb.size()) {
                            const int type = mb[pos] & 0x7F;
                            const flakepp::u32 len =
                                (flakepp::u32(mb[pos+1]) << 16)
                              | (flakepp::u32(mb[pos+2]) << 8)
                              |  flakepp::u32(mb[pos+3]);
                            if (pos + 4 + len > mb.size()) break;
                            if (type == 0 || type == 3) {
                                kept.insert(kept.end(),
                                    mb.begin() + static_cast<std::ptrdiff_t>(pos),
                                    mb.begin() + static_cast<std::ptrdiff_t>(pos + 4 + len));
                            }
                            pos += 4 + len;
                        }
                        // Fix last-flag on the final surviving block.
                        flakepp::metadata::finalize_last_flag(kept);
                        auto new_chain = flakepp::metadata::MetadataChain::parse(kept);
                        const auto tmp = std::filesystem::path(f.string() + ".flakepp.prune.tmp");
                        new_chain.write_new_file(f, tmp);
                        std::error_code ec2;
                        std::filesystem::rename(tmp, f, ec2);
                        if (ec2) {
                            std::filesystem::remove(tmp, ec2);
                            throw IoError("prune: rename failed: " + ec2.message());
                        }
                    } catch (const std::exception& e) {
                        std::fprintf(stderr,
                            "flakepp: library: prune %s: %s\n",
                            f.string().c_str(), e.what());
                    }
                }
                flakepp::recompress::RecompressConfig rcfg;
                rcfg.effort = (opt.effort < 0) ? 8 : opt.effort;
                // Derive LPC/partition settings from effort so
                // `library --effort N` matches `recompress -e N`.
                rcfg.max_candidates =
                    (rcfg.effort >= 10) ? 16
                  : (rcfg.effort >= 6)  ? 8 : 4;
                rcfg.patience   = (rcfg.effort >= 10);
                rcfg.exhaustive = (rcfg.effort >= 12);
                rcfg.verify = opt.verify;
                flakepp::recompress::recompress_in_place(f, rcfg);
                ++stats.recompressed;

                if (opt.tag_compression) {
                    try {
                        auto parsed2 = flakepp::recompress::parse_flac(f);
                        flakepp::metadata::MetadataChain chain =
                            flakepp::metadata::MetadataChain::parse(
                                std::span<const flakepp::u8>(
                                    parsed2.metadata_blocks.data(),
                                    parsed2.metadata_blocks.size()));
chain.merge_or_add_vorbis(
"COMPRESSION",
std::to_string(rcfg.effort));
                        const auto tag_tmp = std::filesystem::path(
                            f.string() + ".flakepp.tagtmp");
                        chain.write_new_file(f, tag_tmp);
                        std::error_code tag_ec;
                        std::filesystem::rename(tag_tmp, f, tag_ec);
                        if (tag_ec) {
                            std::filesystem::remove(tag_tmp, tag_ec);
                            throw IoError(
                                "cannot replace " + f.string() +
                                " after tagging");
                        }
                        ++stats.tagged;
                    } catch (const std::exception& e) {
                        std::fprintf(stderr,
                            "flakepp: library: cannot tag %s: %s\n",
                            f.string().c_str(), e.what());
                    }
                }

if (opt.aucdtect) {
                    std::vector<std::string> aa;
                    if (opt.aucdtect_spectrogram) aa.push_back("--spectrogram");
                    aa.push_back("-t");
                    aa.push_back(f.string());
                    (void)flakepp::process::run("aucdtect", aa);
                }
                if (opt.replaygain) {
                    try {
                        const auto blob = flakepp::io::read_all(f);
                        const auto ds = flakepp::decode::decode_stream(
                            std::span<const flakepp::u8>(blob.data(), blob.size()));
                        if (ds.channels > 0) {
                            rg_gains[f.string()] = flakepp::replaygain::analyze(
                                ds.samples, ds.channels,
                                ds.bits_per_sample, ds.sample_rate);
                        }
                    } catch (const std::exception& e) {
                        std::fprintf(stderr, "flakepp: library: rg %s: %s\n",
                                     f.string().c_str(), e.what());
                    }
                }
            }

            stats.total_after += fs::file_size(f, size_ec);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "flakepp: library: %s: %s\n",
                         f.string().c_str(), e.what());
            ++stats.verify_fail;
        }
    }

    const auto t1 = std::chrono::steady_clock::now();

    // ---- Native ReplayGain tag-write pass (replaces metaflac) ----
    if (opt.replaygain && !opt.dry_run && !rg_gains.empty()) {
        const bool album = (opt.replaygain_mode == "album");
        std::map<std::string,
                 std::vector<flakepp::replaygain::TrackGain>> bydir;
        if (album) {
            for (const auto& kv : rg_gains) {
                bydir[fs::path(kv.first).parent_path().string()]
                    .push_back(kv.second);
            }
        }
        for (const auto& kv : rg_gains) {
            const std::string& path = kv.first;
            auto gain = kv.second;
            if (album) {
                const auto& dg =
                    bydir[fs::path(path).parent_path().string()];
                if (dg.size() > 1) {
                    const auto ag =
                        flakepp::replaygain::combine_album(dg);
                    gain.album_gain_db = ag.album_gain_db;
                    gain.album_peak    = ag.album_peak;
                    gain.has_album     = true;
                }
            }
            try {
                auto parsed = flakepp::recompress::parse_flac(path);
                auto chain = flakepp::metadata::MetadataChain::parse(
                    std::span<const flakepp::u8>(
                        parsed.metadata_blocks.data(),
                        parsed.metadata_blocks.size()));
                for (const auto& tag :
                     flakepp::replaygain::render_tags(gain)) {
                    chain.merge_or_add_vorbis(tag.first, tag.second);
                }
                const auto tmp = fs::path(path + ".flakepp.rg.tmp");
                chain.write_new_file(path, tmp);
                std::error_code ec2;
                fs::rename(tmp, path, ec2);
                if (ec2) {
                    fs::remove(tmp, ec2);
                    throw flakepp::IoError("rg: rename failed");
                }
                ++stats.tagged;
            } catch (const std::exception& e) {
                std::fprintf(stderr,
                    "flakepp: library: rg tag %s: %s\n",
                    path.c_str(), e.what());
            }
        }
    }

    stats.elapsed_seconds =
        std::chrono::duration<double>(t1 - t0).count();
    return stats;
}

} // namespace


int cmd_library(const Options& opt) {
    std::error_code ec;
    if (!fs::is_directory(opt.input, ec)) {
        fail("library: input is not a directory: " + opt.input);
    }

    const LibStats stats = run_library(opt);

    if (opt.json_output) {
        std::printf("{\n"
                    "  \"files\": %zu,\n"
                    "  \"verify_ok\": %zu,\n"
                    "  \"verify_fail\": %zu,\n"
                    "  \"recompressed\": %zu,\n"
                    "  \"tagged\": %zu,\n"
                    "  \"total_before\": %llu,\n"
                    "  \"total_after\": %llu,\n"
                    "  \"elapsed_seconds\": %.6f\n}\n",
                    stats.total_files, stats.verify_ok,
                    stats.verify_fail, stats.recompressed,
                    stats.tagged,
                    static_cast<unsigned long long>(stats.total_before),
                    static_cast<unsigned long long>(stats.total_after),
                    stats.elapsed_seconds);
        return stats.verify_fail == 0 ? 0 : 1;
    }

    if (!opt.quiet) {
        std::printf("  files : %zu\n", stats.total_files);
        std::printf("  verify ok : %zu\n", stats.verify_ok);
        std::printf("  verify fail : %zu\n", stats.verify_fail);
        std::printf("  recompressed : %zu\n", stats.recompressed);
        std::printf("  tagged : %zu\n", stats.tagged);
        std::printf("  bytes before : %llu\n",
                    static_cast<unsigned long long>(stats.total_before));
        std::printf("  bytes after : %llu\n",
                    static_cast<unsigned long long>(stats.total_after));
        std::printf("  elapsed : %.3f s\n", stats.elapsed_seconds);
    }
    return stats.verify_fail == 0 ? 0 : 1;
}
} // namespace flakepp::cli
