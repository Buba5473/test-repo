// Flake++ — presets.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/presets.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/partition.hpp"

#include <cstring>
#include <optional>
#include <sstream>

namespace flakepp::presets {

namespace {

struct LosslessEntry {
    const char* name;
    int   c_lvl;
    int   order;
    int   cand;
    bool  patience;
    bool  exhaustive;
    int   dds_iters;          // 0 = DDS off
    bool  windows;
    bool  variable_block;
    int   lookahead;
    bool  parcor;
    bool  stochastic;
    double ridge;
    int   part_effort;
    bool  part_dp;
    const char* desc_en;
    const char* desc_ru;
};

constexpr LosslessEntry kLossless[] = {
    { "ultrafast", 0, 1, 1, false, false, 0, false, false, 0,
      false, false, 0.0, 0, false,
      "Fixed predictors only, no LPC search. Fastest possible.",
      "Только фиксированные предикторы, без LPC. Максимально быстро." },
    { "superfast", 1, 4, 2, false, false, 0, false, false, 0,
      false, false, 0.0, 1, false,
      "Minimal LPC search. ~2x faster than fast.",
      "Минимальный LPC-поиск. ~2x быстрее fast." },
    { "fast", 2, 4, 4, false, false, 0, false, false, 0,
      false, false, 0.0, 2, false,
      "Small LPC search. Good speed/ratio tradeoff.",
      "Небольшой LPC-поиск. Хороший баланс." },
    { "quick", 3, 6, 4, false, false, 0, false, false, 0,
      false, false, 0.0, 3, false,
      "Slightly larger LPC. Still fast.",
      "Чуть больший LPC. Всё ещё быстрый." },
    { "normal", 5, 8, 4, false, false, 0, false, false, 0,
      false, false, 0.0, 5, true,
      "Balanced. Roughly flac -5.",
      "Сбалансированный. Аналог flac -5." },
    { "high", 8, 12, 8, true, false, 0, false, false, 0,
      false, false, 0.0, 8, true,
      "Thorough LPC. Roughly flac -8.",
      "Тщательный LPC. Аналог flac -8." },
    { "veryhigh", 10, 16, 16, true, false, 30, false, false, 0,
      false, false, 0.0, 10, true,
      "high + DDS search + extended LPC order.",
      "high + DDS-поиск + расширенный порядок LPC." },
    { "best", 12, 16, 32, true, true, 60, false, false, 0,
      false, false, 1e-9, 12, true,
      "Exhaustive LPC + DDS + ridge. Best FLAC-compatible compression.",
      "Exhaustive LPC + DDS + ridge. Лучшее FLAC-совместимое сжатие." },
    { "insane", 12, 16, 32, true, true, 120, true, true, 2,
      false, false, 1e-9, 12, true,
      "best + LPC windows + variable blocks.",
      "best + LPC-окна + переменные блоки." },
    { "paranoid", 12, 16, 32, true, true, 240, true, true, 4,
true, false, 1e-6, 12, true,
"Everything: windows, VBS, PARCOR. Very slow.",
"Всё: окна, VBS, PARCOR. Очень медленно." },
};

struct LossyEntry {
    const char* name;
    int   quality;
    bool  a_weight;
    double a_weight_strength;
    bool  spectral;
    double spectral_strength;
    bool  psycho;
    bool  exhaustive_k;
    bool  gradient;
    bool  parcor_nf;
    double target_ratio;
    const char* desc_en;
    const char* desc_ru;
};

constexpr LossyEntry kLossy[] = {
    { "voice", 0, false, 0.0, false, 0.0, false, false, false, false, 0.50,
      "Aggressive. Speech optimized.",
      "Агрессивный. Для речи." },
    { "speech", 2, true, 0.5, true, 0.3, false, false, false, false, 0.60,
      "Speech with A-weighting + mild spectral.",
      "Речь с A-взвешиванием + мягкой спектральной поправкой." },
    { "music-low", 3, true, 0.5, true, 0.5, false, false, false, false, 0.65,
      "Streaming-friendly music.",
      "Музыка для стриминга." },
    { "music", 5, true, 0.5, true, 0.5, false, false, false, true, 0.75,
      "Balanced lossy music.",
      "Сбалансированный lossy для музыки." },
    { "music-high", 7, true, 0.5, true, 0.5, true, false, false, true, 0.85,
      "High-quality music with SMR cap.",
      "Качественная музыка с SMR-ограничителем." },
    { "transparent", 9, true, 0.5, true, 0.5, true, true, false, true, 0.92,
      "Near-transparent. Includes exact-k validation.",
      "Почти прозрачный. С точной проверкой k." },
    { "near-lossless", 10, true, 0.5, true, 0.5, true, true, true, true, 0.98,
      "Barely lossy. Not bit-exact; verify after.",
      "Едва lossy. Не побитово точно; проверяйте." },
};

} // namespace

namespace {

const char* stereo_mode_name(encode::EncoderConfig::StereoMode m) {
    using SM = encode::EncoderConfig::StereoMode;
    switch (m) {
        case SM::Auto:        return "auto";
        case SM::Independent: return "independent";
        case SM::LeftSide:    return "left-side";
        case SM::RightSide:   return "right-side";
        case SM::MidSide:     return "mid-side";
    }
    return "?";
}

const char* container_name(encode::EncoderConfig::Container c) {
    using C = encode::EncoderConfig::Container;
    switch (c) {
        case C::Native: return "native";
        case C::Ogg:    return "ogg";
    }
    return "?";
}

const char* lossy_mode_name(encode::EncoderConfig::LossyMode m) {
    using LM = encode::EncoderConfig::LossyMode;
    switch (m) {
        case LM::Auto:  return "auto";
        case LM::Fixed: return "fixed";
        case LM::White: return "white";
    }
    return "?";
}

const char* vbs_name(partition::VbsStrategy v) {
    using V = partition::VbsStrategy;
    switch (v) {
        case V::Dp:      return "dp";
        case V::Greedy:  return "greedy";
        case V::Peakset: return "peakset";
        case V::Gasc:    return "gasc";
        case V::Gset:    return "gset";
        case V::Chunk:   return "chunk";
case V::Extreme: return "extreme";
    }
    return "?";
}

const char* window_name(lpc::Window w) {
    using W = lpc::Window;
    switch (w) {
        case W::None:    return "none";
        case W::Tukey50: return "tukey50";
        case W::Hann:    return "hann";
        case W::Sin:     return "sin";
    }
    return "?";
}

const char* rice_name(lpc::SearchConfig::RiceEstimator r) {
    using R = lpc::SearchConfig::RiceEstimator;
    switch (r) {
        case R::Fast:      return "fast";
        case R::Histogram: return "histogram";
        case R::Adaptive:  return "adaptive";
        case R::Skewed:    return "skewed";
        case R::Recursive: return "recursive";
case R::Variance:  return "variance";
    }
    return "?";
}

void emit(std::ostringstream& ss, std::string_view key, bool v) {
    ss << "  " << key << " = " << (v ? "true" : "false") << "\n";
}

template <typename T>
void emit(std::ostringstream& ss, std::string_view key, const T& v) {
    ss << "  " << key << " = " << v << "\n";
}

} // namespace

bool apply_lossless(encode::EncoderConfig& cfg, std::string_view name) {
    for (const auto& p : kLossless) {
        if (name != p.name) continue;
        cfg.compression_level = p.c_lvl;
        cfg.lpc.max_order     = p.order;
        cfg.lpc.max_candidates = p.cand;
        cfg.lpc.patience      = p.patience;
        cfg.lpc.exhaustive    = p.exhaustive;
        cfg.lpc.use_dds       = (p.dds_iters > 0);
        cfg.lpc.dds.max_iterations = p.dds_iters > 0 ? p.dds_iters : 40;
        cfg.lpc.use_windows   = p.windows;
        cfg.use_parcor_quant  = p.parcor;
        cfg.lpc.use_stochastic_coeff_quant = p.stochastic;
        cfg.lpc.ridge         = p.ridge;
        cfg.variable_block    = p.variable_block;
        if (p.variable_block) {
            cfg.partition.vbs_strategy =
                flakepp::partition::VbsStrategy::Gasc;
            cfg.partition.lookahead_blocks = p.lookahead;
        }
        cfg.partition.effort          = p.part_effort;
        cfg.partition.max_candidates  = p.cand;
        cfg.partition.patience        = p.patience;
        cfg.partition.exhaustive      = p.exhaustive;
        cfg.partition.use_dp          = p.part_dp;
        return true;
    }
    return false;
}

bool apply_lossy(encode::EncoderConfig& cfg, std::string_view name) {
    for (const auto& p : kLossy) {
        if (name != p.name) continue;
        cfg.lossy                  = true;
        cfg.lossy_quality          = p.quality;
        cfg.lossy_mode             = encode::EncoderConfig::LossyMode::Auto;
        cfg.lossy_noise_shaping    = true;
        cfg.lossy_a_weighting      = p.a_weight;
        cfg.lossy_a_weight_strength = p.a_weight_strength;
        cfg.lossy_spectral_weighting = p.spectral;
        cfg.lossy_spectral_strength  = p.spectral_strength;
        cfg.lossy_psychoacoustic   = p.psycho;
        cfg.lossy_exhaustive_k     = p.exhaustive_k;
        cfg.lossy_gradient_lsb     = p.gradient;
        cfg.lossy_parcor_noise_floor = p.parcor_nf;
        cfg.lossy_target_ratio     = p.target_ratio;
        return true;
    }
    return false;
}


std::optional<encode::EncoderConfig>
build_lossless(std::string_view name) {
    encode::EncoderConfig cfg;
    if (!apply_lossless(cfg, name)) return std::nullopt;
    return cfg;
}

std::optional<encode::EncoderConfig>
build_lossy(std::string_view name) {
    encode::EncoderConfig cfg;
    if (!apply_lossy(cfg, name)) return std::nullopt;
    return cfg;
}

std::string format_encoder_config(const encode::EncoderConfig& cfg,
                                   bool russian) {
    std::ostringstream ss;
    ss << (russian
        ? "Эффективные параметры энкодера:\n"
        : "Effective encoder config:\n");

    emit(ss, "compression_level",           cfg.compression_level);
    emit(ss, "block_size",                  cfg.block_size);
    emit(ss, "variable_block",              cfg.variable_block);
    emit(ss, "container",                   container_name(cfg.container));
    emit(ss, "stereo_mode",                 stereo_mode_name(cfg.stereo_mode));
    emit(ss, "verify",                      cfg.verify);
    emit(ss, "loose_stereo",                cfg.loose_stereo);
    emit(ss, "joint_stereo_partitions",     cfg.joint_stereo_partitions);
    emit(ss, "use_parcor_quant",            cfg.use_parcor_quant);
    emit(ss, "use_tap_quant",               cfg.use_tap_quant);
    emit(ss, "max_residual_bits",           cfg.max_residual_bits);

    ss << (russian ? "\nLPC:\n" : "\nLPC:\n");
    emit(ss, "lpc.min_order",                    cfg.lpc.min_order);
    emit(ss, "lpc.max_order",                    cfg.lpc.max_order);
    emit(ss, "lpc.max_candidates",               cfg.lpc.max_candidates);
    emit(ss, "lpc.precision_bits",               cfg.lpc.precision_bits);
    emit(ss, "lpc.patience",                     cfg.lpc.patience);
    emit(ss, "lpc.exhaustive",                   cfg.lpc.exhaustive);
    emit(ss, "lpc.use_dds",                      cfg.lpc.use_dds);
    emit(ss, "lpc.dds.max_iterations",
         cfg.lpc.dds.max_iterations);
    emit(ss, "lpc.use_windows",                  cfg.lpc.use_windows);
    emit(ss, "lpc.window",                       window_name(cfg.lpc.window));
    emit(ss, "lpc.ridge",                        cfg.lpc.ridge);
    emit(ss, "lpc.adaptive_order",               cfg.lpc.adaptive_order);
    emit(ss, "lpc.allow_high_lpc_order",         cfg.lpc.allow_high_lpc_order);
    emit(ss, "lpc.use_stochastic_coeff_quant",
         cfg.lpc.use_stochastic_coeff_quant);
    emit(ss, "lpc.use_tap_quant",
         cfg.lpc.use_tap_quant);
    emit(ss, "lpc.rice_estimator",
         rice_name(cfg.lpc.rice_estimator));

    ss << (russian ? "\nПартиционирование:\n" : "\nPartition:\n");
    emit(ss, "partition.effort",                 cfg.partition.effort);
    emit(ss, "partition.use_dp",                 cfg.partition.use_dp);
    emit(ss, "partition.max_candidates",         cfg.partition.max_candidates);
    emit(ss, "partition.patience",               cfg.partition.patience);
    emit(ss, "partition.exhaustive",             cfg.partition.exhaustive);
    emit(ss, "partition.vbs_strategy",
         vbs_name(cfg.partition.vbs_strategy));
    emit(ss, "partition.lookahead_blocks",
         cfg.partition.lookahead_blocks);
    emit(ss, "partition.use_multiscale",
             cfg.partition.use_multiscale);
    emit(ss, "partition.use_haar_changepoints",
             cfg.partition.use_haar_changepoints);
    emit(ss, "partition.use_model_changepoints",
             cfg.partition.use_model_changepoints);
    emit(ss, "partition.dp_prefilter", cfg.partition.dp_prefilter);
    emit(ss, "partition.vbs_cheap_prefilter",
             cfg.partition.vbs_cheap_prefilter);
    emit(ss, "extreme_blocksize_available",
             flakepp::capabilities().extreme_blocksize);

    ss << (russian ? "\nLossy:\n" : "\nLossy:\n");
    emit(ss, "lossy",                            cfg.lossy);
    emit(ss, "lossy_quality",                    cfg.lossy_quality);
    emit(ss, "lossy_mode",                       lossy_mode_name(cfg.lossy_mode));
    emit(ss, "lossy_bits",                       cfg.lossy_bits);
    emit(ss, "lossy_noise_shaping",              cfg.lossy_noise_shaping);
    emit(ss, "lossy_a_weighting",                cfg.lossy_a_weighting);
    emit(ss, "lossy_a_weight_strength",
         cfg.lossy_a_weight_strength);
    emit(ss, "lossy_spectral_weighting",
         cfg.lossy_spectral_weighting);
    emit(ss, "lossy_spectral_strength",
         cfg.lossy_spectral_strength);
    emit(ss, "lossy_psychoacoustic",             cfg.lossy_psychoacoustic);
    emit(ss, "lossy_exhaustive_k",               cfg.lossy_exhaustive_k);
    emit(ss, "lossy_gradient_lsb",               cfg.lossy_gradient_lsb);
    emit(ss, "lossy_parcor_noise_floor",
         cfg.lossy_parcor_noise_floor);
    emit(ss, "lossy_target_ratio",               cfg.lossy_target_ratio);
    emit(ss, "lossy_haar_bands",                 cfg.lossy_haar_bands);

    return ss.str();
}

std::string describe_lossless_full(std::string_view name, bool russian) {
    const auto cfg = build_lossless(name);
    if (!cfg) return {};
    std::ostringstream ss;
    ss << (russian ? "Lossless-пресет: " : "Lossless preset: ")
       << name << "\n\n";
    ss << (russian ? "Описание: " : "Description: ")
       << describe_lossless(name, russian) << "\n\n";
    ss << format_encoder_config(*cfg, russian);
    return ss.str();
}

std::string describe_lossy_full(std::string_view name, bool russian) {
    const auto cfg = build_lossy(name);
    if (!cfg) return {};
    std::ostringstream ss;
    ss << (russian ? "Lossy-пресет: " : "Lossy preset: ")
       << name << "\n\n";
    ss << (russian ? "Описание: " : "Description: ")
       << describe_lossy(name, russian) << "\n\n";
    ss << format_encoder_config(*cfg, russian);
    return ss.str();
}

std::vector<std::string> lossless_names() {
    std::vector<std::string> out;
    out.reserve(sizeof(kLossless) / sizeof(kLossless[0]));
    for (const auto& p : kLossless) out.emplace_back(p.name);
    return out;
}

std::vector<std::string> lossy_names() {
    std::vector<std::string> out;
    out.reserve(sizeof(kLossy) / sizeof(kLossy[0]));
    for (const auto& p : kLossy) out.emplace_back(p.name);
    return out;
}

std::string describe_lossless(std::string_view name, bool russian) {
    for (const auto& p : kLossless) {
        if (name == p.name) return russian ? p.desc_ru : p.desc_en;
    }
    return {};
}

std::string describe_lossy(std::string_view name, bool russian) {
    for (const auto& p : kLossy) {
        if (name == p.name) return russian ? p.desc_ru : p.desc_en;
    }
    return {};
}

} // namespace flakepp::presets