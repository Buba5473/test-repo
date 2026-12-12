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

namespace fs = std::filesystem;

using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;

namespace {

// ===========================================================================
// JSON escaping and path filtering
// ===========================================================================

std::string escape_json(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                        static_cast<unsigned>(
                            static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

// Reject flags that make no sense for the selected command.
// Uses i18n::flag_is_known() as the CliSpec registry: every
// flag mentioned here must be registered in kArgs, and any
// new flag added to parse_args() should ideally be validated
// here too. Warnings only (stderr); never aborts.
void validate_options_for_command(const struct Options& opt);

bool path_excluded(const struct Options& opt,
                   const std::filesystem::path& p);

// ===========================================================================
// Разбор аргументов
// ===========================================================================

// Map short flags to their canonical long form so the
// validator works with a single representation.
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
struct Options {
    std::string command;
    bool version_only = false;
    std::string input;
    std::string output;

    int  effort     = -1;
    int  block_size = 4096;
    bool force      = false;
    bool verify     = false;
    bool quiet      = false;
    bool help       = false;
    std::string help_topic;     // --help=<topic>
    bool help_index_only = false; // --help-list

    // ===== GROUP: encode =====
    bool variable_block = false;
    bool ogg_container  = false;    bool loose_stereo = false;
    bool windows = false;

    std::vector<std::string> tags;
    std::vector<std::string> pictures;
    std::string cuesheet_path;
    std::string stereo_mode;
    std::string profile;
    // ===== GROUP: recompress =====
    bool recursive = false;

    // ===== GROUP: global =====
    int  jobs = 0;
    bool json_output = false;
    std::string config_path;
    std::vector<std::string> exclude_patterns;
    bool no_lock = false;
    bool no_quota_check = false;
    bool enable_journal = false;

    // ===== GROUP: lossy =====
    bool        lossy = false;
    int         lossy_quality = 5;
    std::string lossy_mode = "auto";
    int         lossy_bits = 2;
    bool        no_noise_shaping = false;
    bool parcor_quant = false;
    bool tap_quant = false;
    bool lossy_fast = false;
    std::string hybrid_correction_path;
    int lookahead = 0;
    bool psychoacoustic_cap = false;
    bool psychoacoustic_multiscale = false;
    bool banded_lsb = false;
    bool mdct_psycho = false;
    bool mdct_vad = false;
    std::string vbs_strategy = "dp";
    int vbs_merge_threshold = 0;
    int vbs_tweak_threshold = 0;
    int peakset_window_millions = 26;
    int queue_size = 0;  // 0 = unlimited
    bool   lossy_a_weighting = false;
    double lossy_a_weight_strength = 0.5;
    bool   lossy_spectral_weighting = false;
    double lossy_spectral_strength = 0.5;
    std::string rice_estimator;  // skewed|histogram|fast|adaptive
    bool lossy_exhaustive_k = false;
    bool lossy_vad_gate = false;
    double lossy_target_ratio = 0.0;
    bool   stochastic_lpc = false;
    bool   multiscale = false;
    bool   stream = false;

    // recompress
    bool in_place      = false;
    bool no_reuse      = false;
    bool drop_metadata = false;
    bool tag_compression = false;
    bool aucdtect = false;
    bool aucdtect_spectrogram = false;
    bool replaygain = false;
    bool ape_verify = false;  // --ape-verify: structural check
    bool ape_md5    = false;
    bool ape_tags   = false;  // --ape-tags: dump APEv2 tags  // --ape-md5: full decode + PCM MD5
    std::string replaygain_mode;  // "album" or "track"
    bool prune = false;

    // ABR / joint stereo partitions
    bool   abr              = false;
    double abr_target       = 0.0;
    bool   joint_partitions = false;

    // ===== GROUP: split =====
    std::string cue_path;
    std::string template_pattern = "{n:02d} - {title}.flac";
    std::string overwrite_mode = "skip";
    bool dry_run = false;
    bool delete_source = false;
    bool prepend_pregap = false;
    std::string cue_style = "auto";    // auto|appended|prepended|left-out
    std::string htoa_policy;             // keep|discard|auto (empty = default)
    int htoa_threshold_ms = 5000;        // 5 s

    // ===== GROUP: simd =====
    std::string simd_level;
    std::string decode_range;  // "START:END" in samples

    // padding / seektable
    bool no_padding = false;
    int  padding_size = -1;
    bool no_seektable = false;
    int  seektable_points = -1;

    // residual cap
    int  max_residual_bits = 0;

    // LPC granular controls
    int  lpc_order = -1;
    int  lpc_candidates = -1;
    int  lpc_precision = -1;
    bool dds = false;
    int  dds_iterations = -1;
    double ridge = -1.0;

    // verify
    bool verify_detailed = false;
    bool preserve_wave = true;
    bool md5_check_decode = true;

    // generic subcommand action (meta/ogg/cue)
    std::string action;
    std::string output_format;  // "wav" (default) or "aiff"
    std::string lpc_window;  // none|tukey50|hann|sin|all
    std::string lossy_profile;
    int  lossy_quality_override = -1;
    bool list_presets = false;

    bool progress = false;
    bool no_progress = false;
    bool info_incremental = false;
    bool info_stereo_analysis = false;
    bool info_properties = false;
    int  min_lpc_order = -1;
    int  dds_seed = -1;
    int  stochastic_seed = -1;
    double stochastic_noise = -1.0;
    int  adaptive_order = -1;  // -1 default, 0 off, 1 on
    bool lossy_gradient_lsb = false;
    bool no_parcor_noise_floor = false;
    int  partition_queue_size = -1;

    // --verbose extends --list-presets with full config dumps.
    bool verbose = false;
    // --dump-config prints the effective EncoderConfig and exits.
    bool dump_config = false;

    // Long-form flags the user actually typed on the
    // command line (short forms are mapped to their canonical
    // long form). Used by validate_options_for_command() to
    // distinguish "explicitly provided" from "default value".
    std::set<std::string> explicit_flags;
};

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
    if (cmd != "info" && cmd != "recompress") {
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

// ===========================================================================
// Вывод
// ===========================================================================

void print_usage(std::ostream& os) {
    os << flakepp::i18n::help_overview();
}

void print_help_index(std::ostream& os) {
    os << flakepp::i18n::help_index();
}

void print_help_topic(std::ostream& os, std::string_view topic) {
    const std::string text = flakepp::i18n::help_topic(topic);
    if (text.empty()) {
        os << "flakepp: unknown help topic: " << topic << "\n";
        os << flakepp::i18n::help_index();
        std::exit(1);
    }
    os << text;
}

void print_version(std::ostream& os) {
    os << "flakepp " << flakepp::build_info() << '\n';
}

void print_cpu(std::ostream& os) {
    const auto& f = flakepp::cpu_features();
    auto yn = [](bool b) { return b ? "yes" : "no"; };

    os << "CPU features:\n"
       << "  vendor            = " << (f.vendor.empty() ? "(unknown)" : f.vendor) << '\n'
       << "  brand             = " << (f.brand.empty()  ? "(unknown)" : f.brand)  << '\n'
       << "  logical cores     = " << f.logical_cores << '\n'
       << "  physical cores    = " << f.physical_cores << '\n'
       << "  sse2              = " << yn(f.sse2) << '\n'
       << "  sse4.1            = " << yn(f.sse41) << '\n'
       << "  avx               = " << yn(f.avx) << '\n'
       << "  avx2              = " << yn(f.avx2) << '\n'
       << "  fma               = " << yn(f.fma) << '\n'
       << "  bmi1              = " << yn(f.bmi1) << '\n'
       << "  bmi2              = " << yn(f.bmi2) << '\n'
       << "  avx512f           = " << yn(f.avx512f) << '\n'
       << "  avx512bw          = " << yn(f.avx512bw) << '\n'
       << "  avx512vl          = " << yn(f.avx512vl) << '\n'
       << '\n'
       << "SIMD dispatch level = "
       << flakepp::simd::level_name(flakepp::simd::current_level()) << '\n';

    {
        const char* an = flakepp::allocator_name();
        const int   av = flakepp::allocator_version();
        char abuf[64];
        if (av > 0) {
            std::snprintf(abuf, sizeof(abuf), "%s %d.%d.%d",
                          an, av / 100, (av / 10) % 10, av % 10);
        } else {
            std::snprintf(abuf, sizeof(abuf), "%s", an);
        }
        os << "allocator           = " << abuf << '\n';
    }
}

// ===========================================================================
// Ошибки и разбор значений
// ===========================================================================

// Parsed lossy flag subset. Returns true if the flag was
// consumed by the lossy group, false to let the main chain
// continue. Extracted from the main if/else chain so that
// the ~25 lossy flags are grouped together; adding a new
// flag is a one-line change here instead of a search through
// 500 lines of parse_args.
// Bool-only lossy flags. Value-taking ones (`--lossy`,
// `--lossy-profile`, `--lossy-quality`, `--a-weight-strength`,
// `--spectral-strength`, `--lossy-target-ratio`,
// `--with-correction`) stay in the main chain and are read
// with need_value(); mixing them here would silently
// swallow the numeric argument.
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
        using flakepp::simd::Level;
        if (v == "scalar")      flakepp::simd::set_level(Level::Scalar);
        else if (v == "sse41")  flakepp::simd::set_level(Level::Sse41);
        else if (v == "avx2")   flakepp::simd::set_level(Level::Avx2);
        else if (v == "avx512") flakepp::simd::set_level(Level::Avx512);
        else fail("--simd: expected scalar|sse41|avx2|avx512");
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
    opt.effort = doc.get_int("encoder", "effort", opt.effort);
    opt.block_size = doc.get_int("encoder", "block_size", opt.block_size);
    opt.jobs = doc.get_int("global", "jobs", opt.jobs);
    opt.no_lock = doc.get_bool("global", "no_lock", opt.no_lock);
    opt.no_quota_check = doc.get_bool(
        "global", "no_quota_check", opt.no_quota_check);
    opt.json_output = doc.get_bool("global", "json", opt.json_output);
    opt.template_pattern = doc.get_string(
        "split", "template", opt.template_pattern);

    std::vector<std::string> positional;

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];

        auto need_value = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= argc) {
                fail(std::string("missing value for ") + std::string(flag));
            }
            return argv[++i];
        };

