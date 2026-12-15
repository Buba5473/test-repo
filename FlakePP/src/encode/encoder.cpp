// Flake++ — encoder.cpp
// Кодирование WAV → FLAC.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/encode.hpp"
#include "flakepp/abr.hpp"
#include "flakepp/presets.hpp"
#include "flakepp/core.hpp"
#include "flakepp/detmath.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/partition.hpp"
#include "flakepp/stereo.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/seektable.hpp"
#include "flakepp/metadata/wave_metadata.hpp"
#include <ostream>
#include "flakepp/ogg.hpp"
#include "flakepp/lossy.hpp"
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/lossy/hybrid_adaptive.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/rice_cost.hpp"
#include "flakepp/io.hpp"
#include "flakepp/aiff.hpp"
#include "flakepp/caf.hpp"
#include "flakepp/pcm_stream.hpp"
#include "flakepp/pcm_header.hpp"
#include "flakepp/pcm_common.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include <cstring>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <fstream>
#include <memory>
#include <limits>
#include <tuple>
#include <vector>

namespace flakepp::encode {

namespace {

// --- Коды блоков FLAC ---
constexpr int kBlockSizeCode_192   = 1;
constexpr int kBlockSizeCode_576   = 2;
constexpr int kBlockSizeCode_256   = 8;
constexpr int kBlockSizeCode_8bit  = 6;
constexpr int kBlockSizeCode_16bit = 7;

constexpr int kSampleRateCode_44k1 = 9;
constexpr int kSampleRateCode_48k  = 10;
constexpr int kSampleRateCode_96k  = 11;
constexpr int kSampleRateCode_8bit = 12;
constexpr int kSampleRateCode_16bit = 13;
constexpr int kSampleRateCode_16hz10 = 14;  // 16-bit field, tens of Hz

constexpr int kChannelAssignmentIndependent = 0;

constexpr int kSampleSize_8  = 1;
constexpr int kSampleSize_12 = 2;
constexpr int kSampleSize_16 = 4;
constexpr int kSampleSize_20 = 5;
constexpr int kSampleSize_24 = 6;

constexpr int kSubframeConstant = 0b000000;
constexpr int kSubframeVerbatim = 0b000001;

// ---------------------------------------------------------------------------
// Заголовок кадра
// ---------------------------------------------------------------------------

int block_size_code(int bs, bool& need_8, bool& need_16) {
    need_8 = need_16 = false;
    if (bs == 192)   return kBlockSizeCode_192;
    if (bs == 576)   return kBlockSizeCode_576;
    if (bs == 1152)  return 3;
    if (bs == 2304)  return 4;
    if (bs == 4608)  return 5;
    if (bs == 256)   return kBlockSizeCode_256;
    if (bs == 512)   return 9;
    if (bs == 1024)  return 10;
    if (bs == 2048)  return 11;
    if (bs == 4096)  return 12;
    if (bs == 8192)  return 13;
    if (bs == 16384) return 14;
    if (bs == 32768) return 15;

    if (bs <= 256) { need_8 = true; return kBlockSizeCode_8bit; }
    need_16 = true;
    return kBlockSizeCode_16bit;
}

int sample_rate_code(int sr, bool& need_8khz, bool& need_16hz,
                     bool& need_16hz10) {
    need_8khz = need_16hz = need_16hz10 = false;
    // sr-zero-guard: rate 0 is invalid in STREAMINFO and in the
    // frame header (code 12 with a zero kHz field).
    if (sr <= 0) {
        throw FormatError("encoder: sample rate must be positive");
    }
    switch (sr) {
        case 88200:  return 1;
        case 176400: return 2;
        case 192000: return 3;
        case 8000:   return 4;
        case 16000:  return 5;
        case 22050:  return 6;
        case 24000:  return 7;
        case 32000:  return 8;
        case 44100:  return kSampleRateCode_44k1;
        case 48000:  return kSampleRateCode_48k;
        case 96000:  return kSampleRateCode_96k;
        default: break;
    }
    if (sr % 1000 == 0 && (sr / 1000) <= 255) {
        need_8khz = true;
        return kSampleRateCode_8bit;
    }
    if (sr <= 0xFFFF) {
        need_16hz = true;
        return kSampleRateCode_16bit;
    }
    if (sr % 10 == 0 && (sr / 10) <= 0xFFFF) {
        need_16hz10 = true;
        return kSampleRateCode_16hz10;
    }
    throw FormatError("encoder: sample rate " + std::to_string(sr) +
                      " is not representable in a FLAC frame header");
}

int sample_size_code(int bits) {
    switch (bits) {
        case 8:  return kSampleSize_8;
        case 12: return kSampleSize_12;
        case 16: return kSampleSize_16;
        case 20: return kSampleSize_20;
        case 24: return kSampleSize_24;
        // RFC 9639 §9.1.4: code 0 means "read bps from STREAMINFO".
        // Used for 32-bit input, which has no dedicated 3-bit code.
        case 32: return 0;
        default: throw FormatError("encoder: unsupported bits_per_sample");
    }
}

void write_utf8_number(BitWriter& bw, u64 value) {
    if (value < 0x80ull) {
        bw.write_bits(static_cast<u32>(value), 8);
    } else if (value < 0x800ull) {
        bw.write_bits(0xC0u | static_cast<u32>(value >> 6), 8);
        bw.write_bits(0x80u | static_cast<u32>(value & 0x3Fu), 8);
    } else if (value < 0x10000ull) {
        bw.write_bits(0xE0u | static_cast<u32>(value >> 12), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 6) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>(value & 0x3Fu), 8);
    } else if (value < 0x200000ull) {
        bw.write_bits(0xF0u | static_cast<u32>(value >> 18), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 12) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 6) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>(value & 0x3Fu), 8);
    } else if (value < 0x4000000ull) {
        bw.write_bits(0xF8u | static_cast<u32>(value >> 24), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 18) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 12) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 6) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>(value & 0x3Fu), 8);
    } else if (value < 0x80000000ull) {
        bw.write_bits(0xFCu | static_cast<u32>(value >> 30), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 24) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 18) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 12) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 6) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>(value & 0x3Fu), 8);
    } else if (value < 0x1000000000ull) {
        // utf8-36bit: RFC 9639 extends the UTF-8-like coding to 7 bytes so
        // a 36-bit sample number (variable-block streams) is representable.
        bw.write_bits(0xFEu, 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 30) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 24) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 18) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 12) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>((value >> 6) & 0x3Fu), 8);
        bw.write_bits(0x80u | static_cast<u32>(value & 0x3Fu), 8);
    } else {
        throw FormatError("encoder: coded number exceeds 36 bits");
    }
}

// ---------------------------------------------------------------------------
// Subframe encoders
// ---------------------------------------------------------------------------

void write_wasted_flag(BitWriter& bw, int wasted) {
    if (wasted <= 0) {
        bw.write_bits(0u, 1);
        return;
    }
    bw.write_bits(1u, 1);
    if (wasted > 1) {
        bw.write_bits(0u, static_cast<u32>(wasted - 1));
    }
    bw.write_bits(1u, 1);
}

// Single source of truth for the LPC subframe header and
// coefficient block. Called by write_subframe_lpc() (independent
// channels) and write_stereo_lpc_pair() (joint partitions).
void write_lpc_header_fields(BitWriter& bw,
                              const lpc::LpcResult& r,
                              int eff_bits,
                              int wasted,
                              std::span<const i32> samples,
                              int precision_cap) {
    bw.write_bits(0u, 1);
    bw.write_bits(0b100000 | (r.order - 1), 6);
    write_wasted_flag(bw, wasted);
    // qlp-precision-guard: coefficients were quantised at r.precision.
    // Writing them at another width truncates them and desynchronises
    // the predictor from the coded residual (RFC 9639 §9.2.6).
    const int real_precision = r.precision;
    if (real_precision < 5 || real_precision > 15 ||
        real_precision > precision_cap) {
        throw FlakeError(
            "write_lpc_header_fields: QLP precision mismatch",
            ErrorCode::Internal);
    }
    for (int i = 0; i < r.order; ++i) {
        bw.write_signed(samples[static_cast<std::size_t>(i)], eff_bits);
    }
    bw.write_bits(static_cast<u32>(real_precision - 1), 4);
    bw.write_bits(static_cast<u32>(r.shift), 5);
    for (i32 c : r.coeffs) {
        bw.write_signed(c, real_precision);
    }
}

void write_subframe_constant(BitWriter& bw, i32 value, int bits,
                              int wasted) {
    const int eff_bits = bits - wasted;
    if (eff_bits <= 0) throw FormatError("encoder: wasted >= bps");
    bw.write_bits(0u, 1);
    bw.write_bits(kSubframeConstant, 6);
    write_wasted_flag(bw, wasted);
    bw.write_signed(value, eff_bits);
}

// Write the residual partition table and Rice-coded chunks.
// Single source of truth for the Rice partition layout.
void write_residual_with_partition(BitWriter& bw,
                                    std::span<const i32> residual,
                                    int block_size,
                                    int order,
                                    int partition_order,
                                    std::span<const int> ks) {
    bw.write_bits(0u, 2);
    bw.write_bits(static_cast<u32>(partition_order), 4);
    const std::size_t parts = std::size_t{1} << partition_order;
    const std::size_t partition_samples =
        static_cast<std::size_t>(block_size) / parts;
    std::size_t offset = static_cast<std::size_t>(order);
    for (std::size_t pid = 0; pid < parts; ++pid) {
        std::size_t count = partition_samples;
        if (pid == 0) count -= static_cast<std::size_t>(order);
        const auto chunk = residual.subspan(offset, count);
        offset += count;
        const int rp = (pid < ks.size())
            ? ks[pid]
            : lpc::find_optimal_rice_param(chunk);
        bw.write_bits(static_cast<u32>(rp), 4);
        bw.write_rice_signed_batch(chunk, rp);
    }
}

void write_subframe_verbatim(BitWriter& bw,
                             std::span<const i32> samples,
                             int bits, int wasted) {
    const int eff_bits = bits - wasted;
    if (eff_bits <= 0) throw FormatError("encoder: wasted >= bps");
    bw.write_bits(0u, 1);
    bw.write_bits(kSubframeVerbatim, 6);
    write_wasted_flag(bw, wasted);
    for (i32 s : samples) {
        bw.write_signed(s, eff_bits);
    }
}

void write_residual(BitWriter& bw,
                    std::span<const i32> residual,
                    int block_size,
                    int order) {
    // coding method = 00 (4-bit Rice).
    bw.write_bits(0u, 2);

    if (block_size <= 0 ||
        residual.size() < static_cast<std::size_t>(block_size) ||
        order < 0 || order >= block_size) {
        // residual-arity-guard: a partition header without residuals
        // is a malformed subframe. Fail loudly instead.
        throw FlakeError("write_residual: invalid block/order arity",
                         ErrorCode::Internal);
    }

    int max_order = 0;
    while (max_order < 15 &&
           (block_size % (1 << (max_order + 1)) == 0) &&
           ((block_size >> (max_order + 1)) >= 16)) {
        ++max_order;
    }
    while (max_order > 0 &&
           ((block_size >> max_order) <= order)) {
        --max_order;
    }

    // Exact Rice cost with prefix sums (MP5-L style, unescaped).
    entropy::PrefixRiceCostTable cost_table(
        residual.subspan(static_cast<std::size_t>(order)));
    const std::size_t residual_len =
        static_cast<std::size_t>(block_size - order);

    auto [best_ks, best_rice_bits] =
        cost_table.best_partitioned_ks_and_bits(
            residual_len, static_cast<std::size_t>(order));

    std::size_t best_partitions = best_ks.size();
    u64 best_bits = 4 + static_cast<u64>(best_ks.size()) * 4
                  + best_rice_bits;

    // Clamp to the RFC 9639 partition limit. The helper tries up to
    // 16 partitions; if max_order is lower (very short blocks), fall
    // back to a single partition.
    if (best_partitions > (std::size_t{1} << max_order)) {
        best_partitions = 1;
        const int k = lpc::find_optimal_rice_param(
            residual.subspan(static_cast<std::size_t>(order)));
        best_ks.assign(1, k);
        // Residual header for a single partition:
        // 2 (method) + 4 (partition order) + 4 (Rice parameter) = 10.
        best_bits = 10u + entropy::rice_cost_exact(
            residual.subspan(static_cast<std::size_t>(order)), k);
    }

    // best_partitions is a power of two (1, 2, 4, 8 or 16), so
    // best_order == log2_ceil(best_partitions) exactly.
    const int best_order = log2_ceil(static_cast<u32>(best_partitions));
    bw.write_bits(static_cast<u32>(best_order), 4);

    const std::size_t partition_samples =
        static_cast<std::size_t>(block_size) / best_partitions;

    std::size_t offset = static_cast<std::size_t>(order);
    for (std::size_t pid = 0; pid < best_partitions; ++pid) {
        std::size_t count = partition_samples;
        if (pid == 0) count -= static_cast<std::size_t>(order);
        const auto chunk = residual.subspan(offset, count);
        offset += count;
        const int rp = (pid < best_ks.size())
            ? best_ks[pid]
            : lpc::find_optimal_rice_param(chunk);
        bw.write_bits(static_cast<u32>(rp), 4);
        bw.write_rice_signed_batch(chunk, rp);
    }
}

