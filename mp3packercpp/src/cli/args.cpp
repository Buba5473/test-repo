// ============================================================================
//  mp3packercpp — CLI argument parsing (table-driven implementation)
//  ---------------------------------------------------------------------------
//  See cli/args.hpp for the public interface.
//
//  Design: one declarative row per option
//  --------------------------------------
//  Every switch is a row in kOptionRules: canonical name, up to two aliases,
//  whether it takes a value, whether it accepts the "--name=value" spelling,
//  and a typed setter. Aliases live in the row itself, so "--threads" and
//  "--jobs" cannot drift apart and there is no separate normalization chain.
//
//  Setters are composable and type-safe:
//    set_bool<&CliOptions::field, value>  — plain boolean flag
//    set_int / set_u32                    — numeric flag (--quiet, --serial)
//    set_mode<Mode>                       — exclusive mode switch
//    set_mode_repeat<Mode>                — mode switch that tolerates repeats
//    val_*                                — one reusable parser per value kind
//
//  Adding an option means adding one row (plus one val_* function if it needs
//  a new value kind). The dispatch loop below never changes.
//
//  Compile-time guards: rule names/aliases must be unique, every row must
//  carry a setter, and "--name=value" support implies a value is taken.
//
//  License: MIT
// ============================================================================
#include "cli/args.hpp"
#include "core/bitrate_ctrl.hpp"
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>

namespace fs = std::filesystem;

namespace mp3packer::cli::args {
namespace {

using mp3packer::core::parse_bitrate_arg;

// ---------------------------------------------------------------------------
//  Strict numeric parsing: from_chars accepts a prefix ("4x" -> 4), so every
//  numeric option must verify the whole token was consumed.
// ---------------------------------------------------------------------------
template <typename T>
[[nodiscard]] bool
parse_uint_strict(std::string_view s, T& out) noexcept
{
    if (s.empty()) return false;
    const auto rc = std::from_chars(s.data(), s.data() + s.size(), out);
    return rc.ec == std::errc{} && rc.ptr == s.data() + s.size();
}

[[nodiscard]] bool
parse_double_strict(std::string_view s, double& out) noexcept
{
    if (s.empty()) return false;
    const auto rc = std::from_chars(s.data(), s.data() + s.size(), out);
    return rc.ec == std::errc{} && rc.ptr == s.data() + s.size();
}

[[nodiscard]] std::string
fmt_unknown_option(std::string_view opt)
{
    return i18n::trf(i18n::Str::ErrUnknownOption, opt);
}

[[nodiscard]] std::string
fmt_missing_value(std::string_view opt)
{
    return i18n::trf(i18n::Str::ErrMissingValue, opt);
}

// ---------------------------------------------------------------------------
//  DSL context handed to every setter.
// ---------------------------------------------------------------------------
struct ParseCtx {
    CliOptions&      o;
    ParseArgsResult& result;
    bool&            mode_set;
    std::string_view name;    ///< canonical spelling, used in diagnostics
    std::string_view value;   ///< empty for valueless options
};

using Setter = bool (*)(ParseCtx&);

// ---------------------------------------------------------------------------
//  Typed setters (the "verbs" of the DSL)
// ---------------------------------------------------------------------------
template <bool CliOptions::*Field, bool Value>
bool set_bool(ParseCtx& c) { c.o.*Field = Value; return true; }

template <int CliOptions::*Field, int Value>
bool set_int(ParseCtx& c) { c.o.*Field = Value; return true; }

template <u32 CliOptions::*Field, u32 Value>
bool set_u32(ParseCtx& c) { c.o.*Field = Value; return true; }

// --repair is a superset of --tolerate-bad-frames: skip damaged frames AND
// re-derive under-reported part2_3_length fields (lossless).
bool set_repair(ParseCtx& c)
{
    c.o.repair              = true;
    c.o.tolerate_bad_frames = true;
    return true;
}

bool set_verbose(ParseCtx& c)
{
    if (c.o.verbosity < 2) ++c.o.verbosity;
    return true;
}

template <CliMode M>
bool set_mode(ParseCtx& c)
{
    if (c.mode_set) {
        c.result.error = i18n::trf(i18n::Str::ErrConflictingModes, c.name);
        return false;
    }
    c.o.mode   = M;
    c.mode_set = true;
    return true;
}

// --estimate (and its -t / --test aliases) may be repeated; every other
// mode switch is strictly exclusive.
template <CliMode M>
bool set_mode_repeat(ParseCtx& c)
{
    if (c.mode_set && c.o.mode != M) {
        c.result.error = i18n::trf(i18n::Str::ErrConflictingModes, c.name);
        return false;
    }
    c.o.mode   = M;
    c.mode_set = true;
    return true;
}

// ---------------------------------------------------------------------------
//  Value parsers (one per value kind)
// ---------------------------------------------------------------------------
bool val_output(ParseCtx& c)
{
    c.o.output_path = fs::path{std::string{c.value}};
    return true;
}

bool val_min_bitrate(ParseCtx& c)
{
    const auto parsed = parse_bitrate_arg(c.value);
    if (!parsed.has_value()) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidMinBitrate, c.value);
        return false;
    }
    c.o.min_bitrate_kbps = *parsed;
    return true;
}