        if (a == "--version") {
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
                opt.rice_estimator != "recursive") {
                fail("--rice-estimator: expected "
                     "skewed|histogram|fast|adaptive|recursive");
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
        } else if (a == "--no-preserve-wave") { opt.preserve_wave = false; }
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
            opt.list_presets) {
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

// ===========================================================================
// Проверки входа/выхода
// ===========================================================================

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

// ===========================================================================
// Параллельная batch-обработка
// ===========================================================================
//
// Cancellation-aware: перед каждым файлом и в каждом воркере
// проверяется signal::is_cancelled(). Ctrl+C корректно останавливает
// batch и возвращает exit code 130; RAII-объекты в fn() отпускаются
// штатно.

template <typename Fn>
int parallel_batch(const std::vector<fs::path>& files, int jobs, Fn&& fn) {
    if (files.empty()) return 0;

    auto run_one = [&](const fs::path& f) -> int {
        if (flakepp::signal::is_cancelled()) return 130;
        try {
            return fn(f);
        } catch (const flakepp::signal::CancelledError&) {
            return 130;
        } catch (const std::exception& e) {
            std::cerr << "flakepp: " << f << ": " << e.what() << '\n';
            return 1;
        }
    };

    if (jobs <= 1 || files.size() < 2) {
        int rc = 0;
        for (const auto& f : files) {
            const int r = run_one(f);
            if (r != 0) rc = r;
            if (r == 130) break;
        }
        return rc;
    }

    // Prevent nested parallelism: local pool provides jobs-way
    // file-level concurrency; inner encode/recompress run single-
    // threaded to avoid jobs * jobs threads.
    const unsigned saved_threads = flakepp::global_threads();
    flakepp::set_global_threads(1);
    std::atomic<int> rc{0};
    flakepp::ThreadPool pool(static_cast<unsigned>(jobs));
    pool.parallel_for(files.size(), [&](std::size_t i) {
        if (flakepp::signal::is_cancelled()) {
            rc.store(130);
            return;
        }
        const int r = run_one(files[i]);
        if (r == 130) rc.store(130);
        else if (r != 0 && rc.load() != 130) rc.store(r);
    });
    flakepp::set_global_threads(saved_threads);
    return rc.load();
}

// ===========================================================================
// Команды
// ===========================================================================

namespace {

std::vector<flakepp::u8> slurp_stream(std::istream& in) {
    return flakepp::io::read_stream(in);
}

bool stderr_is_tty() {
#if defined(_WIN32)
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(fileno(stderr)) != 0;
#endif
}

} // namespace

int cmd_encode(const Options& opt) {
    if (opt.dry_run) {
        if (opt.recursive && fs::is_directory(opt.input)) {
            if (opt.output.empty()) {
                fail("encode: --recursive requires -o DIR");
            }
            std::size_t n = 0;
            for (const auto& e :
                 fs::recursive_directory_iterator(opt.input)) {
                if (!e.is_regular_file()) continue;
                if (path_excluded(opt, e.path())) continue;
                auto ext = e.path().extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(),
                    [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                if (ext == ".wav") {
                    ++n;
                    if (!opt.quiet) std::printf(
                        "  would encode %s\n",
                        e.path().string().c_str());
                }
            }
            if (!opt.quiet) std::printf("  total: %zu file(s)\n", n);
            return 0;
        }
        ensure_input_exists(opt.input);
        if (opt.output.empty()) fail("encode: missing output file");
        // Use the header-only probe; a full read+encode
        // here made --dry-run cost as much as the
        // real encode.
        try {
            const auto probe =
                flakepp::encode::probe_pcm(opt.input);
            const flakepp::u64 raw_bytes =
                probe.total_frames *
                static_cast<flakepp::u64>(probe.channels) *
                static_cast<flakepp::u64>(
                    (probe.bits_per_sample + 7) / 8);
            if (!opt.quiet) {
                std::printf(
                    "  probe: %d ch, %d bps, %d Hz, "
                    "%llu frames\n",
                    probe.channels, probe.bits_per_sample,
                    probe.sample_rate,
                    static_cast<unsigned long long>(
                        probe.total_frames));
                std::printf(
                    "  would encode %llu raw bytes to "
                    "%s\n",
                    static_cast<unsigned long long>(
                        raw_bytes),
                    opt.output.c_str());
            }
        } catch (const flakepp::FlakeError& e) {
            if (!opt.quiet) {
                std::printf(
                    "  probe failed: %s\n", e.what());
                std::printf(
                    "  would encode %s to %s\n",
                    opt.input.c_str(),
                    opt.output.c_str());
            }
        }
        return 0;
    }

    // Batch-режим: --recursive + каталог на входе.
    if (opt.recursive && fs::is_directory(opt.input)) {
        if (opt.output.empty()) {
            fail("encode --recursive: -o DIR is required");
        }
        std::error_code ec;
        fs::create_directories(opt.output, ec);
        if (ec) fail("encode --recursive: cannot create " + opt.output);

        std::vector<fs::path> wavs;
        for (const auto& entry : fs::recursive_directory_iterator(opt.input)) {
            if (!entry.is_regular_file()) continue;
            if (path_excluded(opt, entry.path())) continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
            if (ext == ".wav") wavs.push_back(entry.path());
        }
        if (!opt.quiet) {
            std::cerr << "Batch mode: " << wavs.size() << " WAV file(s)\n";
        }

        return parallel_batch(wavs, opt.jobs, [&](const fs::path& w) -> int {
            Options sub = opt;
            sub.recursive = false;
            sub.input = w.string();

            const fs::path rel = fs::relative(w, opt.input);
            fs::path out = fs::path(opt.output) / rel;
            out.replace_extension(opt.ogg_container ? ".oga" : ".flac");
            std::error_code ec2;
            fs::create_directories(out.parent_path(), ec2);
            sub.output = out.string();
            return cmd_encode(sub);
        });
    }

    const bool use_stdin  = (opt.input == "-");
    const bool use_stdout = (opt.output == "-");
    if ((use_stdin || use_stdout) && opt.recursive) {
        fail("encode: - not compatible with --recursive");
    }
    if ((use_stdin || use_stdout) && opt.stream) {
        fail("encode: - not compatible with --stream");
    }
    // Extract the config build into a lambda so --dump-config can
    // reuse it without requiring input/output paths.
    const int effort = (opt.effort < 0) ? 5 : opt.effort;
    auto make_cfg = [&]() -> flakepp::encode::EncoderConfig {
    ensure_effort(effort);

    flakepp::encode::EncoderConfig cfg;
    if (!opt.profile.empty()) {
        if (!flakepp::presets::apply_lossless(cfg, opt.profile)) {
            fail("--profile: unknown profile: " + opt.profile);
        }
        // An explicit -e after --profile overrides only the
        // effort level; all other preset fields stay.
        if (opt.effort >= 0) cfg.compression_level = effort;
    } else {
        cfg.compression_level = effort;
        cfg.lpc.max_candidates = (effort >= 10) ? 16
                               : (effort >= 5 ? 8 : 4);
        cfg.lpc.max_order = flakepp::lpc::lpc_order_for_effort(effort);
        cfg.lpc.patience  = (effort >= 10);
        cfg.lpc.exhaustive = (effort >= 12);
        cfg.partition.effort = effort;
        cfg.partition.max_candidates = cfg.lpc.max_candidates;
        cfg.partition.patience = cfg.lpc.patience;
        cfg.partition.use_dp = (effort >= 6);
    }
    cfg.block_size        = opt.block_size;
    if (opt.no_padding)   cfg.write_padding = false;
    if (opt.padding_size >= 0) {
        cfg.padding_size = static_cast<std::size_t>(opt.padding_size);
        if (opt.padding_size == 0) cfg.write_padding = false;
    }
    if (opt.no_seektable) cfg.write_seektable = false;
    if (opt.seektable_points >= 0) cfg.seektable_points = opt.seektable_points;
    if (opt.max_residual_bits > 0) {
        cfg.max_residual_bits = opt.max_residual_bits;
    }
    if (opt.lpc_order >= 0) {
        cfg.lpc.max_order = opt.lpc_order;
        cfg.lpc.min_order = std::max(1, std::min(opt.lpc_order, cfg.lpc.min_order));
    }
    if (opt.lpc_candidates >= 0) cfg.lpc.max_candidates = opt.lpc_candidates;
    if (opt.lpc_precision >= 0)  cfg.lpc.precision_bits = opt.lpc_precision;
    if (opt.dds) {
        cfg.lpc.use_dds = true;
        if (opt.dds_iterations > 0) cfg.lpc.dds.max_iterations = opt.dds_iterations;
    }
    if (opt.ridge >= 0.0) cfg.lpc.ridge = opt.ridge;
    if (opt.min_lpc_order >= 0) {
        cfg.lpc.min_order = std::max(1, opt.min_lpc_order);
        if (cfg.lpc.min_order > cfg.lpc.max_order) {
            cfg.lpc.max_order = cfg.lpc.min_order;
        }
    }
    if (opt.dds_seed >= 0) {
        cfg.lpc.use_dds = true;
        cfg.lpc.dds.seed = static_cast<unsigned>(opt.dds_seed);
    }
    if (opt.stochastic_seed >= 0) {
        cfg.lpc.use_stochastic_coeff_quant = true;
        cfg.lpc.stochastic_seed = static_cast<unsigned>(opt.stochastic_seed);
    }
    if (opt.stochastic_noise >= 0.0) {
        cfg.lpc.use_stochastic_coeff_quant = true;
        cfg.lpc.stochastic_base_noise = opt.stochastic_noise;
    }
    if (opt.adaptive_order >= 0) {
        cfg.lpc.adaptive_order = (opt.adaptive_order == 1);
    }
    if (opt.partition_queue_size >= 0) {
        cfg.partition.queue_size = static_cast<std::size_t>(opt.partition_queue_size);
    }
    cfg.variable_block    = opt.variable_block;
    cfg.verify            = opt.verify;
    if (!opt.rice_estimator.empty()) {
        using RE = flakepp::lpc::SearchConfig::RiceEstimator;
        RE mode = RE::Skewed;
        if (opt.rice_estimator == "fast") mode = RE::Fast;
        else if (opt.rice_estimator == "histogram") mode = RE::Histogram;
        else if (opt.rice_estimator == "adaptive") mode = RE::Adaptive;
        else if (opt.rice_estimator == "recursive") mode = RE::Recursive;
        cfg.lpc.rice_estimator = mode;
    }
    cfg.lpc.use_stochastic_coeff_quant = opt.stochastic_lpc;
    {
        using VS = flakepp::partition::VbsStrategy;
        VS vs = VS::Dp;
        if      (opt.vbs_strategy == "dp")      vs = VS::Dp;
        else if (opt.vbs_strategy == "greedy")  vs = VS::Greedy;
        else if (opt.vbs_strategy == "peakset") vs = VS::Peakset;
        else if (opt.vbs_strategy == "gasc")    vs = VS::Gasc;
        else if (opt.vbs_strategy == "gset")    vs = VS::Gset;
        else if (opt.vbs_strategy == "chunk")   vs = VS::Chunk;
        else fail("--vbs-strategy: unknown strategy: " +
                  opt.vbs_strategy);
        cfg.partition.vbs_strategy = vs;
        cfg.partition.vbs_merge_threshold_bytes =
            opt.vbs_merge_threshold;
        cfg.partition.vbs_tweak_threshold_bytes =
            opt.vbs_tweak_threshold;
        cfg.partition.peakset_window_millions =
            opt.peakset_window_millions;
    }
    if (opt.queue_size > 0) {
        cfg.planning_queue_size =
            static_cast<std::size_t>(opt.queue_size);
    }

    cfg.container = opt.ogg_container
        ? flakepp::encode::EncoderConfig::Container::Ogg
        : flakepp::encode::EncoderConfig::Container::Native;

    if (!opt.stereo_mode.empty()) {
        using SM = flakepp::encode::EncoderConfig::StereoMode;
        if      (opt.stereo_mode == "auto")        cfg.stereo_mode = SM::Auto;
        else if (opt.stereo_mode == "independent") cfg.stereo_mode = SM::Independent;
        else if (opt.stereo_mode == "left-side")   cfg.stereo_mode = SM::LeftSide;
        else if (opt.stereo_mode == "right-side")  cfg.stereo_mode = SM::RightSide;
        else if (opt.stereo_mode == "mid-side")    cfg.stereo_mode = SM::MidSide;
        else fail("--stereo: unknown mode: " + opt.stereo_mode);
    }

    cfg.partition.allow_variable = opt.variable_block;
    cfg.partition.use_multiscale = opt.multiscale;
    cfg.partition.lookahead_blocks = opt.lookahead;
    if (!opt.hybrid_correction_path.empty()) {
        cfg.hybrid_correction_path = opt.hybrid_correction_path;
    }
    cfg.loose_stereo = opt.loose_stereo;
    cfg.lpc.use_windows = opt.windows;
    if (!opt.lpc_window.empty()) {
        if (opt.lpc_window == "all") {
            cfg.lpc.use_windows = true;
        } else if (opt.lpc_window == "none") {
            cfg.lpc.window = flakepp::lpc::Window::None;
        } else if (opt.lpc_window == "tukey50") {
            cfg.lpc.window = flakepp::lpc::Window::Tukey50;
        } else if (opt.lpc_window == "hann") {
            cfg.lpc.window = flakepp::lpc::Window::Hann;
        } else if (opt.lpc_window == "sin") {
            cfg.lpc.window = flakepp::lpc::Window::Sin;
        } else {
            fail("--lpc-window: expected none|tukey50|hann|sin|all");
        }
    }
    cfg.use_parcor_quant = opt.parcor_quant;
    cfg.use_tap_quant = opt.tap_quant;

    // ABR (adaptive effort) and joint stereo partitions.
    cfg.adaptive_effort = opt.abr;
    cfg.abr.target_seconds_per_million = opt.abr_target;
    cfg.abr.initial_effort = cfg.compression_level;
    cfg.joint_stereo_partitions = opt.joint_partitions;

    // Метаданные из CLI: --tag / --picture / --cuesheet
    {
        flakepp::metadata::MetadataChain chain;
        bool any = false;

        if (!opt.tags.empty()) {
            flakepp::metadata::VorbisComment vc;
            for (const auto& t : opt.tags) {
                const auto eq = t.find('=');
                if (eq == std::string::npos) {
                    fail("--tag: expected KEY=VALUE, got: " + t);
                }
                vc.set(t.substr(0, eq), t.substr(eq + 1));
            }
            chain.add_vorbis(std::move(vc));
            any = true;
        }

        for (const auto& pic_path : opt.pictures) {
            chain.add_picture(
                flakepp::metadata::Picture::from_file(pic_path));
            any = true;
        }

        if (!opt.cuesheet_path.empty()) {
            std::ifstream in(opt.cuesheet_path, std::ios::binary);
            if (!in) fail("--cuesheet: cannot open " + opt.cuesheet_path);
            flakepp::metadata::CueSheet cs;
            cs.raw.assign(std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>());
            chain.add_cue(std::move(cs));
            any = true;
        }

        if (any) cfg.metadata = std::move(chain);
    }

    // Lossy pre-processing lives in flakepp/encode/lossy_config.hpp.
    // All CLI-driven fields are funneled through LossyOptions so that
    // adding a new flag is a one-line change on both sides.
    {
        flakepp::encode::LossyOptions lopts;
        lopts.enabled              = opt.lossy;
        lopts.profile              = opt.lossy_profile;
        lopts.quality              = opt.lossy_quality_override;
        lopts.mode                 = opt.lossy_mode;
        lopts.bits                 = opt.lossy_bits;
        lopts.noise_shaping        = !opt.no_noise_shaping;
        lopts.a_weighting          = opt.lossy_a_weighting;
        lopts.a_weight_strength    = opt.lossy_a_weight_strength;
        lopts.spectral_weighting   = opt.lossy_spectral_weighting;
        lopts.spectral_strength    = opt.lossy_spectral_strength;
        lopts.exhaustive_k         = opt.lossy_exhaustive_k;
        lopts.vad_gate             = opt.lossy_vad_gate;
        lopts.psychoacoustic       = opt.psychoacoustic_cap;
        lopts.psychoacoustic_multiscale =
            opt.psychoacoustic_multiscale;
        lopts.banded_lsb           = opt.banded_lsb;
        lopts.mdct_psycho          = opt.mdct_psycho;
        lopts.mdct_vad             = opt.mdct_vad;
        lopts.gradient_lsb         = opt.lossy_gradient_lsb;
        lopts.parcor_noise_floor   = !opt.no_parcor_noise_floor;
        lopts.target_ratio         = opt.lossy_target_ratio;
        lopts.use_fast             = opt.lossy_fast;
        try {
            flakepp::encode::apply_lossy_options(cfg, lopts);
        } catch (const flakepp::FlakeError& e) {
            fail(e.what());
        }
    }

        return cfg;
    };

    auto cfg = make_cfg();
    // ReplayGain analysis (Flacon-inspired).
    if (opt.replaygain) {
        const auto audio = flakepp::encode::read_pcm(opt.input);
        const auto gain = flakepp::replaygain::analyze(
            audio.samples, audio.channels,
            audio.bits_per_sample, audio.sample_rate);
        flakepp::metadata::MetadataChain chain;
        if (cfg.metadata.has_value()) {
            chain = *cfg.metadata;
        }
        flakepp::metadata::VorbisComment vc;
        for (const auto& [k, v] : flakepp::replaygain::render_tags(gain)) {
            vc.set(k, v);
        }
        chain.add_vorbis(std::move(vc));
        cfg.metadata = std::move(chain);
    }

    if (opt.dump_config) {
        std::cout << flakepp::presets::format_encoder_config(
            cfg, flakepp::i18n::active_lang() ==
                 flakepp::i18n::Lang::Ru);
        return 0;
    }

    if (!use_stdin) ensure_input_exists(opt.input);
    if (!use_stdout) {
        if (opt.output.empty()) fail("encode: missing output file");
        ensure_output_writable(opt.output, opt.force);
    }

    if (opt.ogg_container && opt.variable_block) {
        std::cerr << "flakepp: --ogg ignores --variable-block\n";
    }

    if (!opt.quiet) {
        std::cerr << "Encoding " << opt.input << " -> " << opt.output
                  << " (effort " << effort << ")\n";
    }

    if (opt.stream) {
        if (opt.ogg_container) {
            fail("--stream is not compatible with --ogg");
        }
        if (opt.variable_block) {
            std::cerr << "flakepp: --stream ignores --variable-block\n";
        }
    }

    bool progress_line_open = false;
    if ((opt.progress || (!opt.no_progress && stderr_is_tty()))
        && !opt.quiet) {
        const auto start = std::chrono::steady_clock::now();
        cfg.progress = [start, &progress_line_open](
                u64 bytes_done, u64 done, u64 total) {
            const auto now = std::chrono::steady_clock::now();
            const double el =
                std::chrono::duration<double>(now - start).count();
            if (total == 0) {
                std::fprintf(stderr,
                    "\r  %llu bytes  %.1fs   ",
                    static_cast<unsigned long long>(bytes_done), el);
                progress_line_open = true;
                return;
            }
            const double frac =
                static_cast<double>(done) / static_cast<double>(total);
            const double eta =
                (frac > 0.01) ? (el / frac - el) : 0.0;
            std::fprintf(stderr,
                "\r  [%.1f%%] %llu/%llu  ETA %.1fs   ",
                frac * 100.0,
                static_cast<unsigned long long>(done),
                static_cast<unsigned long long>(total), eta);
            if (done >= total) {
                std::fprintf(stderr, "\n");
                progress_line_open = false;
            } else {
                progress_line_open = true;
            }
        };
    }

    if (use_stdin || use_stdout) {
        flakepp::encode::AudioBuffer audio;
        if (use_stdin) {
            auto bytes = slurp_stream(std::cin);
            audio = flakepp::encode::read_pcm(
                std::span<const flakepp::u8>(bytes.data(), bytes.size()));
        } else {
            audio = flakepp::encode::read_pcm(opt.input);
        }
        auto flac = flakepp::encode::encode_buffer(audio, cfg);
        if (progress_line_open) {
            std::fprintf(stderr, "\n");
            progress_line_open = false;
        }
        // encode_buffer() never verifies: do it here so --verify
        // is honoured on stdin/stdout. Lossy output is not
        // bit-identical to the input by definition; skip it.
        if (opt.verify && !cfg.lossy) {
            flakepp::decode::DecodedStream ds;
            if (cfg.container ==
                flakepp::encode::EncoderConfig::Container::Ogg) {
                try {
                    auto unwrapped = flakepp::ogg::unwrap_flac(flac);
                    ds = flakepp::decode::decode_stream(unwrapped);
                } catch (const std::exception& e) {
                    fail(std::string("encode: verification failed: ") +
                         e.what());
                }
            } else {
                ds = flakepp::decode::decode_stream(flac);
            }
            if (ds.channels != audio.channels ||
                ds.bits_per_sample != audio.bits_per_sample ||
                ds.samples != audio.samples) {
                fail("encode: verification failed (decode mismatch)");
            }
        }
        if (use_stdout) {
            std::cout.write(reinterpret_cast<const char*>(flac.data()),
                            static_cast<std::streamsize>(flac.size()));
        } else {
            flakepp::io::atomic_write(opt.output, flac);
        }
        if (!opt.quiet) {
            std::printf("  samples            : %llu\n",
                static_cast<unsigned long long>(audio.total_frames));
            std::printf("  output size        : %zu bytes\n",
                flac.size());
        }
        return 0;
    }

    const auto stats = opt.stream
        ? flakepp::encode::encode_file_streaming(
              opt.input, opt.output, cfg)
        : flakepp::encode::encode_file(opt.input, opt.output, cfg);

    // Close a progress line left open by an unknown total
    // or a truncated source file.
    if (progress_line_open) {
        std::fprintf(stderr, "\n");
        progress_line_open = false;
    }

    if (!opt.quiet) {
        std::printf("  samples            : %llu\n",
            static_cast<unsigned long long>(stats.input_samples));
        std::printf("  output size        : %llu bytes\n",
            static_cast<unsigned long long>(stats.output_bytes));
        if (stats.correction_bytes > 0) {
            std::printf("  correction size    : %llu bytes\n",
                static_cast<unsigned long long>(
                    stats.correction_bytes));
        }
        std::printf("  compression ratio  : %.3f\n", stats.compression_ratio);
        std::printf("  elapsed            : %.3f s\n", stats.elapsed_seconds);
        std::printf("  MD5                : %s\n", stats.md5.c_str());
    }

    return 0;
}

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

int cmd_library(const Options& opt);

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

int cmd_info(const Options& opt) {
    ensure_input_exists(opt.input);
    // APE fast-path: detect format from the first 32 bytes.
    // If Monkey's Audio and --ape-verify/--ape-md5 are set,
    // handle here rather than letting parse_flac() fail.
    {
        std::ifstream probe(opt.input, std::ios::binary);
        if (probe) {
            flakepp::u8 head[32] = {};
            probe.read(reinterpret_cast<char*>(head), 32);
            const auto got = static_cast<std::size_t>(probe.gcount());
            probe.close();
            const auto fmt = flakepp::intermediate::detect(
                std::span<const flakepp::u8>(head, got));
            if (fmt == flakepp::intermediate::Format::Monkey) {
                const auto blob = flakepp::io::read_all(opt.input);
                const auto info = flakepp::intermediate::ape::probe(
                    std::span<const flakepp::u8>(blob.data(), blob.size()));
                std::printf("APE stream info for %s\n", opt.input.c_str());
                std::printf("  channels          : %d\n", info.channels);
                std::printf("  sample_rate       : %d Hz\n", info.sample_rate);
                std::printf("  bits_per_sample   : %d\n", info.bits_per_sample);
                std::printf("  total_frames      : %llu\n",
                    static_cast<unsigned long long>(info.total_frames));
                if (opt.ape_verify) {
                    const auto r = flakepp::intermediate::ape::verify_structure(
                        std::span<const flakepp::u8>(blob.data(), blob.size()));
                    std::printf("  structure         : %s\n",
                        r.blocks_ok ? "OK" : "FAILED");
                    std::printf("  blocks verified   : %u\n",
                        r.blocks_verified);
                    if (r.blocks_failed)
                        std::printf("  blocks failed     : %u\n",
                            r.blocks_failed);
                }
                if (opt.ape_md5) {
                    const auto r = flakepp::intermediate::ape::compute_md5(
                        std::span<const flakepp::u8>(blob.data(), blob.size()));
                    if (r.computed_md5) {
                        std::printf("  audio MD5         : ");
                        for (auto b : *r.computed_md5)
                            std::printf("%02x", b);
                        std::printf("\n");
                    } else {
                        std::printf("  audio MD5         : failed\n");
                    }
                }
                return 0;
            }
        }
    }

    if (opt.info_incremental) {
        std::ifstream in(opt.input, std::ios::binary);
        if (!in) fail("info: cannot open " + opt.input);
        flakepp::u8 head[16] = {};
        in.read(reinterpret_cast<char*>(head), 16);
        std::size_t got = static_cast<std::size_t>(in.gcount());

        // Skip ID3v2 prefix: some taggers prepend it to FLAC files.
        // Compute ID3v2 size from the 10-byte header directly.
        // (skip_id3v2() requires the whole tag in the buffer, which
        // a 16-byte head does not contain for real tags.)
        std::size_t id3_len = 0;
        if (got >= 10 && head[0] == 'I' && head[1] == 'D' && head[2] == '3' &&
            ((head[6] | head[7] | head[8] | head[9]) & 0x80u) == 0) {
            const std::size_t body =
                (static_cast<std::size_t>(head[6]) << 21) |
                (static_cast<std::size_t>(head[7]) << 14) |
                (static_cast<std::size_t>(head[8]) <<  7) |
                 static_cast<std::size_t>(head[9]);
            const std::size_t footer = (head[5] & 0x10u) ? 10u : 0u;
            id3_len = 10 + body + footer;
            in.clear();
            in.seekg(static_cast<std::streamoff>(id3_len));
            in.read(reinterpret_cast<char*>(head), 16);
            got = static_cast<std::size_t>(in.gcount());
        }

        if (got >= 4 && std::memcmp(head, "fLaC", 4) == 0) {
            in.clear();
            in.seekg(static_cast<std::streamoff>(id3_len));
            flakepp::metadata::MetadataStreamParser parser;
            char buf[4096];
            while (in) {
                in.read(buf, sizeof(buf));
                if (in.gcount() > 0) {
                    parser.feed(std::span<const flakepp::u8>(
                        reinterpret_cast<const flakepp::u8*>(buf),
                        static_cast<std::size_t>(in.gcount())));
                }
                if (parser.done()) break;
            }
            std::printf("incremental metadata for %s:\n",
                        opt.input.c_str());
            int idx = 0;
            for (const auto& [type, payload] : parser.blocks()) {
                std::printf("  [%d] type=%d len=%zu\n",
                            idx++, static_cast<int>(type),
                            payload.size());
            }
            return 0;
        }

        const auto fmt = flakepp::intermediate::detect(
            std::span<const flakepp::u8>(head, got));
        if (fmt != flakepp::intermediate::Format::Unknown) {
            if (fmt == flakepp::intermediate::Format::Alac ||
                fmt == flakepp::intermediate::Format::WmaLossless) {
                std::fprintf(stderr,
                    "flakepp: info --incremental: %s requires "
                    "a full header walk (may be slow)\n",
                    flakepp::intermediate::name(fmt));
            }
            try {
                const auto info =
                    flakepp::intermediate::probe_file(opt.input);
                if (opt.info_properties) {
                    const auto blob = flakepp::io::read_all(opt.input);
                    const auto props =
                        flakepp::intermediate::probe_extended(
                            fmt,
                            std::span<const flakepp::u8>(
                                blob.data(), blob.size()));
                    std::printf("  channels          : %d\n", props.channels);
                    std::printf("  bits_per_sample   : %d\n", props.bits_per_sample);
                    std::printf("  sample_rate       : %d Hz\n", props.sample_rate);
                    std::printf("  total_frames      : %llu\n",
                        static_cast<unsigned long long>(props.total_frames));
                    if (props.channel_mask != 0)
                        std::printf("  channel_mask      : 0x%08X\n",
                            props.channel_mask);
                    if (props.encoder_version)
                        std::printf("  encoder_version   : %d\n",
                            *props.encoder_version);
                    if (props.preset)
                        std::printf("  preset            : %d\n",
                            *props.preset);
                    if (props.last_frame_pos)
                        std::printf("  last_frame_pos    : %llu\n",
                            static_cast<unsigned long long>(*props.last_frame_pos));
                    if (props.last_frame_size)
                        std::printf("  last_frame_size   : %u\n",
                            *props.last_frame_size);
                    if (props.md5) {
                        std::printf("  audio MD5         : ");
                        for (auto b : *props.md5)
                            std::printf("%02x", b);
                        std::printf("\n");
                    }
                }                std::printf("incremental metadata for %s (%s):\n",
                            opt.input.c_str(),
                            flakepp::intermediate::name(fmt));
                std::printf("  channels          : %d\n",
                            info.channels);
                std::printf("  bits_per_sample   : %d\n",
                            info.bits_per_sample);
                std::printf("  sample_rate       : %d Hz\n",
                            info.sample_rate);
                std::printf("  total_frames      : %llu\n",
                    static_cast<unsigned long long>(info.total_frames));
                std::printf("  samples           : (not decoded)\n");
                return 0;
            } catch (const flakepp::FlakeError& e) {
                fail(std::string("info --incremental: ") + e.what());
            }
        }

        fail("info --incremental: unknown container");
    }

    if (opt.info_stereo_analysis) {
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        if (parsed.channels != 2) {
            fail("info --stereo-analysis: not stereo");
        }
        if (parsed.frames.empty()) {
            fail("info --stereo-analysis: no frames");
        }
        auto fr = flakepp::decode::decode_frame(
            parsed.frames[0], parsed.bits_per_sample);
        const int bs = fr.block_size;
        if (fr.samples.size() <
            static_cast<std::size_t>(bs) * 2) {
            fail("info --stereo-analysis: frame samples too small");
        }
        std::vector<flakepp::i32> L(static_cast<std::size_t>(bs));
        std::vector<flakepp::i32> R(static_cast<std::size_t>(bs));
        for (int i = 0; i < bs; ++i) {
            L[static_cast<std::size_t>(i)] = fr.samples[static_cast<std::size_t>(i) * 2];
            R[static_cast<std::size_t>(i)] = fr.samples[static_cast<std::size_t>(i) * 2 + 1];
        }
        const auto pair = flakepp::stereo::analyze_channel_pair(L, R);
        const char* mode_name = "?";
        switch (pair.suggested) {
            case flakepp::stereo::Mode::Independent: mode_name = "independent"; break;
            case flakepp::stereo::Mode::LeftSide:    mode_name = "left-side";    break;
            case flakepp::stereo::Mode::RightSide:   mode_name = "right-side";   break;
            case flakepp::stereo::Mode::MidSide:     mode_name = "mid-side";     break;
        }
        std::printf("stereo analysis for %s:\n", opt.input.c_str());
        std::printf("  correlation     : %.4f\n", pair.correlation);
        std::printf("  suggested mode  : %s\n", mode_name);
        return 0;
    }

    // Full parse; falls back to metadata-only for chained Ogg files,
    // which parse_flac() rejects ("multi-link chained Ogg FLAC is not
    // supported for recompression").
    std::optional<flakepp::recompress::ParsedFlac> parsed_opt;
    try {
        parsed_opt = flakepp::recompress::parse_flac(opt.input);
    } catch (const flakepp::FlakeError&) {
        // fall through to metadata-only path
    }

    if (!parsed_opt) {
        const flakepp::u64 total =
            flakepp::recompress::find_total_samples(opt.input);
        std::printf("FLAC stream info for %s (metadata only)\n",
                    opt.input.c_str());
        std::printf("  total samples     : %llu\n",
                    static_cast<unsigned long long>(total));
        return 0;
    }

    const auto& parsed = *parsed_opt;

    const char* container = "FLAC (native)";
    {
        std::ifstream probe(opt.input, std::ios::binary);
        char m[4] = {};
        if (probe.read(m, 4)) {
            if (m[0] == 'O' && m[1] == 'g' && m[2] == 'g' && m[3] == 'S')
                container = "Ogg-FLAC";
        }
    }

    const double duration = parsed.sample_rate > 0
        ? static_cast<double>(parsed.total_samples) /
          static_cast<double>(parsed.sample_rate) : 0.0;
    if (opt.json_output) {
        std::printf("{\n"
                    "  \"file\": \"%s\",\n"
                    "  \"container\": \"%s\",\n"
                    "  \"channels\": %d,\n"
                    "  \"sample_rate\": %d,\n"
                    "  \"bits_per_sample\": %d,\n"
                    "  \"total_samples\": %llu,\n"
                    "  \"duration_seconds\": %.6f,\n"
                    "  \"frames\": %zu,\n"
                    "  \"metadata_blocks\": %d,\n"
                    "  \"metadata_bytes\": %zu,\n"
                    "  \"md5\": \"%s\"\n"
                    "}\n",
                    escape_json(opt.input).c_str(), container,
                    parsed.channels, parsed.sample_rate,
                    parsed.bits_per_sample,
                    static_cast<unsigned long long>(parsed.total_samples),
                    duration, parsed.frames.size(),
                    parsed.block_count, parsed.metadata_blocks.size(),
                    parsed.md5.c_str());
        return 0;
    }
    std::printf("FLAC stream info for %s\n", opt.input.c_str());
    std::printf("  container         : %s\n", container);
    std::printf("  channels          : %d\n", parsed.channels);
    std::printf("  sample rate       : %d Hz\n", parsed.sample_rate);
    std::printf("  bits per sample   : %d\n", parsed.bits_per_sample);
    std::printf("  total samples     : %llu\n",
                static_cast<unsigned long long>(parsed.total_samples));
    std::printf("  duration          : %.3f s\n", duration);
    std::printf("  frames            : %zu\n", parsed.frames.size());
    std::printf("  metadata blocks   : %d block(s), %zu bytes\n",
                parsed.block_count, parsed.metadata_blocks.size());
    std::printf("  MD5               : %s\n", parsed.md5.c_str());

    return 0;
}

int cmd_verify(const Options& opt) {
    ensure_input_exists(opt.input);

    if (!opt.quiet) {
        std::cerr << "Verifying " << opt.input << "...\n";
    }

    const bool ok = flakepp::encode::verify_flac(opt.input);
    if (!ok) {
        if (opt.verify_detailed) {
            try {
                const auto parsed = flakepp::recompress::parse_flac(opt.input);
                std::cerr << "  stored MD5        : " << parsed.md5 << "\n";
                std::cerr << "  total_samples     : " << parsed.total_samples << "\n";
                std::cerr << "  frames            : " << parsed.frames.size() << "\n";
            } catch (const std::exception& e) {
                std::cerr << "  (parse also failed: " << e.what() << ")\n";
            }
        }
        std::cerr << "flakepp: verification FAILED for " << opt.input << '\n';
        return 1;
    }

    if (!opt.quiet) {
        std::cout << "OK\n";
    }
    return 0;
}

// ===========================================================================
// main
// ===========================================================================


// ===========================================================================
// cmd_decode — FLAC (native or Ogg) -> WAV
// ===========================================================================
namespace {

flakepp::decode::DecodedStream decode_flac_bytes(
    std::vector<flakepp::u8> data, bool verify_md5) {
    // Skip ID3v2 prefix: taggers sometimes
    // prepend it to FLAC files. parse_flac()
    // and verify_flac() already do this; the
    // CLI decode path did not, so such files
    // failed decode even though `verify`
    // accepted them.
    {
        const std::size_t id3 =
            flakepp::metadata::skip_id3v2(
                std::span<const flakepp::u8>(
                    data.data(), data.size()));
        if (id3 > 0 && id3 < data.size()) {
            data.erase(
                data.begin(),
                data.begin() +
                    static_cast<std::ptrdiff_t>(id3));
        }
    }
    if (data.size() >= 4 && data[0] == 'O' && data[1] == 'g' &&
        data[2] == 'g' && data[3] == 'S') {
        try {
            flakepp::ogg::ChainedInfo info;
            data = flakepp::ogg::unwrap_flac_chained(data, &info);
            if (info.links.size() != 1) {
                fail("decode: multi-link Ogg not supported; run "
                     "'flakepp ogg --action unwrap' first");
            }
        } catch (const flakepp::FlakeError& e) {
            fail(std::string("decode: ") + e.what());
        }
    }

    flakepp::metadata::BlockWalk walk;
    try {
        walk = flakepp::metadata::walk_metadata(data);
    } catch (const flakepp::FormatError& e) {
        fail(std::string("decode: ") + e.what());
    }
    if (!walk.found_streaminfo) fail("decode: missing STREAMINFO");

    const auto si = flakepp::metadata::StreamInfo::parse(
        std::span<const flakepp::u8>(
            data.data() + walk.streaminfo_body_pos,
            walk.streaminfo_body_len));

    auto ds = flakepp::decode::decode_stream(data);
    if (ds.channels == 0) fail("decode: cannot parse STREAMINFO");

    if (verify_md5) {
        static constexpr flakepp::u8 kZeroMd5[16] = {};
        if (std::memcmp(si.md5.data(), kZeroMd5, 16) != 0) {
            const auto actual = flakepp::compute_audio_md5_digest(
                ds.samples, si.bits_per_sample);
            if (std::memcmp(actual.data(), si.md5.data(), 16) != 0) {
                fail("decode: MD5 mismatch (corrupt stream)");
            }
        }
    }
    return ds;
}

} // namespace

int cmd_decode(const Options& opt) {
    const bool use_stdin  = (opt.input == "-");
    const bool use_stdout = (opt.output == "-");
    if (!use_stdin) ensure_input_exists(opt.input);
    if (!use_stdout) {
        if (opt.output.empty()) fail("decode: missing output file");
        ensure_output_writable(opt.output, opt.force);
    }

    // --decode-range: native-FLAC-only region decode using
    // the SFBAudioEngine-inspired RegionDecoder. Parses
    // START:END, strips ID3v2, then decodes only the
    // requested sample range.
    if (!opt.decode_range.empty()) {
        const auto colon = opt.decode_range.find(':');
        if (colon == std::string::npos) {
            fail("--decode-range: expected START:END");
        }
        u64 rs = 0, re = 0;
        try {
            rs = std::stoull(opt.decode_range.substr(0, colon));
            re = std::stoull(opt.decode_range.substr(colon + 1));
        } catch (...) {
            fail("--decode-range: expected numeric START:END");
        }
        if (rs >= re) fail("--decode-range: START must be < END");
        std::vector<flakepp::u8> blob;
        if (use_stdin) blob = slurp_stream(std::cin);
        else blob = flakepp::io::read_all(opt.input);
        const std::size_t id3 = flakepp::metadata::skip_id3v2(
            std::span<const flakepp::u8>(blob.data(), blob.size()));
        if (id3 > 0 && id3 < blob.size()) {
            blob.erase(blob.begin(),
                       blob.begin() + static_cast<std::ptrdiff_t>(id3));
        }
        if (blob.size() < 4 || blob[0] != 'f' || blob[1] != 'L' ||
            blob[2] != 'a' || blob[3] != 'C') {
            fail("--decode-range: native FLAC only "
                 "(use 'flakepp ogg --action unwrap' first)");
        }
        flakepp::decode::RegionDecoder reader(
            std::span<const flakepp::u8>(blob.data(), blob.size()),
            rs, re);
        std::vector<flakepp::i32> out_samples;
        int ch = 0, bps = 0, sr = 0;
        const auto info = reader.info();
        ch  = info.channels;
        bps = info.bits_per_sample;
        sr  = info.sample_rate;
        while (!reader.eof()) {
            auto fr = reader.nextFrame();
            if (fr.channels == 0) break;
            out_samples.insert(out_samples.end(),
                               fr.samples.begin(), fr.samples.end());
        }
        flakepp::decode::WavWriteOptions wopts;
        wopts.channels = ch;
        wopts.bits_per_sample = bps;
        wopts.sample_rate = sr;
        if (use_stdout) {
            flakepp::decode::write_wav(std::cout, out_samples, wopts);
        } else {
            flakepp::decode::write_wav(opt.output, out_samples, wopts);
        }
        if (!opt.quiet) {
            std::printf("  range decoded     : [%llu, %llu) of samples\n",
                static_cast<unsigned long long>(rs),
                static_cast<unsigned long long>(re));
            std::printf("  written           : %zu samples\n",
                out_samples.size() / static_cast<std::size_t>(ch ? ch : 1));
        }
        return 0;
    }
flakepp::decode::DecodedStream ds;
    if (use_stdin) {
        const bool v = opt.md5_check_decode;
        auto raw = slurp_stream(std::cin);
        ds = decode_flac_bytes(std::move(raw), v);
    } else {
        ds = decode_flac_bytes(
                    flakepp::io::read_all(opt.input),
                    opt.md5_check_decode);
    }

    const std::string fmt = opt.output_format.empty()
        ? "wav" : opt.output_format;
    if (fmt == "aiff") {
        if (use_stdout) {
            fail("decode: AIFF output requires a file path (-o FILE)");
        }
        flakepp::aiff::write_aiff(opt.output, ds.samples,
                                  ds.channels, ds.bits_per_sample,
                                  ds.sample_rate);
    } else if (fmt == "caf") {
        if (use_stdout) {
            fail("decode: CAF output requires a file path (-o FILE)");
        }
        flakepp::caf::write_caf(opt.output, ds.samples,
                                ds.channels, ds.bits_per_sample,
                                ds.sample_rate);
    } else {
        flakepp::decode::WavWriteOptions wopts;
        wopts.channels        = ds.channels;
        wopts.bits_per_sample = ds.bits_per_sample;
        wopts.sample_rate     = ds.sample_rate;
        // Restore original WAV non-PCM chunks if present.
        flakepp::metadata::wave_preserve::Chunks preserved;
        if (opt.preserve_wave && !use_stdin) {
            const auto flac_bytes = flakepp::io::read_all(opt.input);
            (void)flakepp::metadata::wave_preserve::extract_from_flac(
                std::span<const flakepp::u8>(flac_bytes.data(),
                                             flac_bytes.size()),
                preserved);
        }
        if (use_stdout) {
            flakepp::decode::write_wav(std::cout, ds.samples, wopts);
        } else {
            flakepp::decode::write_wav(
            opt.output, ds.samples, wopts,
            std::span<const flakepp::u8>(preserved.head.data(),
                                         preserved.head.size()),
            std::span<const flakepp::u8>(preserved.tail.data(),
                                         preserved.tail.size()));
        }
    }

    if (!opt.quiet) {
        std::printf("  decoded           : %zu frames, %zu samples\n",
                    ds.frames_seen, ds.samples.size() /
                        static_cast<std::size_t>(ds.channels));
        std::printf("  format            : %d Hz / %d ch / %d bps\n",
                    ds.sample_rate, ds.channels, ds.bits_per_sample);
        std::printf("  output            : %s\n", opt.output.c_str());
    }
    return 0;
}


// ===========================================================================
// cmd_meta — inspect / edit metadata
// ===========================================================================
namespace {

std::vector<flakepp::u8> strip_block_type(
    std::span<const flakepp::u8> raw, int type_to_drop) {
    std::vector<flakepp::u8> out;
    std::size_t pos = 0;
    while (pos + 4 <= raw.size()) {
        const int type = raw[pos] & 0x7F;
        const flakepp::u32 len = (flakepp::u32(raw[pos+1]) << 16)
                               | (flakepp::u32(raw[pos+2]) << 8)
                               |  flakepp::u32(raw[pos+3]);
        if (pos + 4 + len > raw.size()) break;
        if (type != type_to_drop) {
            out.insert(out.end(),
                raw.begin() + static_cast<std::ptrdiff_t>(pos),
                raw.begin() + static_cast<std::ptrdiff_t>(pos + 4 + len));
        }
        pos += 4 + len;
    }
    return out;
}

int replace_metadata_atomically(
    const std::filesystem::path& target,
    std::vector<flakepp::u8> new_blocks) {
    auto chain = flakepp::metadata::MetadataChain::parse(new_blocks);
    const auto tmp = std::filesystem::path(target.string() + ".flakepp.meta.tmp");
    chain.write_new_file(target, tmp);
    std::error_code ec;
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        throw IoError("meta: rename failed: " + ec.message());
    }
    return 0;
}

} // namespace

int cmd_meta(const Options& opt) {
    ensure_input_exists(opt.input);
    const std::string action = opt.action.empty() ? "show" : opt.action;

    if (action == "show") {
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        const auto& mb = parsed.metadata_blocks;
        std::printf("metadata for %s:\n", opt.input.c_str());
        std::size_t pos = 0;
        while (pos + 4 <= mb.size()) {
            const int type = mb[pos] & 0x7F;
            const bool last = (mb[pos] & 0x80) != 0;
            const flakepp::u32 len = (flakepp::u32(mb[pos+1]) << 16)
                                   | (flakepp::u32(mb[pos+2]) << 8)
                                   |  flakepp::u32(mb[pos+3]);
            std::printf("  [%d] type=%d len=%u%s\n",
                        static_cast<int>(pos), type, len,
                        last ? " (last)" : "");
            if (type == 4) {
                try {
                    auto vc = flakepp::metadata::VorbisComment::parse(
                        std::span<const flakepp::u8>(mb.data() + pos + 4, len));
                    for (const auto& [k, v] : vc.entries) {
                        std::printf("        %s=%s\n",
                                    k.c_str(), v.c_str());
                    }
                } catch (...) {}
            }
            pos += 4 + len;
            if (last) break;
        }
        return 0;
    }

    if (action == "set") {
        if (opt.tags.empty()) fail("meta set: at least one --tag required");
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would set %zu tag(s) in %s\n",
                        opt.tags.size(), opt.input.c_str());
            for (const auto& t : opt.tags) {
                std::printf("  + %s\n", t.c_str());
            }
            return 0;
        }
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        auto blocks = strip_block_type(parsed.metadata_blocks, 4);
        flakepp::metadata::VorbisComment vc;
        for (const auto& t : opt.tags) {
            const auto eq = t.find('=');
            if (eq == std::string::npos) {
                fail("meta set: expected KEY=VALUE, got: " + t);
            }
            vc.set(t.substr(0, eq), t.substr(eq + 1));
        }
        auto payload = vc.serialize();
        blocks.push_back(0x04u);  // header, last-flag set later
        blocks.push_back(static_cast<flakepp::u8>((payload.size() >> 16) & 0xFF));
        blocks.push_back(static_cast<flakepp::u8>((payload.size() >>  8) & 0xFF));
        blocks.push_back(static_cast<flakepp::u8>( payload.size()        & 0xFF));
        blocks.insert(blocks.end(), payload.begin(), payload.end());
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    if (action == "remove") {
        if (opt.tags.empty()) fail("meta remove: at least one --tag required");
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would remove %zu key(s) from %s\n",
                        opt.tags.size(), opt.input.c_str());
            for (const auto& k : opt.tags) {
                std::printf("  - %s\n", k.c_str());
            }
            return 0;
        }
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        // Find the first VC block and remove keys from it.
        const auto& mb = parsed.metadata_blocks;
        std::vector<flakepp::u8> blocks;
        std::size_t pos = 0;
        bool vc_done = false;
        while (pos + 4 <= mb.size()) {
            const int type = mb[pos] & 0x7F;
            const flakepp::u32 len = (flakepp::u32(mb[pos+1]) << 16)
                                   | (flakepp::u32(mb[pos+2]) << 8)
                                   |  flakepp::u32(mb[pos+3]);
            if (pos + 4 + len > mb.size()) break;
            if (type == 4 && !vc_done) {
                auto vc = flakepp::metadata::VorbisComment::parse(
                    std::span<const flakepp::u8>(mb.data() + pos + 4, len));
                for (const auto& k : opt.tags) vc.remove(k);
                auto payload = vc.serialize();
                blocks.push_back(0x04u);
                blocks.push_back(static_cast<flakepp::u8>((payload.size() >> 16) & 0xFF));
                blocks.push_back(static_cast<flakepp::u8>((payload.size() >>  8) & 0xFF));
                blocks.push_back(static_cast<flakepp::u8>( payload.size()        & 0xFF));
                blocks.insert(blocks.end(), payload.begin(), payload.end());
                vc_done = true;
            } else {
                blocks.insert(blocks.end(),
                    mb.begin() + static_cast<std::ptrdiff_t>(pos),
                    mb.begin() + static_cast<std::ptrdiff_t>(pos + 4 + len));
            }
            pos += 4 + len;
        }
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    if (action == "copy") {
        if (opt.output.empty()) fail("meta copy: missing destination");
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would copy metadata "
                        "%s -> %s\n",
                        opt.input.c_str(), opt.output.c_str());
            return 0;
        }
        auto src = flakepp::recompress::parse_flac(opt.input);
        auto src_chain = flakepp::metadata::MetadataChain::parse(
            std::span<const flakepp::u8>(
                src.metadata_blocks.data(), src.metadata_blocks.size()));
        flakepp::metadata::MetadataChain dst;
        flakepp::metadata::copy_metadata(src_chain, dst);
        auto blocks = dst.serialize();
        // copy_metadata preserves STREAMINFO exclusion already.
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.output, std::move(blocks));
    }

    if (action == "padding") {
        const int sz = (opt.padding_size < 0) ? 8192 : opt.padding_size;
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would set padding to %d bytes "
                        "in %s\n", sz, opt.input.c_str());
            return 0;
        }
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        auto blocks = strip_block_type(parsed.metadata_blocks, 1);
        if (sz > 0) {
            blocks.push_back(0x01u);
            blocks.push_back(static_cast<flakepp::u8>((sz >> 16) & 0xFF));
            blocks.push_back(static_cast<flakepp::u8>((sz >>  8) & 0xFF));
            blocks.push_back(static_cast<flakepp::u8>( sz        & 0xFF));
            blocks.resize(blocks.size() + static_cast<std::size_t>(sz), 0);
        }
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    fail("meta: unknown --action (show|set|remove|copy|padding)");
}

