// Flake++ — cmd_encode.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;

int cmd_encode(const Options& opt) {
    const std::vector<std::string> kInputExts = {
        ".wav", ".aiff", ".aif", ".aifc", ".caf", ".au",
        ".snd", ".w64", ".m4a", ".m4b", ".mp4", ".wv",
        ".ape", ".tta", ".dsf", ".dff", ".shn", ".tak",
        ".bonk", ".wma"};
    if (opt.dry_run) {
        if (opt.recursive && fs::is_directory(opt.input)) {
            if (opt.output.empty()) {
                fail("encode: --recursive requires -o DIR");
            }
            const auto files = collect_files(opt.input, kInputExts, opt);
            for (const auto& f : files) {
                if (!opt.quiet) std::printf(
                    "  would encode %s\n", f.string().c_str());
            }
            if (!opt.quiet) std::printf(
                "  total: %zu file(s)\n", files.size());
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

        const auto wavs = collect_files(opt.input, kInputExts, opt);
        if (!opt.quiet) {
            std::cerr << "Batch mode: " << wavs.size() << " input file(s)\n";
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
    if (opt.lpc_precision >= 0) {
        // lpc-precision-range: RFC 9639 QLP precision is 5..15.
        if (opt.lpc_precision < 5 || opt.lpc_precision > 15) {
            fail("--lpc-precision: expected 5..15");
        }
        cfg.lpc.precision_bits = opt.lpc_precision;
    }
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
    if (opt.profile.empty() || opt.explicit_flags.count("--variable-block"))
            cfg.variable_block = opt.variable_block; // preset-guard:variable_block
    cfg.verify            = opt.verify;
    if (!opt.rice_estimator.empty()) {
        using RE = flakepp::lpc::SearchConfig::RiceEstimator;
        RE mode = RE::Skewed;
        if (opt.rice_estimator == "fast") mode = RE::Fast;
        else if (opt.rice_estimator == "histogram") mode = RE::Histogram;
        else if (opt.rice_estimator == "adaptive") mode = RE::Adaptive;
        else if (opt.rice_estimator == "recursive") mode = RE::Recursive;
else if (opt.rice_estimator == "variance") mode = RE::Variance;
        cfg.lpc.rice_estimator = mode;
    }
    if (opt.stochastic_lpc || opt.profile.empty())
            cfg.lpc.use_stochastic_coeff_quant = opt.stochastic_lpc; // preset-guard:stochastic
    {
        using VS = flakepp::partition::VbsStrategy;
        VS vs = VS::Dp;
        if      (opt.vbs_strategy == "dp")      vs = VS::Dp;
        else if (opt.vbs_strategy == "greedy")  vs = VS::Greedy;
        else if (opt.vbs_strategy == "peakset") vs = VS::Peakset;
        else if (opt.vbs_strategy == "gasc")    vs = VS::Gasc;
        else if (opt.vbs_strategy == "gset")    vs = VS::Gset;
        else if (opt.vbs_strategy == "chunk")   vs = VS::Chunk;
else if (opt.vbs_strategy == "extreme") vs = VS::Extreme;
        else fail("--vbs-strategy: unknown strategy: " +
                  opt.vbs_strategy);
        if (opt.profile.empty() || opt.explicit_flags.count("--vbs-strategy"))
            cfg.partition.vbs_strategy = vs; // preset-guard:vbs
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

    if (opt.profile.empty() || opt.explicit_flags.count("--variable-block"))
            cfg.partition.allow_variable = opt.variable_block; // preset-guard:allow_variable
    cfg.partition.use_multiscale = opt.multiscale;
if (opt.haar_changepoints) cfg.partition.use_haar_changepoints = true;
if (opt.model_changepoints) {
cfg.partition.use_model_changepoints = true;
cfg.partition.use_multiscale = true;
}
cfg.dp_prefilter = opt.dp_prefilter;
cfg.partition.dp_prefilter = opt.dp_prefilter;
cfg.vbs_cheap_prefilter = opt.vbs_cheap_prefilter;
cfg.partition.vbs_cheap_prefilter = opt.vbs_cheap_prefilter;
    if (opt.profile.empty() || opt.explicit_flags.count("--lookahead"))
            cfg.partition.lookahead_blocks = opt.lookahead; // preset-guard:lookahead
    if (!opt.hybrid_correction_path.empty()) {
        cfg.hybrid_correction_path = opt.hybrid_correction_path;
    }
    cfg.hybrid_target_block_bytes =
        static_cast<std::size_t>(std::max(0, opt.hybrid_target_bytes));
    cfg.loose_stereo = opt.loose_stereo;
    if (opt.profile.empty() || opt.explicit_flags.count("--windows"))
            cfg.lpc.use_windows = opt.windows; // preset-guard:windows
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
    if (opt.profile.empty() || opt.explicit_flags.count("--parcor"))
            cfg.use_parcor_quant = opt.parcor_quant; // preset-guard:parcor
    if (opt.profile.empty() || opt.explicit_flags.count("--tap-quant"))
            cfg.use_tap_quant = opt.tap_quant; // preset-guard:tap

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
        lopts.explicit_flags       = opt.explicit_flags;
        try {
            flakepp::encode::apply_lossy_options(cfg, lopts);
        } catch (const flakepp::FlakeError& e) {
            fail(e.what());
        }
    }

        if (opt.haar_bands) {
cfg.lossy = true;
cfg.lossy_banded_lsb = true;
cfg.lossy_haar_bands = true;
}
// v9-extreme-override: belt-and-braces. Even if explicit_flags
// were filtered upstream, an explicit extreme request must win
// over the preset's vbs_strategy / variable_block.
if (opt.vbs_strategy == "extreme") {
cfg.variable_block = true;
cfg.partition.allow_variable = true;
cfg.partition.vbs_strategy =
flakepp::partition::VbsStrategy::Extreme;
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

    // v9-extreme-preflight: partition_extreme() would otherwise throw
// only inside encode_buffer(), i.e. AFTER read_pcm() has loaded
// the whole input. Reject before touching the file.
if (cfg.partition.vbs_strategy ==
        flakepp::partition::VbsStrategy::Extreme &&
    !flakepp::capabilities().extreme_blocksize) {
    fail("--extreme-blocksize: extreme block-size search is "
         "disabled in this build; rebuild with "
         "-DFLAKEPP_ENABLE_EXTREME_BLOCKSIZE=ON");
}
if (opt.stream &&
    cfg.partition.vbs_strategy ==
        flakepp::partition::VbsStrategy::Extreme) {
    std::cerr << "flakepp: --stream ignores --extreme-blocksize "
                 "(fixed block size only)\n";
}
if (!use_stdin) ensure_input_exists(opt.input);
    if (!use_stdout) {
        if (opt.output.empty()) fail("encode: missing output file");
        ensure_output_writable(opt.output, opt.force);
    }

    if (opt.ogg_container && opt.variable_block) {
        std::cerr << "flakepp: --ogg ignores --variable-block\n";
        cfg.variable_block = false;
        cfg.partition.allow_variable = false;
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
} // namespace flakepp::cli