bool val_jobs(ParseCtx& c)
{
    u32 n = 0;
    if (!parse_uint_strict(c.value, n) || n == 0 || n > 256u) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidJobs, c.value);
        return false;
    }
    c.o.jobs = n;
    return true;
}

bool val_depth(ParseCtx& c)
{
    if (c.value == "quick")     { c.o.self_test_depth = 0; return true; }
    if (c.value == "full")      { c.o.self_test_depth = 1; return true; }
    c.result.error = i18n::trf(i18n::Str::ErrInvalidDepth, c.value);
    return false;
}

bool val_seed(ParseCtx& c)
{
    std::uint64_t n = 0;
    if (!parse_uint_strict(c.value, n)) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidSeed, c.value);
        return false;
    }
    c.o.self_test_seed = n;
    return true;
}

bool val_fuzz_lite(ParseCtx& c)
{
    unsigned long long n = 0;
    if (!parse_uint_strict(c.value, n) || n > 1000000ull) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidFuzzLite, c.value);
        return false;
    }
    c.o.self_test_fuzz_iters = static_cast<std::size_t>(n);
    // symmetric with set_mode() — explicit other mode is an error.
    if (c.mode_set && c.o.mode != CliMode::SelfTest) {
        c.result.error = i18n::trf(i18n::Str::ErrConflictingModes, c.name);
        return false;
    }
    if (!c.mode_set) { c.o.mode = CliMode::SelfTest; c.mode_set = true; }
    return true;
}

bool val_max_frames(ParseCtx& c)
{
    unsigned long long n = 0;
    if (!parse_uint_strict(c.value, n)
        || n > std::numeric_limits<std::size_t>::max())
    {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidMaxFrames, c.value);
        return false;
    }
    c.o.max_frames = static_cast<std::size_t>(n);
    return true;
}

bool val_chunk_frames(ParseCtx& c)
{
    if (c.value == "auto") { c.o.chunk_frames = 1000; return true; }
    u32 n = 0;
    if (!parse_uint_strict(c.value, n) || n > 65536u) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidChunkFrames, c.value);
        return false;
    }
    c.o.chunk_frames = n;
    return true;
}

bool val_fill_max_raise(ParseCtx& c)
{
    u32 n = 0;
    if (!parse_uint_strict(c.value, n) || n > 14u) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidFillMaxRaise, c.value);
        return false;
    }
    c.o.fill_reservoir_max_raise = static_cast<u8>(n);
    return true;
}