// ===========================================================================
// cmd_ogg — wrap / unwrap
// ===========================================================================
int cmd_ogg(const Options& opt) {
    ensure_input_exists(opt.input);
    if (opt.output.empty()) fail("ogg: missing output file");
    const std::string action = opt.action.empty() ? "wrap" : opt.action;

    std::vector<flakepp::u8> data;
    try {
        data = flakepp::io::read_all(opt.input);
    } catch (const flakepp::IoError& e) {
        fail(std::string("ogg: ") + e.what());
    }

    std::vector<flakepp::u8> out;
    if (action == "wrap") {
        // Deterministic serial from stream params (same formula the
        // encoder uses, so round-trip is stable).
        flakepp::u32 serial = 2166136261u;
        auto mix = [&serial](flakepp::u64 v) {
            for (int i = 0; i < 8; ++i) {
                serial ^= static_cast<flakepp::u8>((v >> (i * 8)) & 0xFF);
                serial *= 16777619u;
            }
        };
        mix(data.size());
        try {
            out = flakepp::ogg::wrap_flac(data, serial);
        } catch (const flakepp::FlakeError& e) {
            fail(std::string("ogg wrap: ") + e.what());
        }
    } else if (action == "unwrap") {
        flakepp::ogg::ChainedInfo info;
        try {
            out = flakepp::ogg::unwrap_flac_chained(data, &info);
        } catch (const flakepp::FlakeError& e) {
            fail(std::string("ogg unwrap: ") + e.what());
        }
        if (info.links.size() > 1) {
            std::cerr << "flakepp: ogg unwrap: " << info.links.size()
                      << " links concatenated into output\n";
        }
    } else {
        fail("ogg: unknown --action (wrap|unwrap)");
    }

    if (opt.dry_run) {
        std::printf("ogg: --dry-run: would %s %s -> %s "
                    "(%zu -> %zu bytes)\n",
                    action.c_str(), opt.input.c_str(),
                    opt.output.c_str(), data.size(), out.size());
        return 0;
    }
    std::ofstream fout(opt.output, std::ios::binary | std::ios::trunc);
    fout.write(reinterpret_cast<const char*>(out.data()),
               static_cast<std::streamsize>(out.size()));
    if (!fout) fail("ogg: write failed");

    if (!opt.quiet) {
        std::printf("  %s: %zu -> %zu bytes\n",
                    action.c_str(), data.size(), out.size());
    }
    return 0;
}

