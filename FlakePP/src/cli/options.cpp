// Flake++ — options.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;


// Reject flags that make no sense for the selected command.
// Uses i18n::flag_is_known() as the CliSpec registry: every
// flag mentioned here must be registered in kArgs, and any
// new flag added to parse_args() should ideally be validated
// here too. Warnings only (stderr); never aborts.


// ===========================================================================
// Разбор аргументов
// ===========================================================================

// Map short flags to their canonical long form so the
// validator works with a single representation.
// Recorded by the --simd pre-scan (which runs before Options exists)
// so `simd` / diagnostics can report what the user asked for.
static std::string g_forced_simd;

static const std::map<std::string_view, std::string_view> kShortFlagMap = {
    {"-h", "--help"},       {"-e", "--effort"},
    {"-b", "--block-size"}, {"-o", "--output"},
    {"-f", "--force"},      {"-v", "--verify"},
    {"-q", "--quiet"},      {"-r", "--recursive"},
    {"-j", "--jobs"},
};

// ===== Options layout =====
//
// Intentionally kept as a single flat struct (not grouped
// into CommonOptions/EncodeOptions/... sub-structs) for
// two reasons:
//   1. Adding a new flag is a one-line change; migrating
//      to sub-structs would require updating ~200 call
//      sites in cmd_* functions.
//   2. The regex patchers rely on stable, sibling lines to
//      insert fields; nested braces make that fragile.
//
// Logical groups are marked with `// ===== GROUP: X =====`
// markers so navigation stays fast. Cross-cutting fields
// (`--recursive`, `--jobs`, `--dry-run`) live in `common`.
//
// The full sub-struct refactor is tracked as a separate
// task; validation across commands is provided at runtime
// by validate_options_for_command() below.

[[noreturn]] void fail(std::string_view msg) {
    std::cerr << "flakepp: error: " << msg << '\n';
    std::exit(1);
}

int parse_int(std::string_view what, std::string_view s) {
    try {
        std::size_t pos = 0;
        const int v = std::stoi(std::string(s), &pos);
        if (pos != s.size()) throw std::invalid_argument("");
        return v;
    } catch (...) {
        fail(std::string("invalid ") + std::string(what) + ": '" +
             std::string(s) + "'");
    }
}

void validate_options_for_command(const struct Options& opt) {
    const auto& cmd = opt.command;
    auto warn = [&](const char* flag, const char* expected) {
        std::fprintf(stderr,
            "flakepp: warning: %s has no effect for '%s' "
            "(expected: %s)\n",
            flag, cmd.c_str(), expected);
    };
    auto used = [&](const char* flag) {
        return opt.explicit_flags.count(flag) != 0;
    };
    // decode-only flags
    if (cmd != "decode") {
        if (used("--decode-range"))      warn("--decode-range", "decode");
        if (used("--format"))            warn("--format", "decode");
        if (used("--md5-check"))         warn("--md5-check", "decode");
        if (used("--no-md5-check"))      warn("--no-md5-check", "decode");
        if (used("--preserve-wave"))     warn("--preserve-wave", "decode");
        if (used("--no-preserve-wave"))  warn("--no-preserve-wave", "decode");
    }
    // info-only flags
    if (cmd != "info") {
        if (used("--info-properties"))      warn("--info-properties", "info");
        if (used("--ape-verify"))           warn("--ape-verify", "info");
        if (used("--ape-md5"))              warn("--ape-md5", "info");
        if (used("--ape-tags"))             warn("--ape-tags", "info");
        if (used("--info-incremental"))     warn("--info-incremental", "info");
        if (used("--info-stereo-analysis")) warn("--info-stereo-analysis", "info");
    }
    // recompress-only flags
    if (cmd != "recompress") {
        if (used("--in-place"))         warn("--in-place", "recompress");
        if (used("--no-reuse"))         warn("--no-reuse", "recompress");
        if (used("--drop-metadata"))    warn("--drop-metadata", "recompress");
        if (used("--tag-compression"))  warn("--tag-compression", "recompress");
    }
    // split-only flags
    if (cmd != "split") {
        if (used("--cue"))           warn("--cue", "split");
        if (used("--overwrite"))     warn("--overwrite", "split");
        if (used("--delete-source")) warn("--delete-source", "split");
        if (used("--prepend-pregap")) warn("--prepend-pregap", "split");
        if (used("--discard-pregap")) warn("--discard-pregap", "split");
        if (used("--cue-style"))     warn("--cue-style", "split");
        if (used("--htoa"))          warn("--htoa", "split");
        if (used("--htoa-threshold")) warn("--htoa-threshold", "split");
    }
    if (cmd != "library" && used("--recompress"))
warn("--recompress", "library");
// library-only flags (--replaygain is valid for both
    // `library` and `encode`).
    if (cmd != "library") {
        if (used("--aucdtect"))            warn("--aucdtect", "library");
        if (used("--aucdtect-spectrogram")) warn("--aucdtect-spectrogram", "library");
        if (used("--prune"))               warn("--prune", "library");
        if (cmd != "encode" && used("--replaygain"))
            warn("--replaygain", "library or encode");
    }
}

