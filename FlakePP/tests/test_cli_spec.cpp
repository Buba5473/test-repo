// Flake++ — test_cli_spec.cpp
// Validates the CliSpec registry: every flag that the CLI accepts must
// be discoverable via i18n::flag_is_known(). This catches the class of
// bug where a new flag is added to parse_args() but never registered in
// kArgs, leaving it invisible to --help and untestable by tooling.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/i18n.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>

int main() {
    std::printf("test_cli_spec: running ...\n");

    // Baseline: the help system produced at least one topic.
    const auto topics = flakepp::i18n::all_topics();
    CHECK(!topics.empty());

    // Flags added across the TAK / Bonk / SFBAudioEngine / APE iterations.
    // If any of these fails, it means the flag exists in the parser but
    // was never registered in kArgs (a regression of the CliSpec contract).
    const std::vector<std::string> must_be_known = {
        // decode group
        "--decode-range", "--md5-check", "--no-md5-check",
        "--preserve-wave", "--no-preserve-wave", "--format",
        // info group
        "--info-properties", "--ape-verify", "--ape-md5",
        "--info-incremental", "--info-stereo-analysis",
        // encode group
        "--tap-quant", "--lossy-fast", "--parcor",
        "--profile", "--abr", "--abr-target",
        "--stereo", "--loose-stereo",
        "--dds", "--dds-iterations", "--dds-seed",
        "--stochastic-lpc", "--stochastic-seed", "--stochastic-noise",
        "--adaptive-order", "--no-adaptive-order",
        "--joint-partitions", "--windows", "--lpc-window",
        // lossy group
        "--lossy", "--lossy-profile", "--lossy-quality",
        "--lossy-mode", "--lossy-bits", "--lossy-target-ratio",
        "--a-weighting", "--spectral-weighting",
        "--psychoacoustic", "--multiscale-psycho",
        "--banded-lsb", "--mdct-psycho", "--mdct-vad", "--vad-gate",
        "--use-gradient-lsb", "--no-parcor-noise-floor",
        // recompress group
        "--in-place", "--no-reuse", "--drop-metadata", "--tag-compression",
        // library group
        "--aucdtect", "--aucdtect-spectrogram", "--prune", "--replaygain",
        // split group
        "--cue", "--template", "--overwrite",
        "--delete-source", "--prepend-pregap", "--discard-pregap",
        // global
        "--help", "--version", "--lang", "--config",
        "--json", "--jobs", "--force", "--quiet",
        "--dry-run", "--exclude", "--no-lock", "--no-quota-check",
        "--journal", "--progress", "--no-progress",
        "--details", "--simd", "--verbose",
        "--list-presets", "--dump-config",
    };

    for (const auto& f : must_be_known) {
        if (!flakepp::i18n::flag_is_known(f)) {
            std::fprintf(stderr,
                "FAIL: flag '%s' is used by the CLI parser but not "
                "registered in i18n::kArgs (would be invisible to "
                "--help and unvalidatable by tooling)\n",
                f.c_str());
            ++test_util::failures();
        }
    }

    // Negative: made-up flags must not be reported as known.
    CHECK(!flakepp::i18n::flag_is_known("--this-flag-does-not-exist"));
    CHECK(!flakepp::i18n::flag_is_known(""));
    CHECK(!flakepp::i18n::flag_is_known("not-a-flag"));

    // -------------------------------------------------------------------
    // Source-level cross-check: every `a == "--FLAG"` in
    // parse_args() must be registered in kArgs. This catches the
    // class of bug where a flag is wired in the parser but invisible
    // to --help and --help-list (real examples caught by this check:
    // --multiscale, --mdct-psycho, --mdct-vad, --multiscale-psycho,
    // --banded-lsb, and the stale duplicate of --replaygain).
    //
    // The check parses the source file at test time; it does not
    // depend on runtime state, so it also catches flags that only
    // appear behind a build-time #if. If main.cpp cannot be located,
    // the check skips with a printed notice rather than failing —
    // in-source builds and unusual layouts are tolerated.
    // -------------------------------------------------------------------
    {
        namespace fs = std::filesystem;
        const auto this_file = fs::path(__FILE__);
        fs::path main_cpp;
        for (const auto& candidate : {
                this_file.parent_path().parent_path()
                    / "src" / "cli" / "options.cpp",
                fs::path("src/cli/options.cpp"),
                fs::path("../src/cli/options.cpp"),
                fs::path("../../src/cli/options.cpp"),
            }) {
            std::error_code ec;
            if (fs::exists(candidate, ec)) {
                main_cpp = candidate;
                break;
            }
        }
        if (main_cpp.empty()) {
            std::printf("  (skipped source-level cross-check: "
                        "main.cpp not found)\n");
        } else {
            std::ifstream in(main_cpp);
            if (!in) {
                std::printf("  (skipped source-level cross-check: "
                            "cannot open %s)\n",
                            main_cpp.string().c_str());
            } else {
                std::string text(
                    (std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());
                // Match `a == "--flag"` — short flags and
                // kShortFlagMap entries are ignored; those are
                // mapped to long forms elsewhere.
                const std::regex re(
                    R"re(a\s*==\s*"(--[a-z0-9][a-z0-9-]+)")re");
                std::set<std::string> parsed;
                for (auto it = std::sregex_iterator(
                         text.begin(), text.end(), re);
                     it != std::sregex_iterator(); ++it) {
                    parsed.insert((*it)[1].str());
                }
                for (const auto& flag : parsed) {
                    if (!flakepp::i18n::flag_is_known(flag)) {
                        std::fprintf(stderr,
                            "FAIL: flag '%s' is parsed in main.cpp "
                            "but missing from i18n::kArgs "
                            "(invisible to --help and --help-list)\n",
                            flag.c_str());
                        ++test_util::failures();
                    }
                }
                std::printf("  source-level cross-check: %zu flag(s) "
                            "parsed, all accounted for\n",
                            parsed.size());
            }
        }
    }


    // Regression: every registered topic must yield non-empty
    // help text under every language. This catches missing
    // `ru` fields (nullptr crash before arg_detail guard was
    // added; silent fallback afterwards).
    {
        const auto saved = flakepp::i18n::active_lang();
        for (auto lang : {flakepp::i18n::Lang::En,
                          flakepp::i18n::Lang::Ru}) {
            flakepp::i18n::set_lang(lang);
            for (const auto& t : topics) {
                const auto text = flakepp::i18n::help_topic(t);
                if (text.empty()) {
                    std::fprintf(stderr,
                        "FAIL: help_topic('%s') empty for lang %s\n",
                        t.c_str(),
                        flakepp::i18n::lang_code(lang));
                    ++test_util::failures();
                }
            }
        }
        flakepp::i18n::set_lang(saved);
    }


    // -------------------------------------------------------------------
    // --abr: shape check.
    // --abr now accepts an optional inline value (--abr=1.5),
    // a greedy numeric token (--abr 1.5), and the bare form.
    // Verify both branches are present in main.cpp. Compilation
    // of main.cpp validates the rest. Self-contained scope:
    // main_cpp is local to this block.
    // -------------------------------------------------------------------
    {
        namespace fs = std::filesystem;
        const auto this_file = fs::path(__FILE__);
        fs::path main_cpp;
        for (const auto& candidate : {
                this_file.parent_path().parent_path()
                    / "src" / "cli" / "options.cpp",
                fs::path("src/cli/options.cpp"),
                fs::path("../src/cli/options.cpp"),
                fs::path("../../src/cli/options.cpp"),
            }) {
            std::error_code ec;
            if (fs::exists(candidate, ec)) {
                main_cpp = candidate;
                break;
            }
        }
        if (!main_cpp.empty()) {
            std::ifstream in(main_cpp);
            if (in) {
                std::string text((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
                const bool has_inline =
                    text.find("a.substr(0, 6) == \"--abr=\"") !=
                    std::string::npos;
                const bool has_bare =
                    text.find("a == \"--abr\"") != std::string::npos;
                if (!has_inline || !has_bare) {
                    std::fprintf(stderr,
                        "FAIL: --abr optional-value handling incomplete "
                        "(inline=%d, bare=%d)\n",
                        int(has_inline), int(has_bare));
                    ++test_util::failures();
                }
            }
        }
    }

    // -------------------------------------------------------------------
    // Per-command help must mention the flags that command accepts.
    // Previously, help meta/ogg/cue/simd/verify printed
    // "(no specific arguments)" even though each command accepts at
    // least one flag: --action (meta/ogg/cue), --simd (simd),
    // --details (verify), --tag (meta set).
    // -------------------------------------------------------------------
    {
        constexpr const char* kCmdFlag[][2] = {
            {"meta",   "--action"},
            {"ogg",    "--action"},
            {"cue",    "--action"},
            {"simd",   "--simd"},
            {"verify", "--details"},
            {"meta",   "--tag"},
        };
        for (const auto& entry : kCmdFlag) {
            const std::string cmd  = entry[0];
            const std::string flag = entry[1];
            const auto text = flakepp::i18n::help_command(cmd);
            if (text.empty()) {
                std::fprintf(stderr,
                    "FAIL: help_command('%s') is empty\n", cmd.c_str());
                ++test_util::failures();
                continue;
            }
            if (text.find(flag) == std::string::npos) {
                std::fprintf(stderr,
                    "FAIL: help_command('%s') does not mention %s\n",
                    cmd.c_str(), flag.c_str());
                ++test_util::failures();
            }
        }
    }

    // Multi-category flags must be reachable BOTH via --help=--flag
    // AND via help <command>. find_arg() returns the first entry by
    // name; a duplicate entry would be silently shadowed, so the
    // '|'-separated category field is the only correct way to
    // register a flag for several commands.
    for (const auto* flag : {"--action", "--simd", "--details", "--tag"}) {
        const auto text = flakepp::i18n::help_argument(flag);
        if (text.empty()) {
            std::fprintf(stderr,
                "FAIL: help_argument('%s') is empty\n", flag);
            ++test_util::failures();
        }
    }

    // --action's hint must enumerate the real sub-action values;
    // previously it was the opaque "<sub>".
    {
        const auto text = flakepp::i18n::help_argument("--action");
        for (const char* v : {"show", "set", "remove", "copy",
                              "padding", "wrap", "unwrap", "validate"}) {
            if (text.find(v) == std::string::npos) {
                std::fprintf(stderr,
                    "FAIL: --action help does not mention '%s'\n", v);
                ++test_util::failures();
            }
        }
    }


    // -------------------------------------------------------------------
    // --output: multi-category parity.
    //
    // Every command that writes to opt.output must show --output in
    // its help. Commands that don't read opt.output must NOT show it
    // (over-broad category hides the flag in commands that ignore
    // it). find_arg() must resolve -o and --output to the SAME
    // ArgDoc entry (short-to-long parity).
    // -------------------------------------------------------------------
    {
        // Positive: these commands accept -o / --output.
        constexpr const char* kOutputCmds[] = {
            "encode", "recompress", "split", "decode",
            "meta", "ogg", "apply-correction",
        };
        for (const char* cmd : kOutputCmds) {
            const auto text = flakepp::i18n::help_command(cmd);
            if (text.find("--output") == std::string::npos) {
                std::fprintf(stderr,
                    "FAIL: help_command('%s') does not mention --output\n",
                    cmd);
                ++test_util::failures();
            }
        }

        // Negative: these commands do NOT read opt.output. If
        // --output appears here, the category was over-broad.
        constexpr const char* kNoOutputCmds[] = {
            "info", "verify", "library", "simd", "cue",
        };
        for (const char* cmd : kNoOutputCmds) {
            const auto text = flakepp::i18n::help_command(cmd);
            if (text.find("--output") != std::string::npos) {
                std::fprintf(stderr,
                    "FAIL: help_command('%s') wrongly mentions --output "
                    "(command does not use opt.output)\n",
                    cmd);
                ++test_util::failures();
            }
        }

        // Short-to-long parity: -o and --output must resolve to the
        // same ArgDoc entry. find_arg() matches on either field.
        const auto via_long  = flakepp::i18n::help_argument("--output");
        const auto via_short = flakepp::i18n::help_argument("-o");
        if (via_long.empty() || via_short.empty() ||
            via_long != via_short) {
            std::fprintf(stderr,
                "FAIL: -o and --output resolve to different entries "
                "(long=%zu bytes, short=%zu bytes)\n",
                via_long.size(), via_short.size());
            ++test_util::failures();
        }
    }

    if (test_util::failures() == 0) {
        std::printf("test_cli_spec: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_cli_spec: %d failure(s)\n",
                 test_util::failures());
    return 1;
}