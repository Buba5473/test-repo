// Flake++ — cmd_library.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"
#include "flakepp/process.hpp"
#include "flakepp/lock.hpp"
#include "flakepp/journal.hpp"
#include "flakepp/disk.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;



namespace {

// External tools are launched via flakepp::process::run(): no shell
// is involved, so no argument quoting is needed here.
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
const std::vector<std::string> exts = {".flac", ".oga"};
    auto files = collect_files(opt.input, exts, opt);
    if (!opt.quiet) {
        std::cerr << "Library mode: " << files.size()
                  << " FLAC file(s)\n";
    }

    bool aucdtect_ok = true;
if (opt.aucdtect) { // probe PATH once, not per file
const auto probe = flakepp::process::run("aucdtect", {});
aucdtect_ok = probe.started;
if (!aucdtect_ok)
std::fprintf(stderr, "flakepp: library: aucdtect not found in PATH; skipping\n");
}

std::unique_ptr<DirectoryLock> lock;
if (!opt.dry_run && !opt.no_lock)
lock = std::make_unique<DirectoryLock>(opt.input);
std::unique_ptr<journal::Journal> jr;
if (!opt.dry_run && opt.enable_journal)
jr = std::make_unique<journal::Journal>(fs::path(opt.input) / ".flakepp.journal");
if (!opt.dry_run && opt.recompress_library && !opt.no_quota_check) {
u64 need = 0;
for (const auto& f : files) { std::error_code ec; need += fs::file_size(f, ec); }
disk::check_space(opt.input, need);
}
for (const auto& f : files) {
        if (flakepp::signal::is_cancelled()) break;
        ++stats.total_files;
// Metadata rewrite passes use MetadataChain::write_new_file,
        // which is native-FLAC only. Skip them for Ogg inputs.
        const std::string ext_l = f.extension().string();
        const bool native_container =
            (ext_l != ".oga" && ext_l != ".ogg"
             && ext_l != ".OGA" && ext_l != ".OGG");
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
if (opt.prune && native_container) {
                    // Drop every block except STREAMINFO and SEEKTABLE.
                    try {
                        auto parsed = flakepp::recompress::parse_flac(f);
                        const auto& mb = parsed.metadata_blocks;
                        std::vector<flakepp::u8> kept;
std::size_t pos = 0;
while (auto h = flakepp::metadata::read_block_header(mb, pos)) {
if (h->type == 0 || h->type == 3) {
kept.insert(kept.end(),
mb.begin() + static_cast<std::ptrdiff_t>(h->header_offset),
mb.begin() + static_cast<std::ptrdiff_t>(h->header_offset + 4 + h->length));
}
if (h->is_last) break;
}
                        // Fix last-flag on the final surviving block.
                        flakepp::metadata::finalize_last_flag(kept);
                        auto new_chain = flakepp::metadata::MetadataChain::parse(kept);
                        const auto tmp = std::filesystem::path(f.string() + ".flakepp.prune.tmp");
                        if (jr) jr->record_modified(f);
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
rcfg.max_candidates =
(rcfg.effort >= 10) ? 16 : (rcfg.effort >= 6) ? 8 : 4;
rcfg.patience   = (rcfg.effort >= 10);
rcfg.exhaustive = (rcfg.effort >= 12);
rcfg.verify = opt.verify;
// canonical-recompress-block
if (opt.recompress_library) {
if (jr) jr->record_modified(f);
flakepp::recompress::recompress_in_place(f, rcfg);
++stats.recompressed;
}

if (opt.tag_compression && native_container) {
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
                        if (jr) jr->record_modified(f);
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
                        auto blob = flakepp::io::read_all(f);
                        if (blob.size() >= 4 && blob[0] == 'O' &&
                            blob[1] == 'g' && blob[2] == 'g' && blob[3] == 'S')
                            blob = flakepp::ogg::unwrap_flac(blob);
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
const std::string pext = fs::path(path).extension().string();
            if (pext == ".oga" || pext == ".ogg"
                || pext == ".OGA" || pext == ".OGG") continue;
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
                if (jr) jr->record_modified(path);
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

    if (jr) jr->commit();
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
    ensure_effort((opt.effort < 0) ? 8 : opt.effort);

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
