// Flake++ — lpc.hpp
// LPC analysis: autocorrelation, Levinson-Durbin, coefficient quantization,
// candidate search, and residual bit estimation.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "flakepp/core.hpp"

#include <span>
#include <vector>

namespace flakepp::lpc {

// ---------- Параметры поиска ----------
// ---------- LPC windows ----------
// Apodization window for the LPC autocorrelation. None is the
// reference (rectangular, the classical FLAC choice); Tukey50 and
// Hann reduce edge effects that bias LPC coefficients on finite
// blocks; Sin is a sine-tapered window (0 at both edges, 1 in the
// middle; adapted from ALA, aikiriao/ALA, GPLv3+).
//
// Encoder-side only: the decoder never sees which window was used
// (only the quantized coefficients are coded).
enum class Window { None, Tukey50, Hann, Sin };

struct DdsConfig {
    int max_iterations = 40;
    unsigned seed = 0xC0FFEEu;
};

struct SearchConfig {
    int  min_order         = 1;
    int  max_order         = 12;
    int  max_candidates    = 4;
    int  precision_bits    = 15;
    int  bits_per_sample   = 16;
    bool patience          = false;
    bool exhaustive = false;
    // IEEE 1857.2-inspired arcsin PARCOR quantization. Off by default.
    bool use_parcor_quant = false;
    // Permit LPC order up to max_lpc_order_16bit_high on 16-bit input
    // (ignored for >16-bit). Set automatically at effort >= 10.
    bool allow_high_lpc_order = false;
    bool adaptive_order = true;  // VLAK-style adaptive order selection
    int  max_residual_bits = 0;  // 0 = без ограничения
    // DDS search over (order, precision) at high effort.
    bool use_dds           = false;
    DdsConfig dds{};
    // Ridge regularization for Levinson-Durbin (0 = disabled).
    double ridge           = 0.0;
    // Try Tukey50 and Hann windows in addition to the plain signal in
    // the LPC autocorrelation, keeping whichever yields the smallest
    // subframe. Encoder-side: affects compression only.
    bool use_windows = false;
    // Explicit window to try in addition to None. Ignored when
    // use_windows is true (that flag already includes the two
    // classical tapers). Set via --lpc-window.
    Window window = Window::None;
    // Stochastic coefficient quantization (QAT-inspired).
    // Adds ±base_noise/2 LSB jitter before rounding; can slightly
    // improve residual bits on harmonic content. Decoder-side
    // unchanged (reconstructs identically from i32 coefficients).
    bool use_stochastic_coeff_quant = false;
    // Bonk-inspired tap-weighted coefficient quantization.
    // Mutually exclusive with use_parcor_quant; PARCOR wins
    // if both are set.
    bool use_tap_quant = false;
    unsigned stochastic_seed = 0xC0FFEEu;
    double stochastic_base_noise = 0.5;