// ===========================================================================
// cmd_cue — show / validate
// ===========================================================================
int cmd_cue(const Options& opt) {
    ensure_input_exists(opt.input);
    const std::string action = opt.action.empty() ? "show" : opt.action;

    flakepp::cue::Album album;
    try {
        album = flakepp::cue::parse_file(opt.input);
    } catch (const flakepp::FlakeError& e) {
        fail(std::string("cue: ") + e.what());
    }

    if (action == "show" || action == "validate") {
        if (opt.dry_run) {
            std::printf("cue %s is read-only; --dry-run has no effect\n",
                        action.c_str());
        }
        std::printf("album: %s\n", album.title.c_str());
        std::printf("performer: %s\n", album.performer.c_str());
        std::printf("tracks: %zu\n", album.tracks.size());
        for (const auto& t : album.tracks) {
            std::printf("  %02d  %-40s start=%llu pregap=%s\n",
                        t.number, t.title.c_str(),
                        static_cast<unsigned long long>(t.start_sample()),
                        t.has_pregap ? "yes" : "no");
        }
        if (action == "validate") {
            bool ok = true;
            for (std::size_t i = 1; i < album.tracks.size(); ++i) {
                if (album.tracks[i].start_sample() <
                    album.tracks[i - 1].start_sample()) {
                    std::fprintf(stderr,
                        "cue: track %d starts before track %d\n",
                        album.tracks[i].number,
                        album.tracks[i - 1].number);
                    ok = false;
                }
            }
            return ok ? 0 : 1;
        }
    } else {
        fail("cue: unknown --action (show|validate)");
    }
    return 0;
}