void write_subframe_fixed(BitWriter& bw,
                          std::span<const i32> samples,
                          int order,
                          int bits,
                          int wasted) {
    const int eff_bits = bits - wasted;
    if (eff_bits <= 0) throw FormatError("encoder: wasted >= bps");
    bw.write_bits(0u, 1);
    bw.write_bits(0b001000 | order, 6);
    write_wasted_flag(bw, wasted);

    for (int i = 0; i < order; ++i) {
        bw.write_signed(samples[static_cast<std::size_t>(i)], eff_bits);
    }

    std::vector<i32> residual(samples.size(), 0);
    const std::size_t n = samples.size();
    for (std::size_t i = static_cast<std::size_t>(order); i < n; ++i) {
        const i64 pred = lpc::fixed_predictor(samples, i, order);
        residual[i] = static_cast<i32>(static_cast<i64>(samples[i]) - pred);
    }

    write_residual(bw, residual,
                   static_cast<int>(samples.size()), order);
}

void write_subframe_lpc(BitWriter& bw,
                        std::span<const i32> samples,
                        const lpc::LpcResult& lpc_res,
                        int bits,
                        int precision,
                        int wasted) {
    const int order = lpc_res.order;
    const int eff_bits = bits - wasted;
    if (eff_bits <= 0) throw FormatError("encoder: wasted >= bps");
    write_lpc_header_fields(bw, lpc_res, eff_bits, wasted,
                             samples, precision);

    std::vector<i32> residual(samples.size(), 0);
    lpc::compute_residual(samples, lpc_res.coeffs, lpc_res.shift, residual);
    write_residual(bw, residual,
                   static_cast<int>(samples.size()), order);
}

// ---------------------------------------------------------------------------
// Выбор типа subframe для одного канала
// ---------------------------------------------------------------------------

int trailing_zero_bits(std::span<const i32> samples) {
    if (samples.empty()) return 0;
    i32 acc = 0;
    for (i32 s : samples) acc |= s;
    if (acc == 0) return 0;
    int k = 0;
    while (k < 31 && ((acc >> k) & 1) == 0) ++k;
    return k;
}

void encode_channel(BitWriter& bw,
                    std::span<const i32> samples,
                    int bits,
                    const lpc::LpcResult& lpc_res,
                    int precision_bits,
                    int wasted_override) {
    const int wasted = (wasted_override >= 0)
        ? std::min(wasted_override, bits - 1)
        : 0;

    if (samples.empty()) {
        write_subframe_constant(bw, 0, bits, wasted);
        return;
    }

    if (flakepp::is_constant(samples)) {
        write_subframe_constant(bw, samples[0], bits, wasted);
        return;
    }

    if (lpc_res.order == 0 || lpc_res.coeffs.empty()) {
        // A fixed subframe with order > 0 has no coefficients; do not
        // fall through to verbatim for it.
        if (lpc_res.is_fixed && lpc_res.order > 0) {
            // residual-safety: never emit a residual that overflows i32.
            if (lpc::fixed_residual_fits_i32(samples, lpc_res.order)) {
                write_subframe_fixed(bw, samples, lpc_res.order,
                                     bits, wasted);
                return;
            }
        }
        write_subframe_verbatim(bw, samples, bits, wasted);
        return;
    }
    // residual-safety: same guard for the LPC path (RFC 9639 §9.2.6).
    if (!lpc::residual_fits_i32(samples, lpc_res.coeffs, lpc_res.shift)) {
        write_subframe_verbatim(bw, samples, bits, wasted);
        return;
    }
    write_subframe_lpc(bw, samples, lpc_res, bits, precision_bits,
                       wasted);
}

// ---------------------------------------------------------------------------
// Запись кадра целиком
// ---------------------------------------------------------------------------

struct FrameHeaderFields {
    int block_size_code = 0;
    int sample_rate_code = 0;
    bool need_bs8 = false;
    bool need_bs16 = false;
    bool need_sr8 = false;
    bool need_sr16 = false;
    bool need_sr16x10 = false;
};

FrameHeaderFields compute_header_fields(int block_size, int sample_rate) {
    FrameHeaderFields h;
    h.block_size_code = block_size_code(block_size, h.need_bs8, h.need_bs16);
    h.sample_rate_code = sample_rate_code(sample_rate, h.need_sr8,
                                          h.need_sr16,
                                          h.need_sr16x10);
    return h;
}

// Builds the frame header into `out_header` and appends it to `bw`.
// `out_header` is filled with the raw header bytes (including the
// trailing CRC-8) so callers can inspect or hash them; `bw` receives
// the same bytes.
void write_frame_header(BitWriter& bw,
                        const FrameHeaderFields& h,
                        int block_size,
                        int sample_rate,
                        int chan_code,
                        int bits,
                        bool variable_blocking,
                        u64 frame_or_sample_number,
                        std::vector<u8>& out_header) {
    BitWriter hw(out_header);

    hw.write_bits(0x3FFEu, 14);
    hw.write_bits(0u, 1);
    hw.write_bits(variable_blocking ? 1u : 0u, 1);

    hw.write_bits(static_cast<u32>(h.block_size_code), 4);
    hw.write_bits(static_cast<u32>(h.sample_rate_code), 4);

    hw.write_bits(static_cast<u32>(chan_code), 4);

    hw.write_bits(static_cast<u32>(sample_size_code(bits)), 3);
    hw.write_bits(0u, 1);

    write_utf8_number(hw, frame_or_sample_number);

    if (h.need_bs8) {
        hw.write_bits(static_cast<u32>(block_size - 1), 8);
    } else if (h.need_bs16) {
        hw.write_bits(static_cast<u32>(block_size - 1), 16);
    }

    if (h.need_sr8) {
        hw.write_bits(static_cast<u32>(sample_rate / 1000), 8);
    } else if (h.need_sr16) {
        hw.write_bits(static_cast<u32>(sample_rate), 16);
    } else if (h.need_sr16x10) {
        hw.write_bits(static_cast<u32>(sample_rate / 10), 16);
    }

    hw.flush();

    const u8 crc = crc8(out_header.data(), out_header.size());
    out_header.push_back(crc);

    for (u8 b : out_header) {
        bw.write_bits(b, 8);
    }
}

// ---------------------------------------------------------------------------
// Фильтрация метаданных
// ---------------------------------------------------------------------------

std::vector<u8> strip_streaminfo_and_seektable(std::span<const u8> serialized) {
    std::vector<std::pair<int, std::vector<u8>>> blocks;
    std::size_t pos = 0;
    while (auto h = metadata::read_block_header(serialized, pos)) {
        if (h->type != 0 && h->type != 3) {
            const u8* body = serialized.data() + h->header_offset + 4;
            blocks.emplace_back(
                h->type,
                std::vector<u8>(body, body + h->length));
        }
        if (h->is_last) break;
    }

    std::vector<u8> out;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        out.push_back(static_cast<u8>(blocks[i].first & 0x7F));
        const u32 len = static_cast<u32>(blocks[i].second.size());
        out.push_back(static_cast<u8>((len >> 16) & 0xFFu));
        out.push_back(static_cast<u8>((len >>  8) & 0xFFu));
        out.push_back(static_cast<u8>( len        & 0xFFu));
        out.insert(out.end(), blocks[i].second.begin(), blocks[i].second.end());
    }
    return out;
}

// ---------------------------------------------------------------------------
// STREAMINFO
// ---------------------------------------------------------------------------

void write_streaminfo(BitWriter& bw,
                      int min_block_size,
                      int max_block_size,
                      int min_frame_size,
                      int max_frame_size,
                      int sample_rate,
                      int channels,
                      int bits,
                      u64 total_samples,
                      const std::array<u8, 16>& md5,
                      bool is_last) {
    bw.write_bits(is_last ? 1u : 0u, 1);
    bw.write_bits(0u, 7);
    bw.write_bits(34u, 24);

    bw.write_bits(static_cast<u32>(min_block_size), 16);
    bw.write_bits(static_cast<u32>(max_block_size), 16);

    bw.write_bits(static_cast<u32>(min_frame_size), 24);
    bw.write_bits(static_cast<u32>(max_frame_size), 24);

    bw.write_bits(static_cast<u32>(sample_rate), 20);
    bw.write_bits(static_cast<u32>(channels - 1), 3);
    bw.write_bits(static_cast<u32>(bits - 1), 5);
    bw.write_bits(static_cast<u32>(total_samples >> 32), 4);
    bw.write_bits(static_cast<u32>(total_samples & 0xFFFFFFFFu), 32);

    for (u8 b : md5) {
        bw.write_bits(b, 8);
    }
}


// ---------------------------------------------------------------------------
// Refactoring helpers for encode_buffer().
// ---------------------------------------------------------------------------

struct BlockPlan {
    int bs = 0;
    int frame_chan_code = 0;
    stereo::Mode stereo_mode = stereo::Mode::Independent;
    stereo::Splits sp;
    std::vector<std::vector<i32>> ch_data;
    std::vector<int> ch_bits;
    std::vector<lpc::LpcResult> ch_lpc;
    std::vector<int> ch_wasted;
};


// Heuristic mapping from target compression ratio to lossy_quality.
// ratio = target_output_bytes / input_bytes. 0.5 = aggressive lossy
// (k ~ 4 bits), 0.75 = moderate (k ~ 2), >=1.0 = effectively lossless.
int quality_for_ratio(double target_ratio, int bits_per_sample) {
    (void)bits_per_sample;
    if (!(target_ratio > 0.0)) return 5;
    if (target_ratio >= 1.0)  return 10;
    if (target_ratio <= 0.5)  return 0;
    return std::clamp(static_cast<int>((target_ratio - 0.5) * 20.0), 0, 10);
}

// EnCodec-inspired loss balancer, adapted to the FLAC world.
// Instead of a linear map of (ratio -> quality), estimates the
// achievable ratio from first-order residual variance and picks
// the quality that will hit the target. The variance-based
// estimate is a proxy for the Laplacian entropy of the residual,
// which is what the Rice coder actually sees. Falls back to the
// linear heuristic on empty / silent / very short blocks.
int quality_for_ratio_signal(std::span<const i32> samples,
                              double target_ratio,
                              int bits_per_sample) {
    if (!(target_ratio > 0.0)) return 5;
    if (target_ratio >= 1.0)  return 10;
    if (target_ratio <= 0.5)  return 0;
    if (samples.size() < 64 || bits_per_sample <= 1) {
        return quality_for_ratio(target_ratio, bits_per_sample);
    }

    double energy = 0.0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        const double d = static_cast<double>(samples[i])
                       - static_cast<double>(samples[i - 1]);
        energy += d * d;
    }
    const double variance = energy /
        static_cast<double>(samples.size() - 1);
    if (!(variance > 0.0)) {
        return quality_for_ratio(target_ratio, bits_per_sample);
    }

    const double log2_var = flakepp::detmath::log2(variance);
    const double raw_bits = static_cast<double>(bits_per_sample);
    // Approximate bits removable without perceptible change:
    //   ~ (log2_var / 2 - 2)  (Laplacian entropy proxy).
    const double max_remove = std::max(0.0, log2_var / 2.0 - 2.0);
    // Achievable ratio at q=0 (most aggressive):
    const double ratio_min = std::clamp(
        (raw_bits - max_remove) / raw_bits, 0.0, 1.0);
    // Achievable ratio at q=10 (near-lossless): 1.0.
    if (target_ratio <= ratio_min) return 0;
    if (target_ratio >= 1.0) return 10;
    const double frac = (target_ratio - ratio_min)
                       / (1.0 - ratio_min + 1e-9);
    return std::clamp(static_cast<int>(frac * 10.0), 0, 10);
}

std::vector<u8> build_extra_metadata(const EncoderConfig& cfg) {
    std::vector<u8> extra_meta;
    if (cfg.metadata.has_value()) {
        const auto raw = cfg.metadata->serialize();
        extra_meta = strip_streaminfo_and_seektable(raw);
    }
    if (cfg.write_padding && cfg.padding_size > 0) {
        // Avoid duplicate PADDING when recompressing a file
        // that already carries one. A duplicate block would
        // waste ~8 KiB and confuse some tag readers.
        {
            bool has_padding = false;
            std::size_t _pp = 0;
            while (_pp + 4 <= extra_meta.size()) {
                const int _t = extra_meta[_pp] & 0x7F;
                const u32 _l = (static_cast<u32>(extra_meta[_pp+1]) << 16)
                             | (static_cast<u32>(extra_meta[_pp+2]) << 8)
                             |  static_cast<u32>(extra_meta[_pp+3]);
                if (_t == 1) { has_padding = true; break; }
                _pp += 4 + _l;
            }
            if (has_padding) {
                metadata::finalize_last_flag(extra_meta);
                return extra_meta;
            }
        }
        const std::size_t pad = cfg.padding_size;
        std::vector<u8> pad_blk;
        pad_blk.reserve(4 + pad);
        const bool pad_last = extra_meta.empty();
        pad_blk.push_back(static_cast<u8>((pad_last ? 0x80u : 0x00u)
                                          | 0x01u));
        pad_blk.push_back(static_cast<u8>((pad >> 16) & 0xFFu));
        pad_blk.push_back(static_cast<u8>((pad >>  8) & 0xFFu));
        pad_blk.push_back(static_cast<u8>( pad        & 0xFFu));
        pad_blk.resize(4 + pad, 0);
        extra_meta.insert(extra_meta.end(),
                          pad_blk.begin(), pad_blk.end());
    }
    metadata::finalize_last_flag(extra_meta);
    return extra_meta;
}

