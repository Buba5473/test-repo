// ============================================================================
//  mp3packercpp — CLI argument parsing (public interface)
//  ---------------------------------------------------------------------------
//  Extracted from main.cpp's anonymous namespace so that parse_args() is
//  unit-testable and reusable by alternative frontends.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CLI_ARGS_HPP
#define MP3PACKER_CLI_ARGS_HPP

#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "cli/i18n.hpp"
#include "core/types.hpp"

namespace mp3packer::cli::args {

using u8  = mp3packer::u8;
using u32 = mp3packer::u32;

/// Default corpus seed. ONE value shared by CliOptions and the
/// --dry-run mode inference in args.cpp.
inline constexpr std::uint64_t kDefaultSelfTestSeed = 42;

// ============================================================================
//  CLI mode
// ============================================================================

enum class CliMode : u8 {
    Optimize = 0,
    Cbr,
    Vbr,
    Abr,          // convert to ABR at the target average
    Recompress,
    Analyze,
    Estimate,
    LayoutOnly,
    SmallestCbr,
    SeekToc,
    Validate,
    VerifyXing,
    SelfTest,      ///< Built-in regression checks (--self-test).
};

// ============================================================================
//  Parsed CLI options
// ============================================================================

struct CliOptions {
    CliMode mode{CliMode::Optimize};

    std::filesystem::path input_path;
    std::optional<std::filesystem::path> output_path;
    bool force_overwrite{false};
    bool skip_existing{false};
    bool delete_input_on_success{false};

    u32 cbr_target_kbps{0};

    std::optional<u32> min_bitrate_kbps;
    bool push_backward{false};
    bool push_forward{false};

    // If true and --push-forward is set, run the fill-reservoir
    // transform: raise bitrate_idx on earlier frames so the
    // silent->complex transitions become feasible. Off by default —
    // the -R path stays "smallest possible file".
    bool fill_reservoir{false};

    // How many bitrate steps (1 = +1 index, e.g. 128->160) a single
    // donor frame may be raised by --fill-reservoir. Ceiling is
    // computed from the original index, not the current one.
    // 0 disables raising. Default 2. CLI: --fill-reservoir-max-raise.
    u8 fill_reservoir_max_raise{2};

    bool recursive{true};
    bool follow_symlinks{false};
    bool include_hidden{false};
    u32  jobs{0};

    u32  chunk_frames{0};

    // Choice of VBR metadata header for VBR/ABR output:
    //   "xing" (default) — LAME convention, most compatible.
    //   "vbri"            — Fraunhofer convention, no LAME tag.
    //   "none"            — do not write any VBR header.
    std::string vbr_header{"xing"};

    bool preserve_id3{true};
    bool write_xing{true};
    bool recompute_crc{true};

    // If true, tolerate individual bad frames (skip them
    // instead of aborting the whole file). Maps to
    // ParseConfig::tolerate_bad_frames.
    bool tolerate_bad_frames{false};

    // If true, the parser emits internal diagnostics to
    // stderr. Also settable via MP3PACKER_DEBUG_PARSE env var.
    // If true, --repair skips corrupted frames (implies
    // tolerate_bad_frames) AND re-derives under-reported
    // part2_3_length fields losslessly. Used with --optimize.
    bool repair{false};
    bool debug_parse{false};

    int verbosity{0};

    i18n::Lang lang{i18n::Lang::Auto};

    bool verify_round_trip{false};

    // If true and the source carried a VBRI header, re-emit the raw
    // VBRI body (patching only byte_count / frame_count) instead of
    // rebuilding. WARNING: TOC becomes stale if the output size
    // differs significantly from the input.
    bool preserve_vbri_body{false};
    // Force main_data_begin = 0 (self-synchronising output).
    bool streamable{false};
    // Lower each frame's bitrate index to the smallest value that
    // still holds its payload (the size reduction of --optimize).
    bool shrink_frames{true};
    // Clear the padding bit on every frame.
    bool no_padding{false};
    // Verify each frame CRC-16 while parsing.
    bool verify_crc{false};
    // One padding decision for the whole stream.
    bool uniform_padding{false};
    double seek_fraction{0.5};

    // --max-frames: cap frames processed per file (0 = unlimited).
    std::size_t max_frames{0};
    // --dry-run modifier: run the selected mode without writing output.
    bool dry_run{false};
    bool show_help{false};
    bool show_version{false};
    bool self_test_requested{false};

    // ---- Self-test (--self-test) --------------------------------
    /// 0 = quick, 1 = full. Set by --depth / --self-test-depth.
    std::uint8_t self_test_depth{0};
    /// Deterministic corpus seed (--seed).
    std::uint64_t self_test_seed{kDefaultSelfTestSeed};
    /// Garbage-input iterations (--fuzz-lite); 0 = disabled.
    std::size_t self_test_fuzz_iters{0};
    // ---- Library configuration knobs ------------------------------
    /// Cap on candidate Huffman tables per region (0 = exhaustive).
    u32 huffman_max_candidates{0};
    /// 0 = preserve source padding, 1 = byte-aligned, 2 = two-byte-aligned.
    u8 padding_granularity{0};
    /// Drain the reservoir after every frame (original mp3packer -z).
    bool minimize_reservoir{false};
    /// --vbr: keep source bitrate indices instead of lowering them.
    bool vbr_keep_bitrate{false};
    /// --cbr max: match the source's maximum bitrate.
    bool cbr_match_max{false};
    /// LAME-tag encoder identifier (<= 9 chars). Empty = library default.
    std::string encoder_name;
    /// Synthesize a "LAME<maj>.<min>" identifier instead of encoder_name.
    bool lame_identity{false};
    /// Head-room added to max_payload when AUTO-selecting a CBR target.
    u32 cbr_safety_margin{4};
};

// ============================================================================
//  Parse result
// ============================================================================

struct ParseArgsResult {
    bool        ok{false};
    CliOptions  options;
    std::string error;
};

// ============================================================================
//  Entry point
// ============================================================================

[[nodiscard]] ParseArgsResult
parse_args(int argc, char** argv);

}  // namespace mp3packer::cli::args

#endif  // MP3PACKER_CLI_ARGS_HPP