// ===========================================================================
// cmd_apply_correction — lossy FLAC + .corr -> WAV
// ===========================================================================
int cmd_apply_correction(const Options& opt) {
    ensure_input_exists(opt.input);
    if (opt.output.empty()) fail("apply-correction: missing output file");
    if (opt.hybrid_correction_path.empty()) {
        fail("apply-correction: --with-correction PATH is required");
    }
    ensure_input_exists(opt.hybrid_correction_path);

    auto ds = decode_flac_bytes(flakepp::io::read_all(opt.input),
                                /*verify_md5=*/false);

    flakepp::lossy::hybrid::HybridCorrection corr;
    try {
        corr = flakepp::lossy::hybrid::read_correction_file(
            opt.hybrid_correction_path);
    } catch (const flakepp::FlakeError& e) {
        fail(std::string("apply-correction: ") + e.what());
    }
    flakepp::lossy::hybrid::apply_hybrid(ds.samples, corr);

    flakepp::decode::WavWriteOptions wopts;
    wopts.channels        = ds.channels;
    wopts.bits_per_sample = ds.bits_per_sample;
    wopts.sample_rate     = ds.sample_rate;
    flakepp::decode::write_wav(opt.output, ds.samples, wopts);

    if (!opt.quiet) {
        std::printf("  correction applied: %zu samples\n",
                    ds.samples.size());
        std::printf("  output: %s\n", opt.output.c_str());
    }
    return 0;
}