void emit_streaminfo(std::vector<u8>& out,
                     const AudioBuffer& audio,
                     const partition::PartitionResult& part,
                     int active_block_size,
                     const std::array<u8, 16>& digest,
                     bool has_extra_meta,
                     bool variable_block) {
    int min_bs = active_block_size;
    int max_bs = active_block_size;
    (void)variable_block;
    if (!part.blocks.empty()) {
        // minblock-rule (RFC 9639 §8.2): the LAST frame is exempt from
        // min_block_size, and min_block_size must be >= 16. Mirror
        // libFLAC: min over every frame except the last; with a single
        // frame report the nominal block size (>= 16).
        if (part.blocks.size() == 1) {
            min_bs = active_block_size;
            max_bs = active_block_size;
        } else {
            min_bs = flac::max_block_size;
            max_bs = 0;
            for (std::size_t bi = 0; bi + 1 < part.blocks.size(); ++bi) {
                const int bs = static_cast<int>(part.blocks[bi].length);
                if (bs < min_bs) min_bs = bs;
            }
            for (const auto& blk : part.blocks) {
                const int bs = static_cast<int>(blk.length);
                if (bs > max_bs) max_bs = bs;
            }
            if (min_bs < flac::min_block_size) min_bs = flac::min_block_size;
            if (max_bs < min_bs) max_bs = min_bs;
        }
    }
    BitWriter bw(out);
    write_streaminfo(bw,
                     min_bs, max_bs,
                     0, 0,
                     audio.sample_rate,
                     audio.channels,
                     audio.bits_per_sample,
                     audio.total_frames,
                     digest,
                     !has_extra_meta);
    bw.flush();
}

void patch_streaminfo_frame_sizes(
    std::vector<u8>& out,
    const std::vector<std::vector<u8>>& frame_bufs) {
    // Patch STREAMINFO min/max frame size (RFC 9639 §8.2).
    if (!frame_bufs.empty()) {
        u32 min_fs = 0xFFFFFFu;
        u32 max_fs = 0;
        for (const auto& fb : frame_bufs) {
            const u32 sz = static_cast<u32>(fb.size());
            if (sz < min_fs) min_fs = sz;
            if (sz > max_fs) max_fs = sz;
        }
        if (max_fs > 0xFFFFFFu) max_fs = 0xFFFFFFu;
        constexpr std::size_t kSI = 8;
        out[kSI + 4] = static_cast<u8>((min_fs >> 16) & 0xFFu);
        out[kSI + 5] = static_cast<u8>((min_fs >>  8) & 0xFFu);
        out[kSI + 6] = static_cast<u8>( min_fs        & 0xFFu);
        out[kSI + 7] = static_cast<u8>((max_fs >> 16) & 0xFFu);
        out[kSI + 8] = static_cast<u8>((max_fs >>  8) & 0xFFu);
        out[kSI + 9] = static_cast<u8>( max_fs        & 0xFFu);
    }
}

// -----------------------------------------------------------------
// Standalone writers extracted from emit_frames(). Both were
// previously [&]-capturing lambdas; the explicit-parameter form
// makes data flow visible and lets each be unit-tested in isolation.
// -----------------------------------------------------------------
void write_stereo_lpc_pair(BitWriter& bw, const BlockPlan& pl,
                            const lpc::SearchConfig& lpc_cfg) {
    const int order_a = pl.ch_lpc[0].order;
    const int order_b = pl.ch_lpc[1].order;
    const int bits_a = pl.ch_bits[0];
    const int bits_b = pl.ch_bits[1];
    const int wasted_a = pl.ch_wasted[0];
    const int wasted_b = pl.ch_wasted[1];
    const int eff_a = bits_a - wasted_a;
    const int eff_b = bits_b - wasted_b;
    if (eff_a <= 0 || eff_b <= 0) {
        encode_channel(bw, pl.sp.a, bits_a, pl.ch_lpc[0],
                       lpc_cfg.precision_bits, wasted_a);
        encode_channel(bw, pl.sp.b, bits_b, pl.ch_lpc[1],
                       lpc_cfg.precision_bits, wasted_b);
        return;
    }
    // joint-residual-safety: the joint path writes subframes directly,
    // bypassing encode_channel(). Apply the same i32 residual guard here
    // so --joint-partitions cannot emit a frame no decoder can reconstruct
    // (RFC 9639 §9.2.6). Fall back to the per-channel path on failure.
    if (!lpc::residual_fits_i32(pl.sp.a, pl.ch_lpc[0].coeffs,
                                pl.ch_lpc[0].shift) ||
        !lpc::residual_fits_i32(pl.sp.b, pl.ch_lpc[1].coeffs,
                                pl.ch_lpc[1].shift)) {
        encode_channel(bw, pl.sp.a, bits_a, pl.ch_lpc[0],
                       lpc_cfg.precision_bits, wasted_a);
        encode_channel(bw, pl.sp.b, bits_b, pl.ch_lpc[1],
                       lpc_cfg.precision_bits, wasted_b);
        return;
    }

    // FLAC requires each subframe to be complete before
    // the next begins. Header B is written after the
    // residual of subframe A below.
    write_lpc_header_fields(bw, pl.ch_lpc[0], eff_a, wasted_a,
                             pl.sp.a, lpc_cfg.precision_bits);

    std::vector<i32> res_a(pl.sp.a.size(), 0);
    std::vector<i32> res_b(pl.sp.b.size(), 0);
    lpc::compute_residual(pl.sp.a, pl.ch_lpc[0].coeffs,
                          pl.ch_lpc[0].shift, res_a);
    lpc::compute_residual(pl.sp.b, pl.ch_lpc[1].coeffs,
                          pl.ch_lpc[1].shift, res_b);

    int max_po = 0;
    while (max_po < 15 &&
           (pl.bs % (1 << (max_po + 1)) == 0) &&
           ((pl.bs >> (max_po + 1)) >= 16)) {
        ++max_po;
    }
    const int max_order = std::max(order_a, order_b);
    while (max_po > 0 && ((pl.bs >> max_po) <= max_order)) {
        --max_po;
    }

    const auto shared =
        flakepp::entropy::best_shared_partition(
            res_a, res_b, pl.bs, order_a, order_b, max_po);

    if (shared.ks_a.empty() || shared.ks_b.empty()) {
        write_residual(bw, res_a, pl.bs, order_a);
        write_lpc_header_fields(bw, pl.ch_lpc[1], eff_b, wasted_b,
                                 pl.sp.b, lpc_cfg.precision_bits);
        write_residual(bw, res_b, pl.bs, order_b);
        return;
    }

    write_residual_with_partition(bw, res_a, pl.bs, order_a,
                                    shared.order, shared.ks_a);
    write_lpc_header_fields(bw, pl.ch_lpc[1], eff_b, wasted_b,
                             pl.sp.b, lpc_cfg.precision_bits);
    write_residual_with_partition(bw, res_b, pl.bs, order_b,
                                    shared.order, shared.ks_b);
}

void write_one_frame(std::size_t bi,
                     const partition::Block& blk,
                     const BlockPlan& pl,
                     std::vector<u8>& buf,
                     const AudioBuffer& audio,
                     const EncoderConfig& cfg,
                     const lpc::SearchConfig& lpc_cfg,
                     std::size_t ch) {
    const auto hf = compute_header_fields(pl.bs, audio.sample_rate);

    BitWriter bw(buf);
    std::vector<u8> local_header;
    local_header.reserve(16);
    const bool vbs = cfg.variable_block;
    const u64 frame_or_sample = cfg.frame_number_offset +
        (vbs ? blk.offset : static_cast<u64>(bi));
    write_frame_header(bw, hf, pl.bs, audio.sample_rate,
                       pl.frame_chan_code, audio.bits_per_sample,
                       vbs, frame_or_sample, local_header);

    if (ch == 2) {
        const bool joint = cfg.joint_stereo_partitions &&
            pl.ch_lpc[0].order > 0 && !pl.ch_lpc[0].is_fixed &&
            pl.ch_lpc[1].order > 0 && !pl.ch_lpc[1].is_fixed;
        if (joint) {
            write_stereo_lpc_pair(bw, pl, lpc_cfg);
        } else {
            encode_channel(bw, pl.sp.a, pl.ch_bits[0],
                           pl.ch_lpc[0], lpc_cfg.precision_bits,
                           pl.ch_wasted[0]);
            encode_channel(bw, pl.sp.b, pl.ch_bits[1],
                           pl.ch_lpc[1], lpc_cfg.precision_bits,
                           pl.ch_wasted[1]);
        }
    } else {
        for (std::size_t c = 0; c < ch; ++c) {
            encode_channel(bw, pl.ch_data[c], pl.ch_bits[c],
                           pl.ch_lpc[c], lpc_cfg.precision_bits,
                           pl.ch_wasted[c]);
        }
    }

    bw.align_to_byte();
    bw.flush();

    const u16 crc = crc16(buf.data(), buf.size());
    buf.push_back(static_cast<u8>(crc >> 8));
    buf.push_back(static_cast<u8>(crc & 0xFFu));
}

void emit_frames(std::vector<u8>& output,
                 const partition::PartitionResult& part,
                 std::vector<BlockPlan>& plans,
                 const AudioBuffer& audio,
                 const EncoderConfig& cfg,
                 const lpc::SearchConfig& lpc_cfg,
                 std::size_t ch,
                 unsigned enc_threads) {
    std::vector<std::vector<u8>> frame_bufs(part.blocks.size());

    if (enc_threads <= 1 || plans.size() < 2) {
        for (std::size_t i = 0; i < plans.size(); ++i) {
            write_one_frame(i, part.blocks[i], plans[i],
                            frame_bufs[i], audio, cfg, lpc_cfg, ch);
            // Release plan data: halves peak working memory.
            plans[i].ch_data.clear();
            plans[i].ch_data.shrink_to_fit();
            plans[i].sp.a.clear();
            plans[i].sp.a.shrink_to_fit();
            plans[i].sp.b.clear();
            plans[i].sp.b.shrink_to_fit();
        }
    } else {
        flakepp::global_pool().parallel_for(
            plans.size(),
            [&](std::size_t i) {
                write_one_frame(i, part.blocks[i], plans[i],
                                frame_bufs[i], audio, cfg,
                                lpc_cfg, ch);
                // Release plan data: halves peak working memory.
                plans[i].ch_data.clear();
                plans[i].ch_data.shrink_to_fit();
                plans[i].sp.a.clear();
                plans[i].sp.a.shrink_to_fit();
                plans[i].sp.b.clear();
                plans[i].sp.b.shrink_to_fit();
            },
            enc_threads);
    }

    for (const auto& buf : frame_bufs) {
        output.insert(output.end(), buf.begin(), buf.end());
    }

    patch_streaminfo_frame_sizes(output, frame_bufs);
}

void emit_seektable(std::vector<u8>& output,
                    const AudioBuffer& audio,
                    const EncoderConfig& cfg) {
    if (cfg.write_seektable && cfg.seektable_points > 0) {
        std::size_t mp = 4;
        while (mp + 4 <= output.size()) {
            const bool last = (output[mp] & 0x80u) != 0;
            const u32 len = (static_cast<u32>(output[mp + 1]) << 16)
                          | (static_cast<u32>(output[mp + 2]) << 8)
                          |  static_cast<u32>(output[mp + 3]);
            mp += 4 + len;
            if (last) break;
        }
        const std::size_t audio_start = mp;

        std::vector<metadata::seektable::SeekPoint> candidates;
        std::size_t fp = audio_start;
        u64 sample_off = 0;
        while (fp < output.size()) {
            const std::size_t end = frame::find_frame_end(
                output.data(), output.size(), fp,
                audio.bits_per_sample);
            if (end == frame::npos) break;
            try {
                BitReader br(output.data() + fp, end - fp);
                const auto h = frame::parse_header(br,
                    audio.bits_per_sample);
                metadata::seektable::SeekPoint sp;
                sp.sample_number = sample_off;
                sp.stream_offset = fp - audio_start;
                sp.frame_samples = static_cast<u16>(h.block_size);
                candidates.push_back(sp);
                sample_off += static_cast<u64>(h.block_size);
            } catch (...) {
                break;
            }
            fp = end;
        }

        if (!candidates.empty()) {
            const auto picks = metadata::seektable::pick_evenly(
                candidates,
                static_cast<std::size_t>(cfg.seektable_points),
                audio.total_frames);
            const auto body = metadata::seektable::serialize_body(picks);

            std::size_t p2 = 4;
            while (p2 + 4 <= output.size()) {
                const bool last = (output[p2] & 0x80u) != 0;
                const u32 len = (static_cast<u32>(output[p2 + 1]) << 16)
                              | (static_cast<u32>(output[p2 + 2]) << 8)
                              |  static_cast<u32>(output[p2 + 3]);
                if (last) {
                    output[p2] &= 0x7Fu;
                    break;
                }
                p2 += 4 + len;
            }

            std::vector<u8> block;
            block.reserve(4 + body.size());
            block.push_back(static_cast<u8>(0x80u | 0x03u));
            const u32 blen = static_cast<u32>(body.size());
            block.push_back(static_cast<u8>((blen >> 16) & 0xFF));
            block.push_back(static_cast<u8>((blen >>  8) & 0xFF));
            block.push_back(static_cast<u8>( blen        & 0xFF));
            block.insert(block.end(), body.begin(), body.end());

            output.insert(output.begin()
                          + static_cast<std::ptrdiff_t>(audio_start),
                          block.begin(), block.end());
        }
    }
}