bool path_excluded(const Options& opt, const std::filesystem::path& p) {
    if (opt.exclude_patterns.empty()) return false;
    const std::string s = p.generic_string();
    for (const auto& pat : opt.exclude_patterns) {
        if (flakepp::glob::matches(pat, s)) return true;
    }
    return false;
}

std::optional<Options> parse_args(int argc, char** argv) {
    if (argc < 2) return std::nullopt;

    // Pre-scan for --config before parsing other flags.
    std::string config_path;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--config" && i + 1 < argc) {
            config_path = argv[i + 1];
            ++i;
        }
        else if (std::string_view sv = argv[i];
                 sv.size() > 9 &&
                 sv.substr(0, 9) == "--config=") {
            config_path = std::string(sv.substr(9));
        }
    }

    // Pre-scan for --lang. Must apply before any help text is
    // generated, so it runs before the main argv loop.
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--lang" && i + 1 < argc) {
            flakepp::i18n::set_lang(flakepp::i18n::parse_lang(argv[++i]));
        } else if (a.size() > 7 && a.substr(0, 7) == "--lang=") {
            flakepp::i18n::set_lang(
                flakepp::i18n::parse_lang(a.substr(7)));
        }
    }

    // Pre-scan for --simd. Same rationale as --lang: the
    // dispatch level affects every subsequent call.
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        std::string_view v;
        if (a == "--simd" && i + 1 < argc) {
            v = argv[++i];
        } else if (a.size() > 7 && a.substr(0, 7) == "--simd=") {
            v = a.substr(7);
        } else {
            continue;
        }
        g_forced_simd.assign(v);
        using flakepp::simd::Level;
                if (v == "scalar")      flakepp::simd::set_level(Level::Scalar);
        else if (v == "sse41")  flakepp::simd::set_level(Level::Sse41);
        else if (v == "avx2")   flakepp::simd::set_level(Level::Avx2);
else if (v == "avx512") flakepp::simd::set_level(Level::Avx512);
        else if (v == "neon")   flakepp::simd::set_level(Level::Neon);
else fail("--simd: expected scalar|sse41|avx2|avx512|neon");
    }

    flakepp::config::Document doc;
    if (!config_path.empty()) {
        try {
            doc.load(config_path);
        } catch (const std::exception& e) {
            fail(std::string("--config: ") + e.what());
        }
    }

    Options opt;
        opt.simd_level = g_forced_simd;
    opt.effort = doc.get_int("encoder", "effort", opt.effort);
    opt.block_size = doc.get_int("encoder", "block_size", opt.block_size);
    opt.jobs = doc.get_int("global", "jobs", opt.jobs);
    opt.no_lock = doc.get_bool("global", "no_lock", opt.no_lock);
    opt.no_quota_check = doc.get_bool(
        "global", "no_quota_check", opt.no_quota_check);
    opt.json_output = doc.get_bool("global", "json", opt.json_output);
    opt.template_pattern = doc.get_string(
        "split", "template", opt.template_pattern);