bool val_vbr_header(ParseCtx& c)
{
    if (c.value != "xing" && c.value != "vbri" && c.value != "none") {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidVbrHeader, c.value);
        return false;
    }
    c.o.vbr_header = std::string{c.value};
    return true;
}

bool val_lang(ParseCtx& c)
{
    const auto parsed = i18n::parse_lang_code(c.value);
    if (!parsed.has_value()) {
        c.result.error = i18n::trf(i18n::Str::ErrLangUnknown, c.value);
        return false;
    }
    c.o.lang = *parsed;
    return true;
}

bool val_cbr(ParseCtx& c)
{
    // "max" revives VbrToCbrConfig::TargetMode::MatchMaximum.
    if (c.value == "max") {
        c.o.cbr_match_max   = true;
        c.o.cbr_target_kbps = 0;
        return set_mode<CliMode::Cbr>(c);
    }
    c.o.cbr_match_max = false;
    // validate the value BEFORE switching mode.
    const auto parsed = parse_bitrate_arg(c.value);
    if (!parsed.has_value()) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidCbrBitrate, c.value);
        return false;
    }
    c.o.cbr_target_kbps = *parsed;
    if (!set_mode<CliMode::Cbr>(c)) return false;
    return true;
}

bool val_abr(ParseCtx& c)
{
    const auto parsed = parse_bitrate_arg(c.value);
    if (!parsed.has_value()) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidAbrBitrate, c.value);
        return false;
    }
    c.o.cbr_target_kbps = *parsed;
    if (!set_mode<CliMode::Abr>(c)) return false;
    return true;
}

bool val_seek_toc(ParseCtx& c)
{
    double frac = 0.0;
    if (!parse_double_strict(c.value, frac)
        || !std::isfinite(frac) || frac < 0.0 || frac > 1.0)
    {
        c.result.error = i18n::trf(i18n::Str::ErrSeekTocFraction, c.value);
        return false;
    }
    c.o.seek_fraction = frac;
    if (!set_mode<CliMode::SeekToc>(c)) return false;
    return true;
}

bool val_max_candidates(ParseCtx& c)
{
    u32 n = 0;
    if (!parse_uint_strict(c.value, n) || n > 32u) {
        c.result.error =
            i18n::trf(i18n::Str::ErrInvalidMaxCandidates, c.value);
        return false;
    }
    c.o.huffman_max_candidates = n;
    return true;
}
bool val_padding_granularity(ParseCtx& c)
{
    if (c.value == "slot")  { c.o.padding_granularity = 0; return true; }
    if (c.value == "byte")  { c.o.padding_granularity = 1; return true; }
    if (c.value == "2byte") { c.o.padding_granularity = 2; return true; }
    c.result.error =
        i18n::trf(i18n::Str::ErrInvalidPaddingGranularity, c.value);
    return false;
}
bool val_encoder_name(ParseCtx& c)
{
    if (c.value.empty() || c.value.size() > 9u) {
        c.result.error =
            i18n::trf(i18n::Str::ErrInvalidEncoderName, c.value);
        return false;
    }
    for (unsigned char ch : c.value) {
        if (ch < 0x20u || ch > 0x7Eu) {
            c.result.error =
                i18n::trf(i18n::Str::ErrInvalidEncoderName, c.value);
            return false;
        }
    }
    c.o.encoder_name = std::string{c.value};
    return true;
}
bool val_cbr_margin(ParseCtx& c)
{
    u32 n = 0;
    if (!parse_uint_strict(c.value, n) || n > 64u) {
        c.result.error = i18n::trf(i18n::Str::ErrInvalidCbrMargin, c.value);
        return false;
    }
    c.o.cbr_safety_margin = n;
    return true;
}
// ---------------------------------------------------------------------------
//  The option table
//  ---------------------------------------------------------------------------
//  name | aliases (up to 2) | takes value | accepts "--name=value" | setter
// ---------------------------------------------------------------------------
struct OptionRule {
    std::string_view name;
    std::string_view alias[2];
    bool             takes_value;
    bool             accepts_equals;
    Setter           apply;
};