std::vector<u8> maybe_wrap_ogg(std::vector<u8> output,
                               const AudioBuffer& audio,
                               const EncoderConfig& cfg) {
    if (cfg.container == EncoderConfig::Container::Ogg) {
        // Deterministic serial: FNV-1a of stream parameters.
        u32 serial = 2166136261u;
        auto mix = [&serial](u64 v) {
            for (int i = 0; i < 8; ++i) {
                serial ^= static_cast<u8>((v >> (i * 8)) & 0xFFu);
                serial *= 16777619u;
            }
        };
        mix(static_cast<u64>(audio.sample_rate));
        mix(static_cast<u64>(audio.channels));
        mix(static_cast<u64>(audio.bits_per_sample));
        mix(audio.total_frames);
        return ogg::wrap_flac(output, serial);
    }

    return output;
}
} // namespace

// ---------------------------------------------------------------------------
// EncoderConfig::apply_profile
// ---------------------------------------------------------------------------

void EncoderConfig::apply_profile(Profile p) {
    // Delegates to presets::apply_lossless() so both entry
    // points produce identical configs.
    const char* name = nullptr;
    switch (p) {
        case Profile::None:     return;
        case Profile::Fast:     name = "fast";     break;
        case Profile::Normal:   name = "normal";   break;
        case Profile::High:     name = "high";     break;
        case Profile::VeryHigh: name = "veryhigh"; break;
        case Profile::Best:     name = "best";     break;
    }
    if (name) {
        (void)flakepp::presets::apply_lossless(*this, name);
    }
}

// ---------------------------------------------------------------------------
// encode_buffer
// ---------------------------------------------------------------------------