    // Rice parameter estimator mode. Different modes trade off
    // speed for accuracy:
    //   Fast      — mean-based, O(N), least accurate
    //   Histogram — bit-width binned, O(N + max_param * B)
    //   Adaptive  — stateful running mean, ALAC-inspired,
    //               robust on non-stationary content
    //   Skewed    — Histogram refined by third-moment correction
    //               (default)
    enum class RiceEstimator { Fast, Histogram, Adaptive, Skewed, Recursive };
// Zhao-2007 A1: Variance derives the Rice parameter from the
// Levinson-Durbin error E (sigma2 = E/N) in O(1), skipping both the
// residual computation and the histogram scan during ranking.
enum class RiceEstimator { Fast, Histogram, Adaptive, Skewed, Recursive,
                           Variance };
    RiceEstimator rice_estimator = RiceEstimator::Skewed;
};

// ---------- Результат LPC ----------
struct LpcResult {
    int              order         = 0;
    std::vector<i32> coeffs;
    int              shift         = 0;
    u64              residual_bits = 0;
    int              precision     = 15;  // actual QLP precision
    bool             is_fixed      = false;
    // Autocorrelation the winning LPC candidate was derived from, so a
    // follow-up search (find_best_lpc_dds) can reuse it instead of
    // recomputing. Empty when the winner is not LPC, or when the caller
    // did not ask for it (cfg.use_dds == false).
    std::vector<double> autoc;
};

// ---------- Кандидат ----------
struct LpcCandidate {
    int              order          = 0;
    std::vector<i32> coeffs;
    int              shift          = 0;
    double           error          = 0.0;
    u64              estimated_bits = 0;
    int              precision      = 15;  // actual QLP precision
    u64              rank_cost      = 0;
    bool             is_fixed       = false;
    // Autocorrelation this candidate's coefficients came from (empty for
    // fixed / FIR candidates). Filled only when the caller may reuse it
    // (rank_candidates with cfg.use_dds).
    std::vector<double> autoc;
};

// ---------- Автокорреляция ----------
// autoc[k] = sum_{i=k}^{N-1} samples[i] * samples[i-k], k = 0..max_order.
//
// (Window is declared above, before SearchConfig.)

void autocorrelation(std::span<const i32> samples,
                     std::span<double> autoc,
                     int max_order);

// windowed_autocorrelation applies `kind` and then computes the same
// autocorrelation; Window::None delegates to autocorrelation(). Vectorized
// across lags (each accumulator still sees the same IEEE operations in the
// same order, so it matches a scalar reference bit for bit).
void windowed_autocorrelation(std::span<const i32> samples,
                              std::span<double> autoc,
                              int max_order,
                              Window kind);

// ---------- Левинсон-Дурбин ----------
// Решает уравнения Юла-Уокера. Возвращает остаточную ошибку предсказания.
double levinson_durbin(std::span<const double> autoc,
                       std::span<double> coeffs,
                       int order);

// ---------- Остатки ----------
// residual[i] = samples[i] - (sum_j coeffs[j] * samples[i-j-1]) >> shift.
// Для i < order остаток обнуляется (warmup).
void compute_residual(std::span<const i32> samples,
                      std::span<const i32> coeffs,
                      int shift,
                      std::span<i32> residual);

// ---------- Rice ----------
// Полный перебор соседей вокруг log2(mean(|residual|)).
int find_optimal_rice_param(std::span<const i32> residual);


// ---------- Квантование ----------
// Приводит коэффициенты к фиксированной точке с precision_bits значащими
// битами. Сдвиг возвращается через параметр shift.
// IEEE 1857.2-inspired PARCOR quantization: LPC -> reflection,
// arcsin transform, uniform quantize, reflection -> LPC. Produces
// the same i32 shape as quantize_coeffs(); quantization error is
// distributed more favorably near |k| ~ 1.
void quantize_coeffs_parcor(std::span<const double> coeffs,
                             std::span<i32> out,
                             int precision_bits,
                             int& shift);

// Recommended FLAC block size for the given sample rate. Follows the
// 30 ms frame heuristic from IEEE 1857.2. Returns a power of two
// clamped to [256, 8192].
int block_size_for_rate(int sample_rate);

void quantize_coeffs(std::span<const double> coeffs,
                     std::span<i32> out,
                     int precision_bits,
                     int& shift);

// Stochastic coefficient quantization (QAT-inspired, opt-in).
// Adds uniform jitter in [-base_noise/2, +base_noise/2] to each
// scaled coefficient before rounding. Decoder-side identical:
// the FLAC stream stores i32 coefficients, not the input doubles.
void quantize_coeffs_stochastic(std::span<const double> coeffs,
                                 std::span<i32> out,
                                 int precision_bits,
                                 int& shift,
                                 double base_noise,
                                 unsigned seed);

// Bonk-inspired tap-weight quantization: each coefficient
// is rounded with step proportional to sqrt(i+1), so
// earlier taps (lower reflection indices) get more precision
// and later taps less. The decoder doesn't need to know
// the weight — it is baked into the stored i32 value.
void quantize_coeffs_tap(std::span<const double> coeffs,
                          std::span<i32> out,
                          int precision_bits,
                          int& shift);

// IEEE 1857.2-inspired (adriaromero/lossless-audio-compression,
// LSB_data.m): estimate the prediction noise floor from reflection
// coefficients. Returns the number of LSBs of the *input* signal
// that are masked by prediction noise and can therefore be safely
// zeroed in lossy preprocessing. Sums log2(1/(1-k_j^2)) per stage,
// capped at 8 bits/stage and 30 bits total.
int estimate_parcor_noise_floor(std::span<const double> reflection,
                                 int max_bits = 30);

// Convenience wrapper: converts FLAC Q-shift LPC coefficients to
// reflection coefficients and returns the noise-floor estimate.
int compute_parcor_noise_floor(std::span<const i32> coeffs, int shift);

// ---------- Поиск ----------
// Возвращает список кандидатов, отсортированных по предварительной оценке.
std::vector<LpcCandidate> rank_candidates(std::span<const i32> samples,
                                          const SearchConfig& cfg);

// Выбирает лучший LPC-предиктор для блока.
LpcResult find_best_lpc(std::span<const i32> samples,
                        const SearchConfig& cfg);

// Adaptive QLP coefficient precision as a function of block size
// and stream bits-per-sample. Mirrors libFLAC's heuristic:
// smaller blocks need fewer bits, 24-bit input wants more.
int qlp_precision_for(std::size_t block_size, int bits_per_sample);

// Recommended LPC order for a given effort level, following the
// Monkey's Audio-inspired ladder (Fast / Normal / High /
// Extra High / Insane). The caller is expected to clamp the
// result further by the stream bits-per-sample (see
// flac::max_lpc_order_16bit / max_lpc_order_24bit).
//
//   effort  0..3  ->  4
//   effort  4     ->  8
//   effort  5..6  -> 10   (tuned for flac -5 parity)
//   effort  7..9  -> 12
//   effort 10..12 -> 16
int lpc_order_for_effort(int effort);

// Cap on LPC order and the allow_high_lpc_order flag
// for a given bit depth and effort level. Single
// source of truth for the bit-depth cap shared by
// encode_buffer() and recompress_file(); previously
// each caller had its own copy and they could drift.
struct LpcOrderCap {
    int  max_order  = 12;
    bool allow_high = false;
};

[[nodiscard]] LpcOrderCap lpc_order_cap_for(
        int bits_per_sample,
        int effort) noexcept;

// Fixed-predictor order 0..4, as defined by RFC 9639 §9.2.5.
// Returns the prediction for samples[i] given `order` past samples.
// Shared by encoder (residual computation) and decoder (reconstruction)
// to eliminate the duplicated switch statement.
[[nodiscard]] i64 fixed_predictor(std::span<const i32> samples,
                                   std::size_t i, int order) noexcept;

// Residual range safety (RFC 9639 §9.2.6/§9.2.7). The residual is a
// signed 32-bit Rice-coded value; a predictor whose residual overflows
// i32 would produce a frame no conforming decoder can reconstruct.
// The encoder falls back to verbatim when these return false.
[[nodiscard]] bool residual_fits_i32(std::span<const i32> samples,
                                     std::span<const i32> coeffs,
                                     int shift);
[[nodiscard]] bool fixed_residual_fits_i32(std::span<const i32> samples,
                                           int order);

// Estimate the number of bits needed to encode one channel as an
// LPC subframe. Used by both the encoder and stereo mode selection.
// Thin wrapper over estimate_channel_bits_with_lpc().
// Prefer the _with_lpc overload to avoid a redundant search.
// API-EXTENSION: implemented, not called by the codec/CLI today;
// retained as a stable public extension point (estimate_channel_bits).
u64 estimate_channel_bits(std::span<const i32> channel, int bits,
                          const SearchConfig& cfg);

// Same as estimate_channel_bits(), but also returns the LpcResult
// produced by find_best_lpc() so callers can reuse it instead of
// running a second LPC search on the same signal.
u64 estimate_channel_bits_with_lpc(std::span<const i32> channel, int bits,
                                    const SearchConfig& cfg,
                                    LpcResult* out);

// SAC-inspired: full subframe cost including header, LPC coefficients,
// warmup samples and residual bits. Used by rank_candidates and stereo
// mode selection so that low-order predictors with cheap headers are
// not unfairly penalised against high orders whose residual savings
// do not cover the coefficient/warmup overhead.
u64 lpc_subframe_cost(int order, int precision, int sample_bits,
                       u64 residual_bits);
u64 verbatim_subframe_cost(std::size_t n, int sample_bits);
u64 constant_subframe_cost(int sample_bits);

// DDS-based LPC search (SAC's Dynamically Dimensioned Search adapted
// to the FLAC parameter space). Instead of enumerating every
// (order, precision, shift) combination, DDS explores neighbours of
// the heuristic result with decreasing step size, accepting only
// improvements. Falls back to find_best_lpc() when disabled.
LpcResult find_best_lpc_dds(std::span<const i32> samples,
                             const SearchConfig& cfg,
                             const DdsConfig& dds = {});

} // namespace flakepp::lpc