// ===========================================================================
// cmd_simd — list available levels
// ===========================================================================
int cmd_simd(const Options& opt) {
    (void)opt;
    const auto& f = flakepp::cpu_features();
    const auto cur = flakepp::simd::current_level();
    std::printf("SIMD dispatch:\n");
    std::printf("  current level : %s\n",
                flakepp::simd::level_name(cur));
    std::printf("\nAvailable levels:\n");
    std::printf("  %-8s : always\n", "scalar");
    if (f.sse41) std::printf("  %-8s : yes\n", "sse41");
    else         std::printf("  %-8s : no (not on CPU)\n", "sse41");
    if (f.avx2 && f.fma) std::printf("  %-8s : yes\n", "avx2");
    else                 std::printf("  %-8s : no (CPU or build)\n", "avx2");
    if (f.avx512f && f.avx512bw && f.avx512vl)
        std::printf("  %-8s : yes\n", "avx512");
    else
        std::printf("  %-8s : no (CPU or build)\n", "avx512");
    std::printf("\nUse --simd=<level> to force a level.\n");
    return 0;
}


int run(const Options& opt) {
    validate_options_for_command(opt);
    if (opt.jobs > 0) {
        flakepp::set_global_threads(static_cast<unsigned>(opt.jobs));
    }
    const std::string& cmd = opt.command;

    if (opt.list_presets) {
        const bool ru =
            flakepp::i18n::active_lang() ==
            flakepp::i18n::Lang::Ru;
        auto print_full = [](const std::string& full) {
            std::size_t start = 0;
            while (start < full.size()) {
                const std::size_t nl = full.find('\n', start);
                const std::size_t end = (nl == std::string::npos)
                    ? full.size() : nl;
                std::fwrite("    ", 1, 4, stdout);
                std::fwrite(full.data() + start, 1,
                            end - start, stdout);
                std::fputc('\n', stdout);
                if (nl == std::string::npos) break;
                start = end + 1;
            }
        };
        std::printf(ru
            ? "Пресеты lossless (от быстрого к медленному):\n"
            : "Lossless presets (fastest to slowest):\n");
        for (const auto& n : flakepp::presets::lossless_names()) {
            std::printf("  %-14s %s\n", n.c_str(),
                flakepp::presets::describe_lossless(n, ru).c_str());
            if (opt.verbose) print_full(
                flakepp::presets::describe_lossless_full(n, ru));
        }
        std::printf("\n");
        std::printf(ru
            ? "Пресеты lossy (от агрессивного к прозрачному):\n"
            : "Lossy presets (aggressive to near-transparent):\n");
        for (const auto& n : flakepp::presets::lossy_names()) {
            std::printf("  %-14s %s\n", n.c_str(),
                flakepp::presets::describe_lossy(n, ru).c_str());
            if (opt.verbose) print_full(
                flakepp::presets::describe_lossy_full(n, ru));
        }
        return 0;
    }
    if (cmd == "help") {
        if (opt.input.empty()) { print_usage(std::cout); }
        else { print_help_topic(std::cout, opt.input); }
        return 0;
    }
    if (cmd == "version" || cmd == "--version") { print_version(std::cout); return 0; }
    if (cmd == "cpu")    { print_cpu(std::cout); return 0; }

    if (cmd == "decode")     return cmd_decode(opt);
    if (cmd == "meta")       return cmd_meta(opt);
    if (cmd == "ogg")        return cmd_ogg(opt);
    if (cmd == "cue")        return cmd_cue(opt);
    if (cmd == "apply-correction") return cmd_apply_correction(opt);
    if (cmd == "simd")       return cmd_simd(opt);
    if (cmd == "encode")     return cmd_encode(opt);
    if (cmd == "recompress") return cmd_recompress(opt);
    if (cmd == "split")      return cmd_split(opt);
    if (cmd == "library")    return cmd_library(opt);
    if (cmd == "info")       return cmd_info(opt);
    if (cmd == "verify")     return cmd_verify(opt);

    std::cerr << "flakepp: unknown command: " << cmd << "\n\n";
    print_usage(std::cerr);
    return 2;
}