constexpr OptionRule kOptionRules[] = {
    // ---- exclusive modes -------------------------------------------------
    {"--optimize",     {"", ""},                 false, false, &set_mode<CliMode::Optimize>},
    {"--vbr",          {"", ""},                 false, false, &set_mode<CliMode::Vbr>},
    {"--recompress",   {"", ""},                 false, false, &set_mode<CliMode::Recompress>},
    {"--analyze",      {"", ""},                 false, false, &set_mode<CliMode::Analyze>},
    {"--estimate",     {"-t", "--test"},         false, false, &set_mode_repeat<CliMode::Estimate>},
    {"--layout-only",  {"", ""},                 false, false, &set_mode<CliMode::LayoutOnly>},
    {"--smallest-cbr", {"--ib", ""},             false, false, &set_mode<CliMode::SmallestCbr>},
    {"--verify-xing",  {"", ""},                 false, false, &set_mode<CliMode::VerifyXing>},
    {"--self-test",    {"", ""},                 false, false, &set_mode<CliMode::SelfTest>},
    {"--validate",     {"", ""},                 false, false, &set_mode<CliMode::Validate>},

    // ---- mode + value ----------------------------------------------------
    {"--cbr",          {"", ""},                 true,  true,  &val_cbr},
    {"--abr",          {"", ""},                 true,  false, &val_abr},
    {"--seek-toc",     {"", ""},                 true,  false, &val_seek_toc},

    // ---- plain values ----------------------------------------------------
    {"--output",       {"-o", ""},               true,  false, &val_output},
    {"--min-bitrate",  {"-b", ""},               true,  false, &val_min_bitrate},
    {"--jobs",         {"--threads", ""},        true,  false, &val_jobs},
    {"--depth",        {"--self-test-depth", ""}, true, false, &val_depth},
    {"--seed",         {"", ""},                 true,  false, &val_seed},
    {"--fuzz-lite",    {"", ""},                 true,  false, &val_fuzz_lite},
    {"--max-frames",   {"", ""},                 true,  false, &val_max_frames},
    {"--chunk-frames", {"", ""},                 true,  false, &val_chunk_frames},
    {"--fill-reservoir-max-raise", {"", ""},     true,  false, &val_fill_max_raise},
    {"--max-candidates", {"", ""},               true,  false, &val_max_candidates},
    {"--padding-granularity", {"", ""},          true,  false, &val_padding_granularity},
    {"--minimize-reservoir", {"-z", ""},         false, false, &set_bool<&CliOptions::minimize_reservoir, true>},
    {"--vbr-keep-bitrate", {"", ""},             false, false, &set_bool<&CliOptions::vbr_keep_bitrate, true>},
    {"--encoder-name", {"", ""},                true,  true,  &val_encoder_name},
    {"--cbr-margin", {"", ""},                  true,  false, &val_cbr_margin},
    {"--lame-identity", {"", ""},               false, false, &set_bool<&CliOptions::lame_identity, true>},

    // ---- values that also accept "--name=value" --------------------------
    {"--vbr-header",   {"", ""},                 true,  true,  &val_vbr_header},
    {"--lang",         {"-L", ""},               true,  true,  &val_lang},

    // ---- boolean / numeric flags ----------------------------------------
    {"--help",         {"-h", ""},               false, false, &set_bool<&CliOptions::show_help, true>},
    {"--version",      {"", ""},                 false, false, &set_bool<&CliOptions::show_version, true>},
    {"--dry-run",      {"", ""},                 false, false, &set_bool<&CliOptions::dry_run, true>},
    {"--force",        {"-f", ""},               false, false, &set_bool<&CliOptions::force_overwrite, true>},
    {"--no-crc",       {"", ""},                 false, false, &set_bool<&CliOptions::recompute_crc, false>},
    {"--skip-existing", {"", ""},                false, false, &set_bool<&CliOptions::skip_existing, true>},
    {"--delete-input", {"", ""},                 false, false, &set_bool<&CliOptions::delete_input_on_success, true>},
    {"--recursive",    {"", ""},                 false, false, &set_bool<&CliOptions::recursive, true>},
    {"--no-recursive", {"", ""},                 false, false, &set_bool<&CliOptions::recursive, false>},
    {"--follow-symlinks", {"", ""},              false, false, &set_bool<&CliOptions::follow_symlinks, true>},
    {"--include-hidden", {"", ""},               false, false, &set_bool<&CliOptions::include_hidden, true>},
    {"--quiet",        {"-q", ""},               false, false, &set_int<&CliOptions::verbosity, -1>},
    {"--verbose",      {"-v", ""},               false, false, &set_verbose},
    {"-vv",            {"", ""},                 false, false, &set_int<&CliOptions::verbosity, 2>},
    {"--serial",       {"", ""},                 false, false, &set_u32<&CliOptions::jobs, 1>},
    {"--no-id3",       {"", ""},                 false, false, &set_bool<&CliOptions::preserve_id3, false>},
    {"--no-xing",      {"", ""},                 false, false, &set_bool<&CliOptions::write_xing, false>},
    {"--verify",       {"", ""},                 false, false, &set_bool<&CliOptions::verify_round_trip, true>},
    {"--preserve-vbri-body", {"", ""},           false, false, &set_bool<&CliOptions::preserve_vbri_body, true>},
    {"--streamable",   {"", ""},                 false, false, &set_bool<&CliOptions::streamable, true>},
    {"--no-shrink",    {"", ""},                 false, false, &set_bool<&CliOptions::shrink_frames, false>},
    {"--shrink",       {"", ""},                 false, false, &set_bool<&CliOptions::shrink_frames, true>},
    {"--no-padding",   {"", ""},                 false, false, &set_bool<&CliOptions::no_padding, true>},
    {"--verify-crc",   {"", ""},                 false, false, &set_bool<&CliOptions::verify_crc, true>},
    {"--uniform-padding", {"", ""},              false, false, &set_bool<&CliOptions::uniform_padding, true>},
    {"--tolerate-bad-frames", {"--skip-bad-frames", ""}, false, false, &set_bool<&CliOptions::tolerate_bad_frames, true>},
    {"--debug-parse",  {"", ""},                 false, false, &set_bool<&CliOptions::debug_parse, true>},
    {"--repair",       {"", ""},                 false, false, &set_repair},
    {"--push-backward", {"-r", ""},              false, false, &set_bool<&CliOptions::push_backward, true>},
    {"--push-forward", {"-R", ""},               false, false, &set_bool<&CliOptions::push_forward, true>},
    {"--fill-reservoir", {"", ""},               false, false, &set_bool<&CliOptions::fill_reservoir, true>},
    {"--no-fill-reservoir", {"", ""},            false, false, &set_bool<&CliOptions::fill_reservoir, false>},
};