std::vector<u8> encode_buffer(const AudioBuffer& audio,
                              const EncoderConfig& cfg) {
    if (!cfg.hybrid_correction_path.empty() && !cfg.lossy) {
        throw FormatError(
            "encode_buffer: hybrid_correction_path requires "
            "lossy=true");
    }
    if (audio.channels < 1 || audio.channels > 8) {
        throw FormatError("encode_buffer: invalid channel count");
    }
    if (audio.samples.size() !=
        audio.total_frames * static_cast<std::size_t>(audio.channels)) {
        throw FormatError("encode_buffer: sample count mismatch");
    }
    // streaminfo-range-guard (RFC 9639 §8.2).
    if (audio.sample_rate < 1 || audio.sample_rate > 1048575) {
        throw FormatError(
            "encode_buffer: sample_rate out of range (1..1048575)");
    }
    if (audio.total_frames >= (u64{1} << 36)) {
        throw FormatError("encode_buffer: total_frames exceeds 36 bits");
    }
    if (audio.bits_per_sample < 4 || audio.bits_per_sample > 32) {
        throw FormatError(
            "encode_buffer: bits_per_sample out of range (4..32)");
    }

    std::vector<u8> output;
    output.reserve(audio.samples.size() / 2 + 8192);

    output.push_back('f');
    output.push_back('L');
    output.push_back('a');
    output.push_back('C');
    lpc::SearchConfig lpc_cfg = cfg.lpc;
    lpc_cfg.bits_per_sample = audio.bits_per_sample;
    // precision-clamp: QLP field is 4 bits, usable 5..15.
    lpc_cfg.precision_bits = std::clamp(lpc_cfg.precision_bits, 5, 15);
    lpc_cfg.use_parcor_quant = cfg.use_parcor_quant;
    lpc_cfg.use_tap_quant = cfg.use_tap_quant;

    // EncoderConfig::threads is honoured at the parallel_for level:
    // the shared pool stays sized as before, but each parallel batch
    // submits at most `encoder_max_workers` worker functions, which is
    // what "cfg.threads = N" means from the caller's viewpoint.
    // 0 asks the pool to use all its workers.
    const unsigned encoder_max_workers =
        (cfg.threads > 0) ? static_cast<unsigned>(cfg.threads) : 0u;
    // 32-bit input is forced to verbatim subframes below:
    // fixed/LPC residuals can exceed i32 at full 32-bit depth
    // (RFC 9639 §9.2.6). Wasted-bit stripping still applies.
    {
        // Single source of truth for the bit-depth
        // cap; shared with recompress_file().
        const auto cap = lpc::lpc_order_cap_for(
            audio.bits_per_sample,
            cfg.compression_level);
        if (lpc_cfg.max_order > cap.max_order) {
            lpc_cfg.max_order = cap.max_order;
        }
        if (cap.allow_high) {
            lpc_cfg.allow_high_lpc_order = true;
        }
        // max_order == 0 is the sentinel for "force verbatim"
        // used by 32-bit input. Resurrecting it to 1 here used
        // to re-enable LPC on 32-bit data and break the
        // verbatim round-trip invariant on >24-bit files.
        if (audio.bits_per_sample > 24) {
            lpc_cfg.max_order = 0; // 32-bit-verbatim: residuals may exceed i32
        }
        if (lpc_cfg.max_order < 1 &&
            audio.bits_per_sample <= 24) {
            lpc_cfg.max_order = 1;
        }
    }
    if (cfg.max_residual_bits > 0 && lpc_cfg.max_residual_bits == 0) {
        lpc_cfg.max_residual_bits = cfg.max_residual_bits;
    }
    // IEEE 1857.2-inspired: block_size <= 0 means "auto",
    // derived from the sample rate (30 ms window).
    int active_block_size =
        (cfg.block_size > 0) ? cfg.block_size
                                 : lpc::block_size_for_rate(
                                       audio.sample_rate);
    // RFC 9639 §9.1: block size fits in a 16-bit field.
    if (active_block_size < flac::min_block_size) {
        active_block_size = flac::min_block_size;
    }
    if (active_block_size > flac::max_block_size) {
        active_block_size = flac::max_block_size;
    }

    partition::PartitionConfig part_cfg = cfg.partition;
    part_cfg.default_block_size = active_block_size;
    part_cfg.allow_variable = cfg.variable_block;
    part_cfg.bits_per_sample = audio.bits_per_sample;
    if (!cfg.variable_block && active_block_size > 0) {
        part_cfg.min_block_size = active_block_size;
        part_cfg.max_block_size = active_block_size;
        part_cfg.use_dp = false;
    }

    partition::PartitionResult part;
    if (!cfg.variable_block && active_block_size > 0) {
        const std::size_t bs = static_cast<std::size_t>(active_block_size);
        const std::size_t nf = static_cast<std::size_t>(audio.total_frames);
        for (std::size_t off = 0; off < nf; off += bs) {
            partition::Block b;
            b.offset = off;
            b.length = std::min(bs, nf - off);
            b.estimated_bits = 0;
            b.lpc = {};
            b.rice_param = 0;
            b.reused = false;
            part.blocks.push_back(std::move(b));
        }
    } else {
        std::vector<i32> lead(audio.total_frames);
        if (audio.channels == 1) {
            for (u64 i = 0; i < audio.total_frames; ++i)
                lead[i] = audio.samples[i];
        } else {
            const std::size_t nc = static_cast<std::size_t>(audio.channels);
            for (u64 i = 0; i < audio.total_frames; ++i) {
                i64 acc = 0;
                for (std::size_t c = 0; c < nc; ++c)
                    acc += audio.samples[i * nc + c];
                lead[i] = static_cast<i32>(acc / static_cast<i64>(nc));
            }
        }

        using VS = partition::VbsStrategy;
        switch (part_cfg.vbs_strategy) {
            case VS::Dp:
                part = partition::partition_dp(lead, part_cfg,
                                               lpc_cfg);
                break;
            case VS::Greedy:
                part = partition::partition_greedy(lead, part_cfg,
                                                   lpc_cfg);
                break;
            case VS::Peakset:
                part = partition::partition_peakset(lead, part_cfg,
                                                    lpc_cfg);
                break;
            case VS::Gasc:
                part = partition::partition_gasc(lead, part_cfg,
                                                 lpc_cfg);
                break;
            case VS::Gset:
                part = partition::partition_gset(lead, part_cfg,
                                                 lpc_cfg);
                break;
            case VS::Chunk:
                part = partition::partition_chunk(lead, part_cfg,
                                                  lpc_cfg);
                break;
        }
        if (part_cfg.vbs_merge_threshold_bytes > 0) {
            partition::merge_blocks_variable(lead, part, part_cfg);
        }
        if (part_cfg.vbs_tweak_threshold_bytes > 0) {
            partition::tweak_blocks(lead, part, part_cfg, lpc_cfg);
        }
    }

    const std::size_t ch = static_cast<std::size_t>(audio.channels);

    std::vector<BlockPlan> plans(part.blocks.size());

    // lossy-deterministic: the noise-shaping state is carried across
    // blocks only in sequential planning. Force it for lossy so the
    // output does not depend on -j / hardware_concurrency.
    const bool sequential_planning =
        (cfg.lossy
         || (cfg.threads > 0
                 ? static_cast<unsigned>(cfg.threads)
                 : flakepp::global_threads()) <= 1
         || plans.size() < 2);

    // Per-channel shaping state (lossy only). Threaded across blocks
    // in sequential mode to avoid seams in the noise envelope at
    // block boundaries. In parallel mode each block starts fresh.
    std::vector<lossy::ShapingState> shaping_state(
        cfg.lossy ? ch : 0);

    auto plan_block = [&](std::size_t idx) {
        const auto& blk = part.blocks[idx];
        BlockPlan& pl = plans[idx];
        pl.bs = static_cast<int>(blk.length);

        auto plan_channel = [&](std::vector<i32>& buf, int bits,
                                 const lpc::LpcResult* hint,
                                 std::size_t channel_idx)
            -> std::tuple<int, lpc::LpcResult,
                          lossy::ShapingState> {
            lossy::ShapingState state_out;
            if (sequential_planning &&
                channel_idx < shaping_state.size()) {
                state_out = shaping_state[channel_idx];
            }

            int w_total = trailing_zero_bits(buf);
            if (w_total > 0) {
                for (i32& s : buf) s >>= w_total;
            }

            lpc::LpcResult lpc_res;
            const int bits_after_w0 = bits - w_total;
            if (bits_after_w0 <= 1) {
                return { w_total, lpc_res, state_out };
            }

            lpc::SearchConfig lpc_cfg_local = lpc_cfg;
            lpc_cfg_local.bits_per_sample = bits_after_w0;

            if (cfg.lossy) {
                lpc::LpcResult probe = lpc::find_best_lpc(buf, lpc_cfg_local);

                lossy::Config lcfg;
                lcfg.sample_rate = audio.sample_rate;
                lcfg.quality = (cfg.lossy_target_ratio > 0.0)
                    ? quality_for_ratio_signal(buf,
                          cfg.lossy_target_ratio,
                          audio.bits_per_sample)
                    : cfg.lossy_quality;
                lcfg.noise_shaping = cfg.lossy_noise_shaping;
                lcfg.use_a_weighting = cfg.lossy_a_weighting;
                lcfg.a_weight_strength = cfg.lossy_a_weight_strength;
                lcfg.use_spectral_weighting = cfg.lossy_spectral_weighting;
                lcfg.spectral_strength = cfg.lossy_spectral_strength;
                lcfg.exhaustive_k = cfg.lossy_exhaustive_k;
                lcfg.use_psychoacoustic_cap =
                    cfg.lossy_psychoacoustic;
                lcfg.use_multiscale_psycho =
                    cfg.lossy_psychoacoustic_multiscale;
                lcfg.use_banded_lsb = cfg.lossy_banded_lsb;
                lcfg.use_mdct_psd = cfg.lossy_mdct_psycho;
                lcfg.use_mdct_vad = cfg.lossy_mdct_vad;
                lcfg.fixed         = (cfg.lossy_mode ==
                                      EncoderConfig::LossyMode::Fixed);
                lcfg.fixed_bits    = cfg.lossy_bits;
                lcfg.use_gradient_lsb = cfg.lossy_gradient_lsb;
                lcfg.use_parcor_noise_floor = cfg.lossy_parcor_noise_floor;
                lcfg.use_fast_energy = cfg.lossy_fast_energy;
                lcfg.use_vad_gate = cfg.lossy_vad_gate;

                const int cvbr = lossy::decide_wasted_bits(
                    buf, probe, bits_after_w0, lcfg);
                if (cvbr > 0) {
                    // LC3plus-inspired per-block lossless fallback:
                    // keep the block lossless if the hybrid sidecar
                    // would exceed the configured target.
                    std::vector<i32> pre_quant;
                    if (cfg.hybrid_target_block_bytes > 0) {
                        pre_quant.assign(buf.begin(), buf.end());
                    }
                    const auto shaped = lossy::quantize_with_shaping_ex(
                        buf, cvbr, lcfg.noise_shaping, state_out);
                    bool keep_lossy = true;
                    if (!pre_quant.empty()) {
                        lossy::hybrid::AdaptiveConfig acfg;
                        acfg.target_block_bytes =
                            cfg.hybrid_target_block_bytes;
                        const auto plan = lossy::hybrid::decide_block(
                            pre_quant, buf, acfg);
                        keep_lossy = !plan.lossless;
                    }
                    if (keep_lossy) {
                        state_out = shaped;
                        w_total += cvbr;
                        const u64 reduction =
                            static_cast<u64>(buf.size()) *
                            static_cast<u64>(cvbr);
                        probe.residual_bits =
                            (probe.residual_bits > reduction)
                                ? (probe.residual_bits - reduction)
                                : 0;
                    } else {
                        buf.assign(pre_quant.begin(), pre_quant.end());
                    }
                }
                lpc_res = std::move(probe);
            } else if (hint != nullptr && hint->order > 0 &&
                       w_total == 0) {
                lpc_res = *hint;
            } else {
                lpc_res = lpc::find_best_lpc(buf, lpc_cfg_local);
            }

            return { w_total, std::move(lpc_res), state_out };
        };

        if (ch == 2) {
            stereo::Mode smode = stereo::Mode::Independent;
            const lpc::LpcResult* hint_a = nullptr;
            const lpc::LpcResult* hint_b = nullptr;
            lpc::LpcResult choice_a, choice_b;
            switch (cfg.stereo_mode) {
                case EncoderConfig::StereoMode::Independent:
                    smode = stereo::Mode::Independent; break;
                case EncoderConfig::StereoMode::LeftSide:
                    smode = stereo::Mode::LeftSide; break;
                case EncoderConfig::StereoMode::RightSide:
                    smode = stereo::Mode::RightSide; break;
                case EncoderConfig::StereoMode::MidSide:
                    smode = stereo::Mode::MidSide; break;
                case EncoderConfig::StereoMode::Auto: {
                    const auto inter_span = std::span<const i32>(
                        audio.samples).subspan(
                            blk.offset * ch, blk.length * ch);
                    if (cfg.loose_stereo) {
                        smode = stereo::choose_mode_fast(
                            inter_span, audio.bits_per_sample);
                    } else {
                        auto choice = stereo::choose_mode_adaptive(
                            inter_span, audio.bits_per_sample, lpc_cfg);
                        smode = choice.mode;
                        if (!cfg.lossy) {
                            choice_a = std::move(choice.lpc_a);
                            choice_b = std::move(choice.lpc_b);
                            hint_a = &choice_a;
                            hint_b = &choice_b;
                        }
                    }
                    break;
                }
            }
            std::vector<i32> inter(
                audio.samples.begin() + static_cast<std::ptrdiff_t>(blk.offset * ch),
                audio.samples.begin() + static_cast<std::ptrdiff_t>((blk.offset + blk.length) * ch));
            // force-independent-32bit: the side channel needs bits+1 bits;
            // at 32-bit input that is 33, which no subframe can carry, and
            // L-R would overflow i32 (RFC 9639 §9.1.4).
            if (audio.bits_per_sample > 24 &&
                smode != stereo::Mode::Independent) {
                smode = stereo::Mode::Independent;
                hint_a = nullptr;
                hint_b = nullptr;
            }
            pl.sp = stereo::split(inter, ch, audio.bits_per_sample, smode);
            pl.frame_chan_code = stereo::channel_code(smode);
            pl.stereo_mode = smode;
            pl.ch_bits = { pl.sp.bits_a, pl.sp.bits_b };
            pl.ch_wasted.assign(2, 0);
            pl.ch_lpc.resize(2);

            {
                auto [w0, lr0, s0] = plan_channel(
                    pl.sp.a, pl.ch_bits[0], hint_a, 0);
                pl.ch_wasted[0] = w0;
                pl.ch_lpc[0]    = std::move(lr0);
                if (sequential_planning &&
                    !shaping_state.empty()) {
                    shaping_state[0] = s0;
                }
            }
            {
                auto [w1, lr1, s1] = plan_channel(
                    pl.sp.b, pl.ch_bits[1], hint_b, 1);
                pl.ch_wasted[1] = w1;
                pl.ch_lpc[1]    = std::move(lr1);
                if (sequential_planning &&
                    shaping_state.size() > 1) {
                    shaping_state[1] = s1;
                }
            }

            // Lossy quantisation may use different wasted-bit counts
            // per channel; clip in the RECONSTRUCTED domain for every
            // decorrelated mode so L/R never leave the nominal depth.
            if (cfg.lossy && smode != stereo::Mode::Independent) {
                const std::size_t clipped = stereo::clip_pair_to_range(
                    pl.sp.a, pl.sp.b, audio.bits_per_sample, smode,
                    pl.ch_wasted[0], pl.ch_wasted[1]);
                if (clipped > 0 && cfg.verify) {
                    std::fprintf(stderr,
                        "flakepp: lossy: clipped %zu sample pair(s) "
                        "into range\n", clipped);
                }
            }
        } else {
            pl.frame_chan_code = ch - 1;
            pl.ch_data.resize(ch);
            pl.ch_bits.assign(ch, audio.bits_per_sample);
            pl.ch_wasted.assign(ch, 0);
            pl.ch_lpc.resize(ch);
            const lpc::LpcResult* hint =
                (ch == 1 && !cfg.lossy && idx < part.blocks.size())
                    ? &part.blocks[idx].lpc : nullptr;
            for (std::size_t c = 0; c < ch; ++c) {
                auto& buf = pl.ch_data[c];
                buf.resize(blk.length);
                for (std::size_t i = 0; i < blk.length; ++i) {
                    buf[i] = audio.samples[(blk.offset + i) * ch + c];
                }
                auto [w, lr, s] = plan_channel(
                    buf, audio.bits_per_sample, hint, c);
                pl.ch_wasted[c] = w;
                pl.ch_lpc[c]    = std::move(lr);
                if (sequential_planning &&
                    c < shaping_state.size()) {
                    shaping_state[c] = s;
                }
            }
        }
    };

    // ABR calibration: plan a small prefix at the initial effort,
    // measure throughput, then adjust lpc_cfg for the rest. The
    // adjusted effort affects only search depth; the emitted
    // bitstream stays bit-exact for the given input.
    std::size_t plan_start = 0;
    flakepp::abr::State abr_state;
    abr_state.current_effort = cfg.abr.initial_effort;
    if (cfg.adaptive_effort && cfg.abr.target_seconds_per_million > 0.0
        && !plans.empty()) {
        const std::size_t cal_n = std::min<std::size_t>(
            plans.size(),
            static_cast<std::size_t>(
                std::max(1, cfg.abr.calibration_blocks)));
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < cal_n; ++i) plan_block(i);
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsed =
            std::chrono::duration<double>(t1 - t0).count();
        u64 samples_done = 0;
        for (std::size_t i = 0; i < cal_n; ++i) {
            samples_done += static_cast<u64>(plans[i].bs);
        }
        if (samples_done > 0 && elapsed > 0.0) {
            const double per_million =
                elapsed * 1e6 / static_cast<double>(samples_done);
            const int new_effort = flakepp::abr::step(
                abr_state, cfg.abr, per_million,
                /*calibration_done=*/true);
            const int order =
                flakepp::lpc::lpc_order_for_effort(new_effort);
            lpc_cfg.max_order = std::min(order, lpc_cfg.max_order);
            lpc_cfg.max_candidates = (new_effort >= 10) ? 16
                                   : (new_effort >= 6 ? 8 : 4);
            lpc_cfg.patience = (new_effort >= 10);
            lpc_cfg.exhaustive = (new_effort >= 12);
        }
        plan_start = cal_n;
    }

    const unsigned enc_threads = (cfg.threads > 0)
        ? cfg.threads
        : flakepp::global_threads();
    if (enc_threads <= 1 || plans.size() - plan_start < 2) {
        for (std::size_t i = plan_start; i < plans.size(); ++i) {
            plan_block(i);
            if (cfg.progress) {
                u64 done = 0;
                for (std::size_t k = 0; k <= i; ++k)
                    done += static_cast<u64>(plans[k].bs);
                cfg.progress(0, done,
                             static_cast<u64>(audio.total_frames));
            }
        }
    } else {
        const std::size_t q = cfg.planning_queue_size == 0
            ? (plans.size() - plan_start)
            : std::min<std::size_t>(cfg.planning_queue_size,
                                    plans.size() - plan_start);
        std::atomic<u64> samples_done{0};
        std::mutex prog_mtx;
        for (std::size_t base = plan_start; base < plans.size();
             base += q) {
            const std::size_t end = std::min(base + q, plans.size());
            flakepp::global_pool().parallel_for(
                end - base,
                [&](std::size_t k) {
                    const std::size_t i = base + k;
                    plan_block(i);
                    if (cfg.progress) {
                        const u64 bs =
                            static_cast<u64>(plans[i].bs);
                        const u64 d = samples_done.fetch_add(
                            bs, std::memory_order_relaxed) + bs;
                        std::lock_guard<std::mutex> lk(prog_mtx);
                        cfg.progress(
                            0, d,
                            static_cast<u64>(audio.total_frames));
                    }
                },
                encoder_max_workers);
        }
    }

    std::vector<i32> md5_buffer;
    std::span<const i32> md5_span;
    if (cfg.lossy) {
        md5_buffer.assign(audio.samples.size(), 0);
        for (std::size_t bi = 0; bi < plans.size(); ++bi) {
            const auto& pl  = plans[bi];
            const auto& blk = part.blocks[bi];
            if (ch == 2) {
                auto shift_left = [](std::span<const i32> src, int w,
                                     std::vector<i32>& dst) {
                    dst.resize(src.size());
                    if (w <= 0) {
                        for (std::size_t i = 0; i < src.size(); ++i)
                            dst[i] = src[i];
                    } else {
                        for (std::size_t i = 0; i < src.size(); ++i)
                            dst[i] = static_cast<i32>(
                                static_cast<u32>(src[i]) << w);
                    }
                };
                std::vector<i32> a, b;
                shift_left(pl.sp.a, pl.ch_wasted[0], a);
                shift_left(pl.sp.b, pl.ch_wasted[1], b);
                std::vector<i32> inter(blk.length * ch, 0);
                stereo::merge(a, b, audio.bits_per_sample,
                              pl.stereo_mode, inter);
                for (std::size_t i = 0; i < inter.size(); ++i) {
                    md5_buffer[blk.offset * ch + i] = inter[i];
                }
            } else {
                for (std::size_t c = 0; c < ch; ++c) {
                    for (std::size_t i = 0; i < blk.length; ++i) {
                        i32 v = pl.ch_data[c][i];
                        if (pl.ch_wasted[c] > 0) {
                            v = static_cast<i32>(
                                static_cast<u32>(v) << pl.ch_wasted[c]);
                        }
                        md5_buffer[(blk.offset + i) * ch + c] = v;
                    }
                }
            }
        }
        md5_span = md5_buffer;
    } else {
        md5_span = audio.samples;
    }
    const auto digest = compute_audio_md5_digest(
        md5_span, audio.bits_per_sample);

    std::vector<u8> extra_meta = build_extra_metadata(cfg);
    if (!audio.wave_head.empty() || !audio.wave_tail.empty()) {
        metadata::wave_preserve::Chunks chunks;
        chunks.head = audio.wave_head;
        chunks.tail = audio.wave_tail;
        const auto payload = metadata::wave_preserve::serialize(chunks);
        const u32 plen = static_cast<u32>(payload.size());
        extra_meta.push_back(0x02u);
        extra_meta.push_back(static_cast<u8>((plen >> 16) & 0xFFu));
        extra_meta.push_back(static_cast<u8>((plen >>  8) & 0xFFu));
        extra_meta.push_back(static_cast<u8>( plen        & 0xFFu));
        extra_meta.insert(extra_meta.end(),
                          payload.begin(), payload.end());
        metadata::finalize_last_flag(extra_meta);
    }
    // Preserve WAVEFORMATEXTENSIBLE channel mask for
    // multichannel audio via the standard Vorbis Comment.
    // Done directly on extra_meta so the const EncoderConfig
    // parameter stays untouched.
    if (audio.channels > 2 && audio.channel_mask != 0) {
        char mask_buf[16];
        std::snprintf(mask_buf, sizeof(mask_buf), "0x%04X",
                      static_cast<unsigned>(audio.channel_mask));
        metadata::VorbisComment vc_mask;
        std::size_t hp = 0;
        while (hp + 4 <= extra_meta.size()) {
            const u32 len = (static_cast<u32>(extra_meta[hp + 1]) << 16)
                          | (static_cast<u32>(extra_meta[hp + 2]) <<  8)
                          |  static_cast<u32>(extra_meta[hp + 3]);
            if ((extra_meta[hp] & 0x7Fu) == 4) {
                vc_mask = metadata::VorbisComment::parse(
                    std::span<const u8>(extra_meta.data() + hp + 4, len));
                break;
            }
            hp += 4 + len;
        }
        vc_mask.set("WAVEFORMATEXTENSIBLE_CHANNEL_MASK", mask_buf);
        std::vector<u8> new_meta;
        std::size_t rp = 0;
        bool vc_written = false;
        while (rp + 4 <= extra_meta.size()) {
            const u32 len = (static_cast<u32>(extra_meta[rp + 1]) << 16)
                          | (static_cast<u32>(extra_meta[rp + 2]) <<  8)
                          |  static_cast<u32>(extra_meta[rp + 3]);
            if ((extra_meta[rp] & 0x7Fu) == 4) {
                if (!vc_written) {
                    const auto vc_bytes = vc_mask.serialize();
                    new_meta.push_back(0x04u);
                    new_meta.push_back(static_cast<u8>((vc_bytes.size() >> 16) & 0xFFu));
                    new_meta.push_back(static_cast<u8>((vc_bytes.size() >>  8) & 0xFFu));
                    new_meta.push_back(static_cast<u8>( vc_bytes.size()        & 0xFFu));
                    new_meta.insert(new_meta.end(), vc_bytes.begin(), vc_bytes.end());
                    vc_written = true;
                }
            } else {
                new_meta.insert(new_meta.end(),
                                extra_meta.begin() + static_cast<std::ptrdiff_t>(rp),
                                extra_meta.begin() + static_cast<std::ptrdiff_t>(rp + 4 + len));
            }
            rp += 4 + len;
        }
        if (!vc_written) {
            const auto vc_bytes = vc_mask.serialize();
            new_meta.push_back(0x04u);
            new_meta.push_back(static_cast<u8>((vc_bytes.size() >> 16) & 0xFFu));
            new_meta.push_back(static_cast<u8>((vc_bytes.size() >>  8) & 0xFFu));
            new_meta.push_back(static_cast<u8>( vc_bytes.size()        & 0xFFu));
            new_meta.insert(new_meta.end(), vc_bytes.begin(), vc_bytes.end());
        }
        extra_meta = std::move(new_meta);
        metadata::finalize_last_flag(extra_meta);
    }
    const bool has_extra_meta = !extra_meta.empty();

    emit_streaminfo(output, audio, part, active_block_size,
                    digest, has_extra_meta, cfg.variable_block);

    if (has_extra_meta) {
        output.insert(output.end(), extra_meta.begin(), extra_meta.end());
    }

    emit_frames(output, part, plans, audio, cfg, lpc_cfg,
                ch, enc_threads);

    emit_seektable(output, audio, cfg);

    // WavPack-inspired hybrid: dump the lossless correction
    // sidecar if requested.
    if (cfg.lossy && !cfg.hybrid_correction_path.empty() &&
        md5_buffer.size() == audio.samples.size()) {
        auto corr = lossy::hybrid::compute_hybrid(
            audio.samples, md5_buffer);
        if (lossy::hybrid::has_lossy_distortion(corr)) {
            lossy::hybrid::write_correction_file(
                cfg.hybrid_correction_path, corr,
                audio.channels, audio.sample_rate);
        } else {
            std::fprintf(stderr,
                "flakepp: hybrid: no lossy distortion; "
                "skipping correction sidecar\n");
        }
    }

    return maybe_wrap_ogg(std::move(output), audio, cfg);
}