opt.verify = doc.get_bool("global", "verify", opt.verify);
opt.force = doc.get_bool("global", "force", opt.force);
opt.quiet = doc.get_bool("global", "quiet", opt.quiet);
opt.profile = doc.get_string("encoder", "profile", opt.profile);
opt.no_seektable = doc.get_bool("encoder", "no_seektable", opt.no_seektable);
opt.padding_size = doc.get_int("encoder", "padding_size", opt.padding_size);
opt.seektable_points = doc.get_int("encoder", "seektable_points", opt.seektable_points);

    std::vector<std::string> positional;

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];

        auto need_value = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= argc) {
                fail(std::string("missing value for ") + std::string(flag));
            }
            return argv[++i];
        };

        if (a == "--") { // separator: remaining args are positional
for (++i; i < argc; ++i) positional.emplace_back(argv[i]);
break;
} else if (a == "--self-test") {
            opt.self_test = true;
        } else if (a == "--version") {
            opt.version_only = true;
        } else if (a == "-h" || a == "--help") {
            opt.help = true;
        } else if (a.size() > 7 && a.substr(0, 7) == "--help=") {
            opt.help = true;
            opt.help_topic = std::string(a.substr(7));
        } else if (a == "--help-list") {
            opt.help = true;
            opt.help_index_only = true;
        } else if (a == "--lang") {
            (void)need_value(a);  // already applied by pre-scan
        } else if (a.size() > 7 && a.substr(0, 7) == "--lang=") {
            // no-op: --lang was pre-scanned
        } else if (a == "-e" || a == "--effort") {
            opt.effort = parse_int("effort", need_value(a));
        } else if (a == "-b" || a == "--block-size") {
            const std::string bs_str(need_value(a));
            if (bs_str == "auto") {
                opt.block_size = 0;  // adaptive, derived from sample rate
            } else {
                opt.block_size = parse_int("block size", bs_str);
                if (opt.block_size < 16 || opt.block_size > 65535) {
                fail("--block-size: expected 16..65535 or 'auto'");
                }
            }
        } else if (a == "-o" || a == "--output") {
            opt.output = std::string(need_value(a));
        } else if (a == "-f" || a == "--force") {
            opt.force = true;
        } else if (a == "-v" || a == "--verify") {
            opt.verify = true;
        } else if (a == "-q" || a == "--quiet") {
            opt.quiet = true;
        } else if (a == "--variable-block") {
            opt.variable_block = true;
        } else if (a == "--ogg") {
            opt.ogg_container = true;
        } else if (a == "--tag") {
            opt.tags.emplace_back(std::string(need_value(a)));
        } else if (a == "--picture") {
            opt.pictures.emplace_back(std::string(need_value(a)));
        } else if (a == "--cuesheet") {
            opt.cuesheet_path = std::string(need_value(a));
        } else if (a == "--stereo") {
            opt.stereo_mode = std::string(need_value(a));
        } else if (a == "--loose-stereo") {
            opt.loose_stereo = true;
        } else if (a == "--windows") {
            opt.windows = true;
        } else if (a == "--lpc-window") {
            opt.lpc_window = std::string(need_value(a));
        } else if (a == "--profile") {
            opt.profile = std::string(need_value(a));
        } else if (a == "--abr" ||
                   (a.size() > 6 && a.substr(0, 6) == "--abr=")) {
            opt.abr = true;
            // Three accepted forms:
            //   --abr           bare, keeps previous target or 2.0
            //   --abr=1.5       inline value (unambiguous)
            //   --abr 1.5       greedy numeric token (same as above)
            // A bare --abr followed by another option (e.g.
            // --abr --lossy) leaves the value at its default and
            // does NOT consume --lossy: the numeric-token check
            // below must reject non-numbers cleanly.
            std::string_view abr_value;
            if (a.size() > 6) {
                abr_value = a.substr(6);  // --abr=N
            } else if (i + 1 < argc) {
                const std::string_view next = argv[i + 1];
                try {
                    std::size_t consumed = 0;
                    (void)std::stod(std::string(next), &consumed);
                    if (consumed == next.size() && !next.empty()) {
                        abr_value = next;
                        ++i;
                    }
                } catch (...) {
                    // Not a number: leave at default.
                }
            }
            if (!abr_value.empty()) {
                try {
                    opt.abr_target = std::stod(std::string(abr_value));
                } catch (...) {
                    fail("--abr: expected seconds per million samples");
                }
                if (!(opt.abr_target > 0.0)) {
                    fail("--abr: value must be > 0");
                }
            } else if (!(opt.abr_target > 0.0)) {
                opt.abr_target = 2.0;  // default: 2 s / M samples
            }
        } else if (a == "--abr-target") {
            opt.abr = true;
            try {
                opt.abr_target =
                    std::stod(std::string(need_value(a)));
            } catch (...) {
                fail("--abr-target: expected seconds per million samples");
            }
        } else if (a == "--joint-partitions") {
            opt.joint_partitions = true;
        } else if (a == "--recursive" || a == "-r") {
            opt.recursive = true;
        } else if (a == "-j" || a == "--jobs") {
            opt.jobs = parse_int("jobs", need_value(a));
            if (opt.jobs < 0) fail("--jobs must be >= 0");
        } else if (a == "--lossy") {
            opt.lossy = true;
            if (i + 1 < argc) {
                // The optional quality argument is a bare
                // non-negative integer (0..10). A filename
                // such as "5.wav" is not consumed. Values
                // outside 0..10 are rejected explicitly, so
                // e.g. "--lossy 100" fails instead of falling
                // through to a positional argument.
                const std::string_view next = argv[i + 1];
                bool all_digits = !next.empty();
                for (char c : next) {
                    if (c < '0' || c > '9') {
                        all_digits = false;
                        break;
                    }
                }
                if (all_digits) {
                    const int q = parse_int("lossy quality",
                                            need_value(a));
                    if (q < 0 || q > 10) {
                        fail("--lossy: quality must be 0..10");
                    }
                    opt.lossy_quality_override = q;
                }
            }
        } else if (a == "--lossy-quality") {
            opt.lossy = true;
            opt.lossy_quality_override =
                parse_int("lossy quality", need_value(a));
            if (opt.lossy_quality_override < 0 ||
                opt.lossy_quality_override > 10) {
                fail("--lossy-quality: expected 0..10");
            }
        } else if (a == "--lossy-profile") {
            opt.lossy = true;
            opt.lossy_profile = std::string(need_value(a));
        } else if (a == "--verbose") {
            opt.verbose = true;
        } else if (a == "--dump-config") {
            opt.dump_config = true;
        } else if (a == "--list-presets") {
            opt.list_presets = true;
        } else if (a == "--lossy-mode") {
            opt.lossy_mode = std::string(need_value(a));
        } else if (a == "--lossy-bits") {
            opt.lossy_bits = parse_int("lossy bits", need_value(a));
        } else if (a == "--no-noise-shaping") {
            opt.no_noise_shaping = true;
        } else if (a == "--tap-quant") {
            opt.tap_quant = true;
        } else if (a == "--lossy-fast") {
            opt.lossy = true;
            opt.lossy_fast = true;
        } else if (a == "--parcor") {
            opt.parcor_quant = true;
        } else if (a == "--with-correction") {
            opt.lossy = true;
            opt.hybrid_correction_path =
                std::string(need_value(a));
        } else if (a == "--hybrid-target-bytes") {
            opt.hybrid_target_bytes =
                parse_int("hybrid target bytes", need_value(a));
            if (opt.hybrid_target_bytes < 0)
                fail("--hybrid-target-bytes: must be >= 0");
        } else if (a == "--lookahead") {
            opt.lookahead = parse_int("lookahead", need_value(a));
        } else if (a == "--psychoacoustic") {
            opt.psychoacoustic_cap = true;
        } else if (a == "--multiscale-psycho") {
            opt.psychoacoustic_cap = true;
            opt.psychoacoustic_multiscale = true;
        } else if (a == "--banded-lsb") {
            opt.lossy = true;
            opt.banded_lsb = true;
        } else if (a == "--mdct-psycho") {
            opt.lossy = true;
            opt.psychoacoustic_cap = true;
            opt.mdct_psycho = true;
        } else if (a == "--mdct-vad") {
            opt.lossy = true;
            opt.lossy_vad_gate = true;
            opt.mdct_vad = true;
        } else if (a == "--vbs-strategy") {
            opt.vbs_strategy = std::string(need_value(a));
        } else if (a == "--vbs-merge") {
            opt.vbs_merge_threshold =
                parse_int("vbs merge", need_value(a));
        } else if (a == "--vbs-tweak") {
            opt.vbs_tweak_threshold =
                parse_int("vbs tweak", need_value(a));
        } else if (a == "--peakset-window") {
            opt.peakset_window_millions =
                parse_int("peakset window", need_value(a));
        } else if (a == "--queue-size") {
            opt.queue_size =
                parse_int("queue size", need_value(a));
        } else if (a == "--a-weighting") {
            opt.lossy_a_weighting = true;
        } else if (a == "--a-weight-strength") {
            opt.lossy_a_weighting = true;
            try { opt.lossy_a_weight_strength =
                std::stod(std::string(need_value(a))); }
            catch (...) { fail("--a-weight-strength: expected number"); }
        } else if (a == "--spectral-weighting") {
            opt.lossy_spectral_weighting = true;
        } else if (a == "--spectral-strength") {
            opt.lossy_spectral_weighting = true;
            try { opt.lossy_spectral_strength =
                std::stod(std::string(need_value(a))); }
            catch (...) { fail("--spectral-strength: expected number"); }
        } else if (a == "--rice-estimator") {
            opt.rice_estimator = std::string(need_value(a));
            if (opt.rice_estimator != "skewed" &&
                opt.rice_estimator != "histogram" &&
                opt.rice_estimator != "fast" &&
                opt.rice_estimator != "adaptive" &&
                opt.rice_estimator != "recursive" &&
opt.rice_estimator != "variance") {
                fail("--rice-estimator: expected "
                     "skewed|histogram|fast|adaptive|recursive|variance");
            }
        } else if (a == "--vad-gate") {
            opt.lossy_vad_gate = true;
            opt.lossy = true;
        } else if (a == "--lossy-exhaustive-k") {
            opt.lossy_exhaustive_k = true;
        } else if (a == "--lossy-target-ratio") {
            opt.lossy = true;
            try { opt.lossy_target_ratio =
                std::stod(std::string(need_value(a))); }
            catch (...) { fail("--lossy-target-ratio: expected number"); }
            if (!(opt.lossy_target_ratio > 0.0) ||
                opt.lossy_target_ratio > 1.0) {
                fail("--lossy-target-ratio: must be in (0.0, 1.0]");
            }
        } else if (a == "--stochastic-lpc") {
            opt.stochastic_lpc = true;
        } else if (a == "--stream") {
            opt.stream = true;
        } else if (a == "--in-place") {
            opt.in_place = true;
        } else if (a == "--cue") {
            opt.cue_path = std::string(need_value(a));
        } else if (a == "--template") {
            opt.template_pattern = std::string(need_value(a));
        } else if (a == "--overwrite") {
            opt.overwrite_mode = std::string(need_value(a));
        } else if (a == "--dry-run") {
            opt.dry_run = true;
        } else if (a == "--json") {
            opt.json_output = true;
        } else if (a == "--config") {
            opt.config_path = std::string(need_value(a));
        } else if (a == "--exclude") {
            opt.exclude_patterns.emplace_back(need_value(a));
        } else if (a == "--delete-source") {
            opt.delete_source = true;
        } else if (a == "--prepend-pregap") {
            opt.prepend_pregap = true;
            if (opt.cue_style == "auto") opt.cue_style = "prepended";
        } else if (a == "--cue-style") {
            opt.cue_style = std::string(need_value(a));
            if (opt.cue_style != "auto" &&
                opt.cue_style != "appended" &&
                opt.cue_style != "prepended" &&
                opt.cue_style != "left-out") {
                fail("--cue-style: expected auto|appended|prepended|left-out");
            }
        } else if (a == "--htoa") {
            opt.htoa_policy = std::string(need_value(a));
            if (opt.htoa_policy != "keep" &&
                opt.htoa_policy != "discard" &&
                opt.htoa_policy != "auto") {
                fail("--htoa: expected keep|discard|auto");
            }
        } else if (a == "--htoa-threshold") {
            opt.htoa_threshold_ms = parse_int("htoa threshold", need_value(a));
            if (opt.htoa_threshold_ms < 0) {
                fail("--htoa-threshold: must be >= 0");
            }
        } else if (a == "--discard-pregap") {
            opt.prepend_pregap = false;
        } else if (a == "--no-lock") {
            opt.no_lock = true;
        } else if (a == "--no-quota-check") {
            opt.no_quota_check = true;
        } else if (a == "--journal") {
            opt.enable_journal = true;
        } else if (a == "--tag-compression") {
            opt.tag_compression = true;
        } else if (a == "--aucdtect") {
            opt.aucdtect = true;
        } else if (a == "--aucdtect-spectrogram") {
            opt.aucdtect = true;
            opt.aucdtect_spectrogram = true;
        } else if (a == "--replaygain") {
            opt.replaygain = true;
            opt.replaygain_mode = std::string(need_value(a));
            if (opt.replaygain_mode != "album" &&
                opt.replaygain_mode != "track") {
                fail("--replaygain: expected album|track");
            }
        } else if (a == "--decode-range") {
            opt.decode_range = std::string(need_value(a));
        } else if (a == "--info-properties") {
            opt.info_properties = true;
        } else if (a == "--ape-verify") {
            opt.ape_verify = true;
        } else if (a == "--ape-md5") {
            opt.ape_md5 = true;
        } else if (a == "--ape-tags") {
            opt.ape_tags = true;
        } else if (a == "--recompress") {
opt.recompress_library = true;
} else if (a == "--prune") {
            opt.prune = true;
        } else if (a == "--no-reuse") {
            opt.no_reuse = true;
        } else if (a == "--drop-metadata") {
            opt.drop_metadata = true;
        } else if (a == "--simd") {
            (void)need_value(a);  // applied by pre-scan
        } else if (a.size() > 7 && a.substr(0, 7) == "--simd=") {
            // no-op: applied by pre-scan
        } else if (a == "--max-decode-mem") {
opt.max_decode_mem = parse_int("max decode mem", need_value(a));
if (opt.max_decode_mem < 0) fail("--max-decode-mem: must be >= 0");
}
else if (a == "--no-preserve-wave") { opt.preserve_wave = false; }
        else if (a == "--preserve-wave")    { opt.preserve_wave = true;  }
        else if (a == "--no-md5-check")     { opt.md5_check_decode = false; }
        else if (a == "--md5-check")        { opt.md5_check_decode = true;  }
        else if (a == "--details") {
            opt.verify_detailed = true;
        } else if (a == "--action") {
            opt.action = std::string(need_value(a));
        } else if (a == "--format") {
            opt.output_format = std::string(need_value(a));
            if (opt.output_format != "wav" &&
                opt.output_format != "aiff" &&
                opt.output_format != "caf") {
                fail("--format: expected wav|aiff|caf");
            }
        } else if (a == "--multiscale") {
            opt.multiscale = true;
        } else if (a == "--haar-changepoints") {
opt.haar_changepoints = true;
opt.multiscale = true;
} else if (a == "--haar-bands") {
opt.haar_bands = true;
opt.lossy = true;
opt.banded_lsb = true;
} else if (a == "--model-changepoints") {
opt.model_changepoints = true;
opt.multiscale = true;
} else if (a == "--dp-prefilter") {
opt.dp_prefilter = parse_int("dp prefilter", need_value(a));
if (opt.dp_prefilter < 0) fail("--dp-prefilter: must be >= 0");
} else if (a == "--vbs-cheap-prefilter") {
opt.vbs_cheap_prefilter = true;
} else if (a == "--extreme-blocksize") {
opt.vbs_strategy = "extreme";
opt.variable_block = true;
// the preset guards in make_cfg key off these canonical
// flags, which --extreme-blocksize does not itself spell.
opt.explicit_flags.insert("--vbs-strategy");
opt.explicit_flags.insert("--variable-block");
} else if (a == "--no-padding") {
            opt.no_padding = true;
        } else if (a == "--padding-size") {
            opt.padding_size = parse_int("padding size", need_value(a));
        } else if (a == "--no-seektable") {
            opt.no_seektable = true;
        } else if (a == "--seektable-points") {
            opt.seektable_points = parse_int("seektable points", need_value(a));
        } else if (a == "--max-residual-bits") {
            opt.max_residual_bits = parse_int("max residual bits", need_value(a));
        } else if (a == "--lpc-order") {
            opt.lpc_order = parse_int("lpc order", need_value(a));
        } else if (a == "--lpc-candidates") {
            opt.lpc_candidates = parse_int("lpc candidates", need_value(a));
        } else if (a == "--lpc-precision") {
            opt.lpc_precision = parse_int("lpc precision", need_value(a));
        } else if (a == "--dds") {
            opt.dds = true;
        } else if (a == "--dds-iterations") {
            opt.dds = true;
            opt.dds_iterations = parse_int("dds iterations", need_value(a));
        } else if (a == "--ridge") {
            try { opt.ridge = std::stod(std::string(need_value(a))); }
            catch (...) { fail("--ridge: expected number"); }
        } else if (a == "--progress") {
            opt.progress = true;
        } else if (a == "--no-progress") {
            opt.no_progress = true;
        } else if (a == "--info-incremental") {
            opt.info_incremental = true;
        } else if (a == "--info-stereo-analysis") {
            opt.info_stereo_analysis = true;
        } else if (a == "--min-lpc-order") {
            opt.min_lpc_order = parse_int("min lpc order", need_value(a));
        } else if (a == "--dds-seed") {
            opt.dds = true;
            opt.dds_seed = parse_int("dds seed", need_value(a));
        } else if (a == "--stochastic-seed") {
            opt.stochastic_lpc = true;
            opt.stochastic_seed = parse_int("stochastic seed", need_value(a));
        } else if (a == "--stochastic-noise") {
            opt.stochastic_lpc = true;
            try { opt.stochastic_noise = std::stod(std::string(need_value(a))); }
            catch (...) { fail("--stochastic-noise: expected number"); }
        } else if (a == "--adaptive-order") {
            opt.adaptive_order = 1;
        } else if (a == "--no-adaptive-order") {
            opt.adaptive_order = 0;
        } else if (a == "--use-gradient-lsb") {
            opt.lossy_gradient_lsb = true;
            opt.lossy = true;
        } else if (a == "--no-parcor-noise-floor") {
            opt.no_parcor_noise_floor = true;
        } else if (a == "--partition-queue-size") {
            opt.partition_queue_size = parse_int("partition queue size", need_value(a));
        } else if (!a.empty() && a[0] == '-' && a != "-") {
            fail(std::string("unknown option: ") + std::string(a));
        } else if (opt.command.empty()) {
            opt.command = std::string(a);
        } else {
            positional.emplace_back(a);
        }
    }

    if (opt.command.empty()) {
        // Global-only modes that do not need a command.
        if (opt.version_only || opt.help_index_only ||
opt.list_presets || opt.dump_config) {
            return opt;
        }
        return std::nullopt;
    }

    if (!positional.empty()) opt.input = positional[0];
    if (positional.size() > 1 && opt.output.empty()) opt.output = positional[1];
    if (positional.size() > 2) {
        fail("too many positional arguments");
    }

    // Record which long flags the user actually typed.
    // Short forms are mapped to their canonical long form
    // so validate_options_for_command() sees a uniform set.
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a.size() < 2 || a[0] != '-') continue;
        if (a == "--") break;
        const auto eq = a.find('=');
        std::string flag(a.substr(0, eq));
        if (flag.size() > 1 && flag[0] == '-' && flag[1] != '-') {
            auto it = kShortFlagMap.find(flag);
            if (it != kShortFlagMap.end()) flag.assign(it->second);
        }
        opt.explicit_flags.insert(std::move(flag));
    }

    return opt;
}

void ensure_input_exists(const std::string& path) {
    if (path.empty()) fail("missing input file");
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        fail("input file does not exist: " + path);
    }
    if (!fs::is_regular_file(path, ec)) {
        fail("input is not a regular file: " + path);
    }
}

void ensure_output_writable(const std::string& path, bool force) {
    if (path.empty()) fail("missing output file");
    std::error_code ec;
    if (fs::exists(path, ec) && !force) {
        fail("output file exists (use -f to overwrite): " + path);
    }
    const fs::path parent = fs::path(path).parent_path();
    if (!parent.empty() && !fs::exists(parent, ec)) {
        fail("output directory does not exist: " + parent.string());
    }
}

void ensure_effort(int effort) {
    if (effort < 0 || effort > 12) {
        fail("effort must be in range 0..12");
    }
}
} // namespace flakepp::cli