constexpr std::size_t kRuleCount =
    sizeof(kOptionRules) / sizeof(kOptionRules[0]);

// ---- compile-time DSL guards ---------------------------------------------
[[nodiscard]] constexpr bool rules_are_consistent() noexcept
{
    for (const auto& r : kOptionRules) {
        if (r.name.empty() || !r.name.starts_with("-")) return false;
        if (r.apply == nullptr) return false;
        if (r.accepts_equals && !r.takes_value) return false;
        for (const auto a : r.alias) {
            if (!a.empty() && !a.starts_with("-")) return false;
        }
    }
    return true;
}

[[nodiscard]] constexpr bool rules_are_unique() noexcept
{
    for (std::size_t i = 0; i < kRuleCount; ++i) {
        for (std::size_t j = i + 1; j < kRuleCount; ++j) {
            const auto& a = kOptionRules[i];
            const auto& b = kOptionRules[j];
            if (a.name == b.name) return false;
            for (const auto al : a.alias) {
                if (al.empty()) continue;
                if (al == b.name) return false;
                for (const auto bl : b.alias) {
                    if (!bl.empty() && al == bl) return false;
                }
            }
            for (const auto bl : b.alias) {
                if (!bl.empty() && bl == a.name) return false;
            }
        }
    }
    return true;
}