namespace {

// Shell-quote an argument for std::system(). Unix: single-quote,
// escaping embedded ' as '\''. Windows: double-quote with
// backslash-aware escaping; refuse cmd.exe metacharacters
// (% ! and newlines) since std::system routes through cmd.exe.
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
                    const std::string cmd =
                        std::string("aucdtect") +
                        (opt.aucdtect_spectrogram ? " --spectrogram" : "") +
                        " -t " + shell_quote(f.string());
                    (void)std::system(cmd.c_str());
                }
                if (opt.replaygain) {
                    const std::string cmd =
                        "metaflac --add-replay-gain " +
                        shell_quote(f.string());
                    (void)std::system(cmd.c_str());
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

} // namespace

int main(int argc, char** argv) {
    flakepp::init_allocator();
    flakepp::signal::install();
    try {
        const auto opt = parse_args(argc, argv);
        if (opt && opt->version_only) {
            print_version(std::cout);
            return 0;
        }
        if (!opt || opt->help) {
            if (opt && !opt->help_topic.empty()) {
                print_help_topic(std::cout, opt->help_topic);
            } else if (opt && opt->help_index_only) {
                print_help_index(std::cout);
            } else {
                print_usage(std::cout);
            }
            return opt ? 0 : 1;
        }
        if (opt->list_presets) {
            return run(*opt);
        }
        if (opt->command.empty()) {
            print_usage(std::cout);
            return 1;
        }
        return run(*opt);
    } catch (const flakepp::signal::CancelledError&) {
        std::cerr << "flakepp: cancelled by user\n";
        return 130;
    } catch (const flakepp::FlakeError& e) {
        std::cerr << "flakepp: " << e.what() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "flakepp: unexpected error: " << e.what() << '\n';
        return 1;
    }
}