// ---------------------------------------------------------------------------
// encode_stream / encode_stream_seekable
// ---------------------------------------------------------------------------

void encode_stream(const AudioBuffer& audio,
                   const EncoderConfig& cfg,
                   std::ostream& out) {
    const auto flac = encode_buffer(audio, cfg);
    out.write(reinterpret_cast<const char*>(flac.data()),
              static_cast<std::streamsize>(flac.size()));
}

void encode_stream_seekable(const AudioBuffer& audio,
                            const EncoderConfig& cfg,
                            std::ostream& out) {
    // Contract check: callers that need the seekable path depend
    // on being able to seek back to patch STREAMINFO
    // (total_samples, min/max frame size, MD5). encode_buffer()
    // already computes all of those in one pass, so today the
    // seek is not actually performed — but the contract is real,
    // and a caller passing a pipe / socket / non-seekable
    // streambuf would otherwise discover this only after
    // megabytes of output. Fail fast here instead.
    const std::streampos start = out.tellp();
    if (start == std::streampos(-1)) {
        throw IoError(
            "encode_stream_seekable: output stream is not seekable");
    }
    out.seekp(start);
    if (out.tellp() != start) {
        throw IoError(
            "encode_stream_seekable: output stream is not seekable");
    }
    // StreamingEncoder cannot represent these features yet;
    // fall back to the buffered path (whole FLAC in memory,
    // matching the previous behaviour).
    if (!cfg.hybrid_correction_path.empty() ||
        cfg.container == EncoderConfig::Container::Ogg ||
        cfg.variable_block ||
        cfg.write_seektable) {
        encode_stream(audio, cfg, out);
        return;
    }
    StreamingEncoder enc(out, cfg);
    enc.begin(audio.channels, audio.bits_per_sample,
              audio.sample_rate, audio.total_frames);
    enc.push(audio);
    enc.finish();
}

// ---------------------------------------------------------------------------
// encode_file
// ---------------------------------------------------------------------------

// Forward declaration of the hybrid verifier. Its definition
// lives in the anonymous namespace below; encode_file needs the
// symbol before that definition site.
namespace {
bool verify_hybrid(const std::filesystem::path& flac_path,
                    const std::filesystem::path& corr_path,
                    std::span<const i32> original);
} // namespace

EncodeStats encode_file(const std::filesystem::path& input,
                        const std::filesystem::path& output,
                        const EncoderConfig& cfg) {
    const auto t0 = std::chrono::steady_clock::now();

    AudioBuffer audio = read_pcm(input);

    std::vector<u8> flac = encode_buffer(audio, cfg);

    io::atomic_write(output, flac);

    const auto t1 = std::chrono::steady_clock::now();

    EncodeStats stats;
    stats.input_samples = audio.total_frames;
    stats.output_bytes = flac.size();
    {
        std::error_code ec;
        if (!cfg.hybrid_correction_path.empty() &&
            std::filesystem::exists(
                cfg.hybrid_correction_path, ec)) {
            stats.correction_bytes = std::filesystem::file_size(
                cfg.hybrid_correction_path, ec);
        }
    }
    stats.elapsed_seconds =
        std::chrono::duration<double>(t1 - t0).count();

    const double raw_bytes = static_cast<double>(audio.total_frames) *
                             static_cast<double>(audio.channels) *
                             static_cast<double>((audio.bits_per_sample + 7) / 8);
    stats.compression_ratio = (flac.empty() || raw_bytes <= 0.0)
        ? 0.0
        : raw_bytes / static_cast<double>(flac.size());

    stats.md5.clear();
    if (flac.size() >= 4 + 4 + 34) {
        std::size_t mp = 4;
        while (mp + 4 <= flac.size()) {
            const bool last = (flac[mp] & 0x80u) != 0;
            const int  type = flac[mp] & 0x7Fu;
            const u32  len  = (static_cast<u32>(flac[mp + 1]) << 16)
                            | (static_cast<u32>(flac[mp + 2]) << 8)
                            |  static_cast<u32>(flac[mp + 3]);
            if (type == 0 && len >= 34) {
                const auto si = metadata::StreamInfo::parse(
                    std::span<const u8>(flac.data() + mp + 4, 34));
                stats.md5 = flakepp::Md5::to_hex(si.md5);
                break;
            }
            mp += 4 + len;
            if (last) break;
        }
    }
    if (stats.md5.empty()) {
        stats.md5 = compute_audio_md5(audio.samples,
                                      audio.bits_per_sample);
    }

    if (cfg.verify) {
        if (!verify_flac(output)) {
            throw FlakeError("encode_file: verification failed");
        }
        if (!cfg.hybrid_correction_path.empty() &&
            !verify_hybrid(output, cfg.hybrid_correction_path,
                           audio.samples)) {
            throw FlakeError(
                "encode_file: hybrid verification failed "
                "(lossy + correction != original)");
        }
    }

    return stats;
}

// ---------------------------------------------------------------------------
// verify_flac
// ---------------------------------------------------------------------------

namespace {

bool verify_flac_native(std::span<const u8> data) {
    const std::size_t id3_len = metadata::skip_id3v2(data);
    if (id3_len > 0) data = data.subspan(id3_len);
    if (data.size() < 4) return false;
    if (std::memcmp(data.data(), "fLaC", 4) != 0) return false;

    metadata::BlockWalk walk;
    try {
        walk = metadata::walk_metadata(data);
    } catch (const FormatError&) {
        return false;
    }
    if (!walk.found_streaminfo || walk.streaminfo_body_len < 34) return false;
    metadata::StreamInfo si;
    try {
        si = metadata::StreamInfo::parse(
            std::span<const u8>(data.data() + walk.streaminfo_body_pos,
                                walk.streaminfo_body_len));
    } catch (...) {
        return false;
    }
    if (si.channels < 1) return false;
    const int stream_bps = si.bits_per_sample;
    const int bytes_per_sample = (stream_bps + 7) / 8;
    if (bytes_per_sample < 1 || bytes_per_sample > 4) return false;

    // verify-truncation-aware: mirror decode_stream() exactly. It decodes
    // every frame but keeps only the first total_samples samples, so a
    // spurious trailing block does not invalidate the MD5. Hash the same
    // prefix here, and reject a stream SHORTER than declared.
    Md5 md5;
    std::vector<u8> raw;
    u64 hashed = 0;
    const u64 want = si.total_samples;
    const std::size_t ch = static_cast<std::size_t>(si.channels);
    std::size_t pos = walk.audio_start;
    while (pos < data.size()) {
        if (pos + 2 > data.size()) return false;
        if (!(data[pos] == 0xFFu && (data[pos + 1] & 0xFEu) == 0xF8u))
            return false;
        const std::size_t end = frame::find_frame_end(
            data.data(), data.size(), pos, stream_bps);
        if (end == frame::npos) return false;
        try {
            auto fr = decode::decode_frame(
                std::span<const u8>(data.data() + pos, end - pos),
                stream_bps);
            const std::size_t frames = fr.samples.size() / ch;
            std::size_t take = frames;
            if (want > 0) {
                const u64 remain = (hashed < want) ? (want - hashed) : 0;
                take = static_cast<std::size_t>(
                    std::min<u64>(static_cast<u64>(frames), remain));
            }
            if (take > 0) {
                raw.resize(take * ch *
                           static_cast<std::size_t>(bytes_per_sample));
                u8* dst = raw.data();
                for (std::size_t k = 0; k < take * ch; ++k) {
                    pcm_common::pack_i32_le(dst, fr.samples[k],
                                            bytes_per_sample);
                    dst += bytes_per_sample;
                }
                md5.update(raw.data(), raw.size());
                hashed += static_cast<u64>(take);
            }
        } catch (...) {
            return false;
        }
        pos = end;
    }
    if (want > 0 && hashed < want) return false;
    bool zero = true;
    for (u8 b : si.md5) {
        if (b != 0) { zero = false; break; }
    }
    if (!zero) {
        const auto digest = md5.finalize();
        if (std::memcmp(digest.data(), si.md5.data(), 16) != 0) return false;
    }
    return true;
}

} // namespace

namespace {

bool verify_hybrid(const std::filesystem::path& flac_path,
                    const std::filesystem::path& corr_path,
                    std::span<const i32> original) {
    std::ifstream in(flac_path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const auto sz = in.tellg();
    if (sz < 0) return false;
    in.seekg(0);
    std::vector<u8> data(static_cast<std::size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(data.data()),
                  static_cast<std::streamsize>(data.size()))) {
        return false;
    }
    auto ds = decode::decode_stream(data);
    if (ds.channels == 0 || ds.samples.size() != original.size()) {
        return false;
    }
    try {
        auto corr = lossy::hybrid::read_correction_file(corr_path);
        lossy::hybrid::apply_hybrid(ds.samples, corr);
    } catch (...) { return false; }
    return std::memcmp(ds.samples.data(), original.data(),
                       original.size() * sizeof(i32)) == 0;
}

} // namespace

