// Flake++ — cli/options.hpp
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>
namespace flakepp::cli {
struct Options {
    std::string command;
    bool version_only = false;
    bool self_test = false;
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
    // FUTURE-API: retained for introspection; the document is loaded
    // during the --config pre-scan and not read afterwards.
std::string config_path;
    std::vector<std::string> exclude_patterns;
    bool no_lock = false;
    bool no_quota_check = false;
    bool enable_journal = false;

    // ===== GROUP: lossy =====
    bool        lossy = false;
    // FUTURE-API: legacy field; the CLI uses lossy_quality_override.
int         lossy_quality = 5;
    std::string lossy_mode = "auto";
    int         lossy_bits = 2;
    bool        no_noise_shaping = false;
    bool parcor_quant = false;
    bool tap_quant = false;
    bool lossy_fast = false;
    std::string hybrid_correction_path;
    int hybrid_target_bytes = 0;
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
bool haar_changepoints = false;
bool haar_bands = false;
bool model_changepoints = false;
int  dp_prefilter = 0;
bool vbs_cheap_prefilter = false;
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
bool recompress_library = false; // --recompress (opt-in)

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
    // FUTURE-API: legacy flag; split derives the policy from cue_style.
bool prepend_pregap = false;
    std::string cue_style = "auto";    // auto|appended|prepended|left-out
    std::string htoa_policy;             // keep|discard|auto (empty = default)
    int htoa_threshold_ms = 5000;        // 5 s

    // ===== GROUP: simd =====
    // FUTURE-API: level applied by the --simd pre-scan; kept for compatibility.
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
int max_decode_mem = 0; // --max-decode-mem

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
[[nodiscard]] std::optional<Options> parse_args(int argc, char** argv);
void validate_options_for_command(const Options& opt);
[[nodiscard]] bool path_excluded(const Options& opt,
                                 const std::filesystem::path& p);
void ensure_input_exists(const std::string& path);
void ensure_output_writable(const std::string& path, bool force);
void ensure_effort(int effort);
[[noreturn]] void fail(std::string_view msg);
} // namespace flakepp::cli