static_assert(kRuleCount > 0, "option table must not be empty");
static_assert(rules_are_consistent(),
              "malformed option row: bad name, null setter, or equals without value");
static_assert(rules_are_unique(),
              "duplicate option name or alias in kOptionRules");

[[nodiscard]] bool
matches(const OptionRule& r, std::string_view token) noexcept
{
    if (token == r.name) return true;
    for (const auto a : r.alias) {
        if (!a.empty() && token == a) return true;
    }
    return false;
}

[[nodiscard]] bool
equals_form(const OptionRule& r, std::string_view token) noexcept
{
    return r.accepts_equals
        && token.size() > r.name.size()
        && token.compare(0, r.name.size(), r.name) == 0
        && token[r.name.size()] == '=';
}

}  // namespace

// ============================================================================
//  Entry point — the dispatch loop is option-count independent
// ============================================================================
ParseArgsResult
parse_args(int argc, char** argv)
{
    ParseArgsResult result;
    CliOptions& o = result.options;
    bool mode_set  = false;
    bool saw_input = false;
    bool positional_only = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view token{argv[i]};
        if (!positional_only && token == "--") {
            positional_only = true;
            continue;
        }

        const OptionRule* rule = nullptr;
        std::string_view  inline_value;
        bool              has_inline = false;

        if (!positional_only) for (const auto& r : kOptionRules) {
            if (matches(r, token)) { rule = &r; break; }
            if (equals_form(r, token)) {
                rule         = &r;
                has_inline   = true;
                inline_value = token.substr(r.name.size() + 1);
                break;
            }
        }

        // ---- not an option: positional input -----------------------------
        if (rule == nullptr || positional_only) {
            if (!positional_only && !token.empty() && token[0] == '-') {
                result.error = fmt_unknown_option(token);
                return result;
            }
            if (saw_input) {
                result.error = i18n::trf(i18n::Str::ErrUnexpectedArg, token);
                return result;
            }
            o.input_path = fs::path{std::string{token}};
            saw_input = true;
            continue;
        }

        ParseCtx ctx{o, result, mode_set, rule->name, std::string_view{}};

        // ---- acquire the value -------------------------------------------
        if (rule->takes_value) {
            if (has_inline) {
                ctx.value = inline_value;
            } else {
                if (i + 1 >= argc) {
                    result.error = fmt_missing_value(rule->name);
                    return result;
                }
                ctx.value = std::string_view{argv[++i]};
            }
            // "--lang=" / "--vbr-header=" (and an empty following token)
            // are rejected identically in both spellings.
            if (rule->accepts_equals && ctx.value.empty()) {
                result.error = fmt_missing_value(rule->name);
                return result;
            }
        }

        if (!rule->apply(ctx)) return result;
    }

    // ---- post-processing -------------------------------------------------
    if (o.dry_run && !mode_set) {
        o.mode   = CliMode::Estimate;
        mode_set = true;
    }
    if (o.show_help || o.show_version) {
        result.ok = true;
        return result;
    }
    if (o.push_backward && o.push_forward) {
        result.error = std::string{i18n::tr(i18n::Str::ErrExclusivePush)};
        return result;
    }
    if (!saw_input && o.mode != CliMode::SelfTest) {
        result.error = std::string{i18n::tr(i18n::Str::ErrMissingInput)};
        return result;
    }
    result.ok = true;
    return result;
}

}  // namespace mp3packer::cli::args