bool verify_flac(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const auto sz = in.tellg();
    if (sz < 8) return false;
    in.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<std::size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(data.data()),
                 static_cast<std::streamsize>(data.size()))) {
        return false;
    }

    const std::size_t id3_len = metadata::skip_id3v2(
        std::span<const u8>(data.data(), data.size()));
    if (id3_len > 0) {
        data.erase(data.begin(),
                   data.begin() +
                       static_cast<std::ptrdiff_t>(id3_len));
    }

    if (data.size() >= 4 && data[0] == 'O' && data[1] == 'g' &&
        data[2] == 'g' && data[3] == 'S') {
        try {
            ogg::ChainedInfo info;
            auto unwrapped = ogg::unwrap_flac_chained(data, &info);
            if (info.links.empty()) return false;
            for (const auto& link : info.links) {
                std::span<const u8> ls(
                    unwrapped.data() + link.byte_offset,
                    link.byte_length);
                if (!verify_flac_native(ls)) return false;
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    return verify_flac_native(std::span<const u8>(data.data(),
                                                  data.size()));
}



// ===========================================================================
// StreamingEncoder::Impl
// ===========================================================================

struct StreamingEncoder::Impl {
    std::ostream* out = nullptr;
    EncoderConfig cfg;
    int channels = 0;
    int bits = 0;
    int sample_rate = 0;
    int block_size = 4096;
    bool begun = false;
    // Deferred min/max tracking: the last block of a
    // stream may be shorter than min_block_size, and
    // including it in STREAMINFO would push min below
    // the RFC 9639 floor (16). Each block is committed
    // to min/max when the *next* block arrives; the last
    // pending block is handled in patch_streaminfo().
    bool has_pending_block_ = false;
    int pending_block_frames_ = 0;
    bool finished = false;
    bool seekable = false;
    std::streampos streaminfo_pos = -1;

    std::vector<i32> pending;
    std::size_t pending_read = 0;
    u64 frame_number = 0;
    u64 total_samples_written = 0;
    u64 total_frames_expected = 0;
    u32 min_block_size = 0xFFFFu;
    u32 max_block_size = 0;
    u32 min_frame_size = 0xFFFFFFu;
    u32 max_frame_size = 0;
    u64 bytes_written = 0;
    Md5 md5;
    std::array<u8, 16> md5_digest{};

    void write_header() {
        out->write("fLaC", 4);
        bytes_written += 4;

        std::vector<u8> trailing;
        if (cfg.metadata.has_value()) {
            const auto raw = cfg.metadata->serialize();
            trailing = strip_streaminfo_and_seektable(raw);
        }

        if (cfg.write_padding && cfg.padding_size > 0) {
            std::vector<u8> pad;
            pad.reserve(4 + cfg.padding_size);
            pad.push_back(0x81u);
            pad.push_back(static_cast<u8>((cfg.padding_size >> 16) & 0xFFu));
            pad.push_back(static_cast<u8>((cfg.padding_size >>  8) & 0xFFu));
            pad.push_back(static_cast<u8>( cfg.padding_size        & 0xFFu));
            pad.resize(4 + cfg.padding_size, 0);
            if (!trailing.empty()) {
                metadata::clear_last_flags(trailing);
            }
            trailing.insert(trailing.end(), pad.begin(), pad.end());
        }

        const bool si_last = trailing.empty();
        u8 hdr[4] = {
            static_cast<u8>((si_last ? 0x80u : 0x00u) | 0x00u),
            0, 0, 34,
        };
        out->write(reinterpret_cast<const char*>(hdr), 4);
        bytes_written += 4;

        streaminfo_pos = out->tellp();

        std::array<u8, 34> body{};
        const u32 bs0 = static_cast<u32>(block_size);
        body[0] = static_cast<u8>((bs0 >> 8) & 0xFFu);
        body[1] = static_cast<u8>( bs0        & 0xFFu);
        body[2] = body[0];
        body[3] = body[1];
        const u32 sr   = static_cast<u32>(sample_rate);
        const u32 chm1 = static_cast<u32>(channels - 1);
        const u32 bpm1 = static_cast<u32>(bits - 1);
        body[10] = static_cast<u8>((sr >> 12) & 0xFFu);
        body[11] = static_cast<u8>((sr >>  4) & 0xFFu);
        body[12] = static_cast<u8>(((sr & 0x0Fu) << 4) |
                                    (chm1 << 1) |
                                    ((bpm1 >> 4) & 0x01u));
        body[13] = static_cast<u8>(((bpm1 & 0x0Fu) << 4));
        out->write(reinterpret_cast<const char*>(body.data()), 34);
        bytes_written += 34;

        if (!trailing.empty()) {
            out->write(reinterpret_cast<const char*>(trailing.data()),
                       static_cast<std::streamsize>(trailing.size()));
            bytes_written += trailing.size();
        }

        try {
            const auto pos = out->tellp();
            if (pos != std::streampos(-1)) {
                out->seekp(pos);
                seekable = (out->tellp() == pos);
            }
        } catch (...) {
            seekable = false;
        }
    }

    // Hashes decoded frames, not raw input, so the
    // STREAMINFO MD5 is correct for both lossless and lossy
    // streaming.  For lossless the two are bit-identical; for
    // lossy this is what verify_flac() expects.
    void update_md5_decoded(const std::vector<u8>& flac,
                            std::size_t audio_start) {
        const int bps_bytes = (bits + 7) / 8;
        std::vector<u8> raw;
        std::size_t pos = audio_start;
        while (pos + 2 <= flac.size()) {
            const std::size_t end = frame::find_frame_end(
                flac.data(), flac.size(), pos, bits);
            if (end == frame::npos) break;
            auto fr = decode::decode_frame(
                std::span<const u8>(flac.data() + pos, end - pos), bits);
            raw.resize(
                fr.samples.size() * static_cast<std::size_t>(bps_bytes));
            u8* dst = raw.data();
            for (i32 s : fr.samples) {
                pcm_common::pack_i32_le(dst, s, bps_bytes);
                dst += bps_bytes;
            }
            md5.update(raw.data(), raw.size());
            pos = end;
        }
    }

    void encode_block(std::span<const i32> block, int block_frames) {
        AudioBuffer mini;
        mini.samples.assign(block.begin(), block.end());
        mini.channels = channels;
        mini.bits_per_sample = bits;
        mini.sample_rate = sample_rate;
        mini.total_frames = static_cast<u64>(block_frames);

        EncoderConfig block_cfg = cfg;
        block_cfg.block_size = block_frames;
        block_cfg.container = EncoderConfig::Container::Native;
        block_cfg.variable_block = false;
        block_cfg.write_padding = false;
        block_cfg.write_seektable = false;
        block_cfg.metadata = std::nullopt;
        block_cfg.frame_number_offset = frame_number;
        block_cfg.threads = 1;

        const auto mini_flac = encode_buffer(mini, block_cfg);
        const std::size_t audio_start = metadata::find_audio_start(mini_flac);
        const std::size_t frame_bytes = mini_flac.size() - audio_start;

        out->write(reinterpret_cast<const char*>(mini_flac.data() + audio_start),
                   static_cast<std::streamsize>(frame_bytes));
        bytes_written += frame_bytes;

        // Commit the *previous* block to min/max tracking.
        if (has_pending_block_) {
            const u32 prev_bs =
                static_cast<u32>(pending_block_frames_);
            if (prev_bs < min_block_size) min_block_size = prev_bs;
            if (prev_bs > max_block_size) max_block_size = prev_bs;
        }
        pending_block_frames_ = block_frames;
        has_pending_block_ = true;
        const u32 fb_u = static_cast<u32>(frame_bytes);
        if (fb_u < min_frame_size) min_frame_size = fb_u;
        if (fb_u > max_frame_size) max_frame_size = fb_u;
        total_samples_written += static_cast<u64>(block_frames);
        frame_number++;
        update_md5_decoded(mini_flac, audio_start);
    }

    void patch_streaminfo() {
        if (!seekable || streaminfo_pos == std::streampos(-1)) return;
        std::streampos saved;
        try {
            saved = out->tellp();
            if (saved == std::streampos(-1)) return;
            out->seekp(streaminfo_pos);
        } catch (...) {
            return;
        }

        std::array<u8, 34> body{};
        // The last pending block was never committed (see
        // encode_block). Count it toward max_block_size for
        // safety, but exclude it from min_block_size: a
        // short final block must not push min below 16.
        if (has_pending_block_) {
            const u32 last_bs =
                static_cast<u32>(pending_block_frames_);
            if (last_bs > max_block_size) max_block_size = last_bs;
            // stream-minblock-rule: the last frame is exempt from
            // min_block_size; a single frame reports the nominal size.
            if (min_block_size == 0xFFFFu) {
                min_block_size = static_cast<u32>(block_size);
            }
            has_pending_block_ = false;
        }
        u32 min_bs = (min_block_size == 0xFFFFu)
            ? static_cast<u32>(block_size) : min_block_size;
        u32 max_bs = (max_block_size == 0)
            ? static_cast<u32>(block_size) : max_block_size;
        if (min_bs < static_cast<u32>(flac::min_block_size))
            min_bs = static_cast<u32>(flac::min_block_size);
        if (max_bs < min_bs) max_bs = min_bs;
        body[0] = static_cast<u8>((min_bs >> 8) & 0xFFu);
        body[1] = static_cast<u8>( min_bs        & 0xFFu);
        body[2] = static_cast<u8>((max_bs >> 8) & 0xFFu);
        body[3] = static_cast<u8>( max_bs        & 0xFFu);
        const u32 min_fs = (min_frame_size == 0xFFFFFFu) ? 0 : min_frame_size;
        const u32 max_fs = max_frame_size;
        body[4] = static_cast<u8>((min_fs >> 16) & 0xFFu);
        body[5] = static_cast<u8>((min_fs >>  8) & 0xFFu);
        body[6] = static_cast<u8>( min_fs        & 0xFFu);
        body[7] = static_cast<u8>((max_fs >> 16) & 0xFFu);
        body[8] = static_cast<u8>((max_fs >>  8) & 0xFFu);
        body[9] = static_cast<u8>( max_fs        & 0xFFu);

        const u32 sr   = static_cast<u32>(sample_rate);
        const u32 chm1 = static_cast<u32>(channels - 1);
        const u32 bpm1 = static_cast<u32>(bits - 1);
        const u64 total = total_samples_written;
        body[10] = static_cast<u8>((sr >> 12) & 0xFFu);
        body[11] = static_cast<u8>((sr >>  4) & 0xFFu);
        body[12] = static_cast<u8>(((sr & 0x0Fu) << 4) |
                                    (chm1 << 1) |
                                    ((bpm1 >> 4) & 0x01u));
        body[13] = static_cast<u8>(((bpm1 & 0x0Fu) << 4) |
                                    ((total >> 32) & 0x0Fu));
        body[14] = static_cast<u8>((total >> 24) & 0xFFu);
        body[15] = static_cast<u8>((total >> 16) & 0xFFu);
        body[16] = static_cast<u8>((total >>  8) & 0xFFu);
        body[17] = static_cast<u8>( total        & 0xFFu);
        std::memcpy(body.data() + 18, md5_digest.data(), 16);

        out->write(reinterpret_cast<const char*>(body.data()), 34);
        out->seekp(saved);
    }
};

StreamingEncoder::StreamingEncoder(std::ostream& out, const EncoderConfig& cfg)
    : impl_(std::make_unique<Impl>()) {
    impl_->out = &out;
    impl_->cfg = cfg;
}

StreamingEncoder::~StreamingEncoder() = default;

void StreamingEncoder::begin(int channels, int bits_per_sample,
                             int sample_rate) {
    begin(channels, bits_per_sample, sample_rate, 0);
}

void StreamingEncoder::begin(int channels, int bits_per_sample,
                             int sample_rate,
                             u64 total_frames_expected) {
    // Hybrid correction is not supported by the streaming encoder:
    // every block would overwrite the same sidecar.
    if (!impl_->cfg.hybrid_correction_path.empty()) {
        throw FormatError(
            "StreamingEncoder: hybrid correction not supported "
            "(use encode_file / encode_buffer instead)");
    }
    if (impl_->cfg.container == EncoderConfig::Container::Ogg) {
        throw FormatError(
            "StreamingEncoder: Ogg container not supported "
            "(use encode_file / encode_buffer instead)");
    }
    if (impl_->begun) throw FlakeError("StreamingEncoder::begin: already begun");
    if (channels < 1 || channels > 8) throw FormatError("invalid channels");
    if (bits_per_sample < 8 || bits_per_sample > 32)
        throw FormatError("invalid bits_per_sample");
    // stream-begin-range: same STREAMINFO limits as encode_buffer.
    if (sample_rate < 1 || sample_rate > 1048575)
        throw FormatError("invalid sample_rate (1..1048575)");
    if (total_frames_expected >= (u64{1} << 36))
        throw FormatError("total_frames exceeds 36-bit field");
    impl_->channels = channels;
    impl_->bits = bits_per_sample;
    impl_->sample_rate = sample_rate;
    impl_->block_size = impl_->cfg.block_size > 0 ? impl_->cfg.block_size : 4096;
    impl_->cfg.block_size = impl_->block_size;
    impl_->total_frames_expected = total_frames_expected;
    impl_->begun = true;
    impl_->write_header();
}

void StreamingEncoder::set_target_latency_frames(int frames) {
    if (impl_->begun) {
        throw FlakeError(
            "StreamingEncoder::set_target_latency_frames: "
            "must be called before begin()");
    }
    if (frames <= 0) return;
    const int cap = std::max(frames, 16);
    if (impl_->block_size > cap) {
        impl_->block_size = cap;
        impl_->cfg.block_size = cap;
    }
}

void StreamingEncoder::push(std::span<const i32> interleaved) {
    if (!impl_->begun)
        throw FlakeError("StreamingEncoder::push: begin() not called");
    if (impl_->finished)
        throw FlakeError("StreamingEncoder::push: already finished");
    const std::size_t ch = static_cast<std::size_t>(impl_->channels);
    if (interleaved.size() % ch != 0)
        throw FormatError("StreamingEncoder::push: not divisible by channels");
    impl_->pending.insert(impl_->pending.end(),
                          interleaved.begin(), interleaved.end());
    const std::size_t block_samples =
        static_cast<std::size_t>(impl_->block_size) * ch;
    // Read cursor instead of per-block erase: erasing the
    // front of a vector is O(tail), which made push() O(N^2)
    // for large pushes. Compact when half the buffer is
    // consumed, so total work is O(N) amortised.
    while (impl_->pending.size() - impl_->pending_read
           >= block_samples) {
        auto block = std::span<const i32>(
            impl_->pending.data() + impl_->pending_read,
            block_samples);
        impl_->encode_block(block, impl_->block_size);
        impl_->pending_read += block_samples;
    }
    if (impl_->pending_read >= block_samples * 4 &&
        impl_->pending_read >= impl_->pending.size() / 2) {
        impl_->pending.erase(
            impl_->pending.begin(),
            impl_->pending.begin() +
                static_cast<std::ptrdiff_t>(impl_->pending_read));
        impl_->pending_read = 0;
    }
}

void StreamingEncoder::push(const AudioBuffer& audio) {
    if (!impl_->begun) {
        begin(audio.channels, audio.bits_per_sample, audio.sample_rate);
    }
    push(std::span<const i32>(audio.samples));
}

void StreamingEncoder::finish() {
    if (!impl_->begun)
        throw FlakeError("StreamingEncoder::finish: begin() not called");
    if (impl_->finished) return;
    impl_->finished = true;
    const std::size_t ch = static_cast<std::size_t>(impl_->channels);
    const std::size_t remaining =
        impl_->pending.size() - impl_->pending_read;
    if (remaining >= ch) {
        const std::size_t n_frames = remaining / ch;
        auto block = std::span<const i32>(
            impl_->pending.data() + impl_->pending_read,
            n_frames * ch);
        impl_->encode_block(block, static_cast<int>(n_frames));
    } else if (remaining != 0) {
        // Incomplete frame (fewer samples than channels).
        // Silently dropping it would lose audio; fail loudly.
        throw FormatError(
            "StreamingEncoder::finish: incomplete frame "
            "(fewer samples than channels)");
    }
    impl_->pending.clear();
    impl_->pending_read = 0;
    impl_->md5_digest = impl_->md5.finalize();
    impl_->patch_streaminfo();
    impl_->out->flush();
}

void StreamingEncoder::flush_partial() {
    if (!impl_->begun) {
        throw FlakeError(
            "StreamingEncoder::flush_partial: begin() not called");
    }
    if (impl_->finished) {
        throw FlakeError(
            "StreamingEncoder::flush_partial: already finished");
    }
    const std::size_t ch = static_cast<std::size_t>(impl_->channels);
    const std::size_t remaining =
        impl_->pending.size() - impl_->pending_read;
    if (remaining < ch) return;
    const std::size_t n_frames = remaining / ch;
    // RFC 9639: only the final frame may be shorter than
    // min_block_size. A mid-stream flush of < 16 frames would
    // produce a non-conformant frame; keep samples buffered.
    if (n_frames < static_cast<std::size_t>(flac::min_block_size))
        return;
    auto block = std::span<const i32>(
        impl_->pending.data() + impl_->pending_read,
        n_frames * ch);
    impl_->encode_block(block, static_cast<int>(n_frames));
    impl_->pending_read += n_frames * ch;
    if (impl_->pending_read >= impl_->pending.size() / 2) {
        impl_->pending.erase(
            impl_->pending.begin(),
            impl_->pending.begin() +
                static_cast<std::ptrdiff_t>(impl_->pending_read));
        impl_->pending_read = 0;
    }
}

bool StreamingEncoder::drained() const {
    return impl_->pending.size() == impl_->pending_read;
}

std::size_t StreamingEncoder::bytes_written() const {
    return impl_->bytes_written;
}

std::string StreamingEncoder::md5_hex() const {
    return Md5::to_hex(impl_->md5_digest);
}

std::size_t StreamingEncoder::frames_written() const noexcept {
    return static_cast<std::size_t>(impl_->total_samples_written);
}

u64 StreamingEncoder::samples_written() const noexcept {
    return impl_->total_samples_written;
}

std::size_t StreamingEncoder::frames_emitted() const noexcept {
    return static_cast<std::size_t>(impl_->frame_number);
}

u64 StreamingEncoder::total_frames() const noexcept {
    return impl_->total_frames_expected;
}

double StreamingEncoder::progress() const noexcept {
    if (impl_->total_frames_expected == 0) return -1.0;
    return static_cast<double>(impl_->total_samples_written) /
           static_cast<double>(impl_->total_frames_expected);
}

EncodeStats encode_streaming(std::ostream& out, const AudioBuffer& audio,
                              const EncoderConfig& cfg) {
    const auto t0 = std::chrono::steady_clock::now();
    StreamingEncoder enc(out, cfg);
    enc.begin(audio.channels, audio.bits_per_sample, audio.sample_rate,
              audio.total_frames);
    enc.push(std::span<const i32>(audio.samples.data(), audio.samples.size()));
    enc.finish();
    if (cfg.progress) {
        cfg.progress(enc.bytes_written(),
                     enc.samples_written(),
                     enc.total_frames());
    }
    const auto t1 = std::chrono::steady_clock::now();
    EncodeStats stats;
    stats.input_samples = audio.total_frames;
    stats.output_bytes  = enc.bytes_written();
    stats.elapsed_seconds =
        std::chrono::duration<double>(t1 - t0).count();
    const double raw = static_cast<double>(audio.total_frames) *
                       static_cast<double>(audio.channels) *
                       static_cast<double>((audio.bits_per_sample + 7) / 8);
    stats.compression_ratio =
        (stats.output_bytes > 0 && raw > 0)
            ? raw / static_cast<double>(stats.output_bytes) : 0.0;
    stats.md5 = enc.md5_hex();
    return stats;
}

EncodeStats encode_file_streaming(const std::filesystem::path& input,
                                  const std::filesystem::path& output,
                                  const EncoderConfig& cfg) {
    const auto t0 = std::chrono::steady_clock::now();
    auto reader = pcm::open(input);
    const auto info = reader->info();
    const std::size_t ch = static_cast<std::size_t>(info.channels);
    const std::size_t block_frames = cfg.block_size > 0
        ? static_cast<std::size_t>(cfg.block_size) : 4096u;
    std::vector<i32> chunk(ch * block_frames);
    EncodeStats stats;
    std::string md5;
    u64 bytes_written = 0;
    // Reuse io::atomic_write_stream: tmp + fsync + rename live in one place.
    io::atomic_write_stream(output, [&](std::ostream& out) {
        StreamingEncoder enc(out, cfg);
        enc.begin(info.channels, info.bits_per_sample, info.sample_rate,
                  info.total_frames);
        std::size_t got;
        while ((got = reader->read_frames(chunk, block_frames)) > 0) {
            enc.push(std::span<const i32>(chunk.data(), got * ch));
            if (cfg.progress)
                cfg.progress(enc.bytes_written(),
                    enc.samples_written(), enc.total_frames());
        }
        enc.finish();
        if (cfg.progress)
            cfg.progress(enc.bytes_written(),
                enc.samples_written(), enc.total_frames());
        md5 = enc.md5_hex();
        bytes_written = enc.bytes_written();
    });
    stats.input_samples = info.total_frames;
    stats.output_bytes  = bytes_written;
    stats.md5           = md5;
    const double raw = static_cast<double>(info.total_frames) *
        static_cast<double>(info.channels) *
        static_cast<double>((info.bits_per_sample + 7) / 8);
    stats.compression_ratio = (bytes_written > 0 && raw > 0)
        ? raw / static_cast<double>(bytes_written) : 0.0;
    stats.elapsed_seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - t0).count();
    if (cfg.verify && !verify_flac(output))
        throw FlakeError("encode_file_streaming: verification failed");
    return stats;
}

// AU / Wave64 readers. Both containers are already supported by
// probe_pcm (pcm_header::parse_au / parse_wave64); read_pcm lagged
// behind, so --dry-run reported success but a real encode threw
// "unknown container". These helpers close the gap.
namespace {

AudioBuffer read_au_span(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_au(*src);
    const std::size_t avail = (hdr.pcm_offset <= data.size())
        ? data.size() - hdr.pcm_offset : 0;
    // AU "data_size == 0xFFFFFFFF" means unknown; parse_au signals
    // that by reporting pcm_size == 0. Treat it as "read to EOF".
    const std::size_t pcm_size = (hdr.pcm_size == 0)
        ? avail : std::min(hdr.pcm_size, avail);
    const std::size_t ch = static_cast<std::size_t>(hdr.channels);
    const std::size_t cb =
        static_cast<std::size_t>(hdr.container_bits) / 8u;
    if (cb == 0 || ch == 0) return {};
    const std::size_t frame_bytes = cb * ch;
    const std::size_t total_frames = pcm_size / frame_bytes;

    AudioBuffer out;
    out.channels        = hdr.channels;
    out.bits_per_sample = hdr.container_bits;
    out.sample_rate     = hdr.sample_rate;
    out.total_frames    = total_frames;
    out.samples = pcm_common::decode_frames(
        data.subspan(hdr.pcm_offset,
                     std::min(pcm_size,
                              data.size() - hdr.pcm_offset)),
        hdr.channels, hdr.container_bits, hdr.container_bits,
        hdr.big_endian, hdr.signed_8bit, total_frames);
    return out;
}

AudioBuffer read_wave64_span(std::span<const u8> data) {
    auto src = pcm_header::make_span_source(data);
    const auto hdr = pcm_header::parse_wave64(*src);
    const std::size_t avail = (hdr.pcm_offset <= data.size())
        ? data.size() - hdr.pcm_offset : 0;
    const std::size_t pcm_size = std::min(hdr.pcm_size, avail);
    const std::size_t ch = static_cast<std::size_t>(hdr.channels);
    const std::size_t cb =
        static_cast<std::size_t>(hdr.container_bits) / 8u;
    const int shift = hdr.container_bits - hdr.valid_bits;
    if (cb == 0 || ch == 0) return {};
    const std::size_t frame_bytes = cb * ch;
    const std::size_t total_frames = pcm_size / frame_bytes;

    AudioBuffer out;
    out.channels        = hdr.channels;
    out.bits_per_sample = hdr.valid_bits;
    out.sample_rate     = hdr.sample_rate;
    out.total_frames    = total_frames;
    out.samples = pcm_common::decode_frames(
        data.subspan(hdr.pcm_offset,
                     std::min(pcm_size,
                              data.size() - hdr.pcm_offset)),
        hdr.channels, hdr.container_bits, hdr.valid_bits,
        /*big_endian=*/false, /*signed_8bit=*/false,
        total_frames);
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// read_pcm — auto-detect container
// ---------------------------------------------------------------------------
// Consolidated read_pcm: one span-based implementation covers WAV,
// AIFF, CAF, AU, Wave64 and intermediate (WaxFlow-style) formats.
// Path and Source overloads are thin wrappers. Also fixes the
// historical gap where the span-based overload did not recognise
// AU (.snd) or Wave64 signatures.

AudioBuffer read_pcm(std::span<const u8> data, std::string_view hint) {
    if (data.size() < 4) {
        throw FormatError("read_pcm: too small");
    }
    if (std::memcmp(data.data(), "RIFF", 4) == 0
        || std::memcmp(data.data(), "RF64", 4) == 0
        || std::memcmp(data.data(), "BW64", 4) == 0) {
        return read_wav(data);
    }
    if (std::memcmp(data.data(), "FORM", 4) == 0) {
        return aiff::read_aiff(data);
    }
    if (std::memcmp(data.data(), "caff", 4) == 0) {
        return caf::read_caf(data);
    }
    if (std::memcmp(data.data(), ".snd", 4) == 0) {
        return read_au_span(data);
    }
    if (data.size() >= 16
        && std::memcmp(data.data(), "riff", 4) == 0
        && data[8] == 0x2E && data[9] == 0x91) {
        return read_wave64_span(data);
    }
    const auto fmt = flakepp::intermediate::detect(data, hint);
    if (fmt != flakepp::intermediate::Format::Unknown) {
        return flakepp::intermediate::decode(data);
    }
    throw FormatError("read_pcm: unknown container");
}

AudioBuffer read_pcm(std::span<const u8> data) {
    return read_pcm(data, {});
}

AudioBuffer read_pcm(const std::filesystem::path& path,
                     std::string_view hint) {
    const auto data = io::read_all(path);
    std::string_view effective_hint = hint;
    std::string ext_holder;
    if (effective_hint.empty()) {
        ext_holder     = path.extension().string();
        effective_hint = ext_holder;
    }
    return read_pcm(
        std::span<const u8>(data.data(), data.size()), effective_hint);
}

AudioBuffer read_pcm(const std::filesystem::path& path) {
    return read_pcm(path, {});
}

AudioBuffer read_pcm(flakepp::io::Source& src) {
    const auto data = io::drain(src);
    return read_pcm(std::span<const u8>(data.data(), data.size()));
}
} // namespace flakepp::encode