// Flake++ — intermediate/dsd.cpp
// Native DSD (DSF / DFF) decoder → PCM.
// DSF: "DSD " chunk + "fmt " (52 B) + "data" (channel-interleaved
//      4096-byte blocks per channel).
// DFF: FRM8/FVER/PROP(FS,CHNL,CMPR)/DSD; data is byte-interleaved.
// PCM: 32-tap FIR decimator from DSD64 (2.8224 MHz) → 44.1 kHz
//      (64:1), 24-bit output.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/dsd.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/multichannel.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/core.hpp"
#include "flakepp/detmath.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::dsd {
namespace {

// Byte I/O delegated to flakepp::bytes (single source of truth).
using flakepp::bytes::rd_le32;
using flakepp::bytes::rd_le64;
using flakepp::bytes::rd_be64;

// Decimation and FIR size are computed per file from the DSD
// sample rate: output is always 44.1 kHz. DSD64 -> decim=64,
// DSD128 -> 128, DSD256 -> 256, DSD512 -> 512. 8 taps per unit
// of decimation gives ~92 dB stopband with Blackman-Harris.
constexpr int kOutputRateHz = 44100;

inline int decim_for_rate(u32 dsd_rate_hz) {
    if (dsd_rate_hz == 0) return 64;
    const u32 d = dsd_rate_hz / kOutputRateHz;
    if (d < 32)   return 32;
    if (d > 1024) return 1024;
    return static_cast<int>(d);
}

inline int fir_taps_for_decim(int decim) {
    if (decim < 64)  return 256;
    if (decim > 512) return 4096;
    return 8 * decim;
}   // 128 taps/side, ~92 dB stopband
constexpr int kFirShift = 15;    // integer coefficient scale (2^15)

// Windowed-sinc FIR lowpass at the output Nyquist (fs_in / 128),
// with a 4-term Blackman-Harris window (~92 dB stopband). The
// coefficients are computed once, thread-safely, on first use.
// This replaces the previous 32-tap FIR (which gave ~30 dB
// stopband — far too little for DSD's 1-bit noise shaping).
// Coefficients cached per decimation ratio. The map is
// mutated only under the mutex; readers get a stable reference
// to a vector whose lifetime spans the program.
const std::vector<i32>& fir_coefficients(int decim) {
    static std::mutex mtx;
    static std::map<int, std::vector<i32>> cache;
    std::lock_guard<std::mutex> lk(mtx);
    auto it = cache.find(decim);
    if (it != cache.end()) return it->second;

    const int taps = fir_taps_for_decim(decim);
    std::vector<i32> c(static_cast<std::size_t>(taps));
    constexpr double kPi = 3.14159265358979323846;
    const double fc = 1.0 / (2.0 * static_cast<double>(decim));
    auto bh = [](double x) {
        return 0.35875
             - 0.48829 * detmath::cos(2.0 * kPi * x)
             + 0.14128 * detmath::cos(4.0 * kPi * x)
             - 0.01168 * detmath::cos(6.0 * kPi * x);
    };
    double sum = 0.0;
    for (int k = 0; k < taps; ++k) {
        const double t = static_cast<double>(k) - (taps - 1) / 2.0;
        const double arg = 2.0 * fc * t;
        const double sinc = (std::fabs(arg) < 1e-12)
            ? 1.0
            : detmath::sin(kPi * arg) / (kPi * arg);
        const double w = bh(static_cast<double>(k) / (taps - 1));
        const double h = 2.0 * fc * sinc * w;
        sum += h;
        c[static_cast<std::size_t>(k)] =
            static_cast<i32>(std::lround(h * (1 << 15)));
    }
    const double scale = static_cast<double>(1 << 15) / sum;
    for (auto& v : c) v = static_cast<i32>(std::lround(v * scale));
    auto [it2, ok] = cache.emplace(decim, std::move(c));
    (void)ok;
    return it2->second;
}

std::vector<i32> decimate_1bit_to_pcm(const std::vector<u8>& dsd_bits,
                                       int decim) {
    std::vector<i32> out;
    const std::size_t n = dsd_bits.size() * 8;
    const int taps = fir_taps_for_decim(decim);
    if (n < static_cast<std::size_t>(taps)) return out;
    out.reserve((n - static_cast<std::size_t>(taps)) /
                static_cast<std::size_t>(decim) + 1);
    const auto& fir = fir_coefficients(decim);
    const std::size_t tapsz = static_cast<std::size_t>(taps);
    const std::size_t decz  = static_cast<std::size_t>(decim);
    for (std::size_t i = tapsz - 1; i < n; i += decz) {
        i64 sum = 0;
        for (std::size_t k = 0; k < tapsz; ++k) {
            const std::size_t bitpos = i - (tapsz - 1) + k;
            const int b = (dsd_bits[bitpos >> 3]
                          >> (7 - (bitpos & 7))) & 1;
            sum += static_cast<i64>(b ? +1 : -1) *
                   static_cast<i64>(fir[k]);
        }
        const i64 pcm = sum * (1 << 7);
        out.push_back(static_cast<i32>(
            std::clamp<i64>(pcm, -(1 << 23), (1 << 23) - 1)));
    }
    return out;
}

encode::AudioBuffer decode_dsf(std::span<const u8> d) {
    if (d.size() < 28 + 52 + 12) throw FormatError("dsd: DSF too small");
    if (std::memcmp(d.data(), "DSD ", 4) != 0)
        throw FormatError("dsd: missing DSF 'DSD ' chunk");
    if (std::memcmp(d.data() + 28, "fmt ", 4) != 0)
        throw FormatError("dsd: missing DSF 'fmt ' chunk");
    const u64 fmt_size = rd_le64(d.data() + 32);
    if (fmt_size < 52) throw FormatError("dsd: DSF 'fmt ' too small");
    const u8* f = d.data() + 28 + 12;
    const u32 channel_type   = rd_le32(f + 0);
    const u32 channel_num    = rd_le32(f + 4);
    const u32 sampling_freq  = rd_le32(f + 8);
    const u32 bits_per_sample= rd_le32(f + 12);
    const u32 block_size     = rd_le32(f + 24);
    if (channel_type != 1 && channel_type != 2)
        throw FormatError("dsd: DSF unsupported channel type");
    if (channel_num < 1 || channel_num > 6)
        throw FormatError("dsd: DSF unsupported channel count");
    if (bits_per_sample != 1 && bits_per_sample != 8)
        throw FormatError("dsd: DSF unsupported bits per sample");
    if (block_size == 0 || block_size > (1u << 20))
        throw FormatError("dsd: DSF invalid block size");

    std::size_t pos = 28 + static_cast<std::size_t>(fmt_size);
    if (pos + 12 > d.size()) throw FormatError("dsd: DSF missing data chunk");
    if (std::memcmp(d.data() + pos, "data", 4) != 0)
        throw FormatError("dsd: DSF missing 'data' chunk");
    const u64 data_size = rd_le64(d.data() + pos + 4);
    pos += 12;
    if (pos + data_size > d.size()) throw FormatError("dsd: DSF truncated");

    std::vector<std::vector<u8>> per_ch(channel_num);
    const std::size_t blocks = static_cast<std::size_t>(
        data_size / (static_cast<u64>(block_size) * channel_num));
    for (std::size_t b = 0; b < blocks; ++b) {
        for (u32 c = 0; c < channel_num; ++c) {
            const u8* p = d.data() + pos
                + (b * channel_num + c) * block_size;
            per_ch[c].insert(per_ch[c].end(), p, p + block_size);
        }
    }

    std::vector<std::vector<i32>> pcm(channel_num);
    std::size_t max_len = 0;
    for (u32 c = 0; c < channel_num; ++c) {
        const int d64 = decim_for_rate(sampling_freq);
        pcm[c] = decimate_1bit_to_pcm(per_ch[c], d64);
        max_len = std::max(max_len, pcm[c].size());
    }
    // Pad shorter channels to max_len before assembling; the
    // historical behaviour was zero-fill.
    for (auto& pl : pcm) pl.resize(max_len, 0);
    const u32 mask =
        multichannel::default_mask_for_channels(
            static_cast<int>(channel_num));
    return encode::planar_to_interleaved(
        multichannel::assemble_planar(std::move(pcm), 24,
                                       kOutputRateHz, mask));
}

encode::AudioBuffer decode_dff(std::span<const u8> d) {
    if (d.size() < 16) throw FormatError("dsd: DFF too small");
    if (std::memcmp(d.data(), "FRM8", 4) != 0)
        throw FormatError("dsd: missing DFF 'FRM8' header");
    if (std::memcmp(d.data() + 12, "DSD ", 4) != 0)
        throw FormatError("dsd: DFF form type is not 'DSD '");

    u32 channels = 0, sample_rate = 0;
    std::size_t data_off = 0, data_len = 0;
    std::size_t pos = 16;
    while (pos + 12 <= d.size()) {
        char ck[5] = {0};
        std::memcpy(ck, d.data() + pos, 4);
        const u64 sz = rd_be64(d.data() + pos + 4);
        if (pos + 12 + sz > d.size()) break;
        if (std::memcmp(ck, "PROP", 4) == 0) {
            std::size_t pp = pos + 12 + 4;
            const std::size_t ppe = pos + 12 + static_cast<std::size_t>(sz);
            while (pp + 12 <= ppe) {
                char sub[5] = {0};
                std::memcpy(sub, d.data() + pp, 4);
                const u64 ssz = rd_be64(d.data() + pp + 4);
                if (std::memcmp(sub, "FS  ", 4) == 0 && ssz >= 4)
                    sample_rate = (u32(d[pp + 12]) << 24) | (u32(d[pp + 13]) << 16)
                                | (u32(d[pp + 14]) << 8)  |  u32(d[pp + 15]);
                else if (std::memcmp(sub, "CHNL", 4) == 0 && ssz >= 2)
                    channels = (u32(d[pp + 12]) << 8) | u32(d[pp + 13]);
                pp += 12 + static_cast<std::size_t>((ssz + 1) & ~1ull);
            }
        } else if (std::memcmp(ck, "DSD ", 4) == 0) {
            data_off = pos + 12;
            data_len = static_cast<std::size_t>(sz);
        }
        pos += 12 + static_cast<std::size_t>((sz + 1) & ~1ull);
    }
    if (channels == 0 || sample_rate == 0 || data_len == 0)
        throw FormatError("dsd: DFF missing PROP/DSD chunks");

    std::vector<std::vector<u8>> per_ch(channels);
    for (std::size_t i = 0; i < data_len; ++i)
        per_ch[i % channels].push_back(d[data_off + i]);

    std::vector<std::vector<i32>> pcm(channels);
    std::size_t max_len = 0;
    for (u32 c = 0; c < channels; ++c) {
        const int d64 = decim_for_rate(sample_rate);
        pcm[c] = decimate_1bit_to_pcm(per_ch[c], d64);
        max_len = std::max(max_len, pcm[c].size());
    }
    for (auto& pl : pcm) pl.resize(max_len, 0);
    const u32 mask =
        multichannel::default_mask_for_channels(
            static_cast<int>(channels));
    return encode::planar_to_interleaved(
        multichannel::assemble_planar(std::move(pcm), 24,
                                       kOutputRateHz, mask));
}

// ------------------------------------------------------------------
// Header-only probes: parse chunk headers, do NOT touch the
// 1-bit DSD payload. Total PCM frames = (bits_per_channel - 32)
// / 64 rounded up — matches decimate_1bit_to_pcm() exactly.
// ------------------------------------------------------------------
encode::AudioBuffer probe_dsf(std::span<const u8> d) {
    if (d.size() < 28 + 52 + 12)
        throw FormatError("dsd: DSF too small");
    if (std::memcmp(d.data(), "DSD ", 4) != 0)
        throw FormatError("dsd: missing DSF 'DSD ' chunk");
    if (std::memcmp(d.data() + 28, "fmt ", 4) != 0)
        throw FormatError("dsd: missing DSF 'fmt ' chunk");
    const u64 fmt_size = rd_le64(d.data() + 32);
    if (fmt_size < 52 || fmt_size > d.size() - 28 - 12)
        throw FormatError("dsd: DSF 'fmt ' size out of range");
    const u8* f = d.data() + 28 + 12;
    const u32 channel_num  = rd_le32(f + 4);
    const u32 sampling_freq = rd_le32(f + 8);
    const u32 block_size   = rd_le32(f + 24);
    if (channel_num < 1 || channel_num > 6)
        throw FormatError("dsd: DSF unsupported channel count");
    if (block_size == 0 || block_size > (1u << 20))
        throw FormatError("dsd: DSF invalid block size");

    const std::size_t pos = 28 + static_cast<std::size_t>(fmt_size);
    if (pos + 12 > d.size())
        throw FormatError("dsd: DSF missing data chunk");
    if (std::memcmp(d.data() + pos, "data", 4) != 0)
        throw FormatError("dsd: DSF missing 'data' chunk");
    const u64 data_size = rd_le64(d.data() + pos + 4);

    const u64 blocks =
        data_size / (static_cast<u64>(block_size) * channel_num);
    const u64 per_ch_bits = blocks * block_size * 8;
    const int decim = decim_for_rate(sampling_freq);
    const int taps  = fir_taps_for_decim(decim);
    const u64 total_frames =
        (per_ch_bits >= static_cast<u64>(taps))
        ? ((per_ch_bits - static_cast<u64>(taps)) /
           static_cast<u64>(decim) + 1)
        : 0;

    encode::AudioBuffer out;
    out.channels        = static_cast<int>(channel_num);
    out.bits_per_sample = 24;
    out.sample_rate     = kOutputRateHz;
    out.total_frames    = total_frames;
    return out;
}

encode::AudioBuffer probe_dff(std::span<const u8> d) {
    if (d.size() < 16)
        throw FormatError("dsd: DFF too small");
    if (std::memcmp(d.data(), "FRM8", 4) != 0)
        throw FormatError("dsd: missing DFF 'FRM8' header");
    if (std::memcmp(d.data() + 12, "DSD ", 4) != 0)
        throw FormatError("dsd: DFF form type is not 'DSD '");

    u32 channels = 0, sample_rate = 0;
    std::size_t data_len = 0;
    bool found_dsd = false;

    std::size_t pos = 16;
    while (pos + 12 <= d.size()) {
        char ck[5] = {0};
        std::memcpy(ck, d.data() + pos, 4);
        const u64 sz = rd_be64(d.data() + pos + 4);
        const bool is_dsd = (std::memcmp(ck, "DSD ", 4) == 0);
        if (!is_dsd && (sz > d.size() || pos + 12 + sz > d.size()))
            break;
        if (std::memcmp(ck, "PROP", 4) == 0) {
            const std::size_t ppe = pos + 12 + static_cast<std::size_t>(sz);
            std::size_t pp = pos + 12 + 4;
            while (pp + 12 <= ppe) {
                char sub[5] = {0};
                std::memcpy(sub, d.data() + pp, 4);
                const u64 ssz = rd_be64(d.data() + pp + 4);
                if (pp + 12 + ssz > d.size()) break;
                if (std::memcmp(sub, "FS  ", 4) == 0 && ssz >= 4) {
                    sample_rate = (u32(d[pp + 12]) << 24)
                                | (u32(d[pp + 13]) << 16)
                                | (u32(d[pp + 14]) << 8)
                                |  u32(d[pp + 15]);
                } else if (std::memcmp(sub, "CHNL", 4) == 0 && ssz >= 2) {
                    channels = (u32(d[pp + 12]) << 8) | u32(d[pp + 13]);
                }
                pp += 12 + static_cast<std::size_t>((ssz + 1) & ~1ull);
            }
        } else if (is_dsd) {
            data_len = static_cast<std::size_t>(sz);
            found_dsd = true;
            break;
        }
        pos += 12 + static_cast<std::size_t>((sz + 1) & ~1ull);
    }

    if (channels == 0 || sample_rate == 0 || !found_dsd)
        throw FormatError("dsd: DFF missing PROP/DSD chunks");

    const std::size_t per_ch_bits = (data_len / channels) * 8;
    const int decim = decim_for_rate(sample_rate);
    const int taps  = fir_taps_for_decim(decim);
    const std::size_t total_frames =
        (per_ch_bits >= static_cast<std::size_t>(taps))
        ? ((per_ch_bits - static_cast<std::size_t>(taps)) /
           static_cast<std::size_t>(decim) + 1)
        : 0;

    encode::AudioBuffer out;
    out.channels        = static_cast<int>(channels);
    out.bits_per_sample = 24;
    out.sample_rate     = kOutputRateHz;
    out.total_frames    = total_frames;
    return out;
}

} // namespace

Container detect_container(std::span<const u8> head) {
    if (head.size() < 4) return Container::Unknown;
    if (std::memcmp(head.data(), "DSD ", 4) == 0) return Container::Dsf;
    if (std::memcmp(head.data(), "FRM8", 4) == 0) return Container::Dff;
    return Container::Unknown;
}

encode::AudioBuffer decode(std::span<const u8> data) {
    switch (detect_container(data)) {
        case Container::Dsf: return decode_dsf(data);
        case Container::Dff: return decode_dff(data);
        default: break;
    }
    throw FormatError("dsd: unrecognised container (expected DSF or DFF)");
}


// Probe falls back to full decode: header-only parsing would
// require walking MP4 atoms / ASF objects / DSD chunk trees.
// Still useful: samples are dropped so peak memory is bounded.
encode::AudioBuffer probe(std::span<const u8> data) {
    switch (detect_container(data)) {
        case Container::Dsf: return probe_dsf(data);
        case Container::Dff: return probe_dff(data);
        default: break;
    }
    throw FormatError("dsd: unrecognised container (expected DSF or DFF)");
}


// ---------------------------------------------------------------------------
// DsfBlockDecoder — per-block decoder.
// ---------------------------------------------------------------------------

// Stateful 1-bit → PCM decimator. Keeps the last (taps-1) bits of the
// previous block so each new block only re-computes the newly-arrived
// samples. Replaces the previous O(n²) re-decode over the accumulated
// buffer in DsfBlockDecoder.
class DsdFirState {
public:
    void configure(int decim) {
        decim_ = std::max(1, decim);
        taps_  = fir_taps_for_decim(decim_);
        fir_   = fir_coefficients(decim_);
        history_.clear();
        history_bits_ = 0;
        next_output_  = 0;
    }

    std::vector<i32> process(std::span<const u8> new_bytes) {
        std::vector<u8> combined = history_;
        combined.insert(combined.end(),
                        new_bytes.begin(), new_bytes.end());
        const std::size_t combined_bits = combined.size() * 8;
        const std::size_t hist_bits_before = history_bits_;

        std::vector<i32> out;
        if (combined_bits >= static_cast<std::size_t>(taps_)) {
            out.reserve((combined_bits - static_cast<std::size_t>(taps_))
                        / static_cast<std::size_t>(decim_) + 1);
        }
        while (next_output_ + static_cast<std::size_t>(taps_)
               <= combined_bits) {
            i64 sum = 0;
            for (int k = 0; k < taps_; ++k) {
                const std::size_t bitpos =
                    next_output_ + static_cast<std::size_t>(k);
                const int b = (combined[bitpos >> 3]
                               >> (7 - (bitpos & 7))) & 1;
                sum += static_cast<i64>(b ? +1 : -1)
                     * static_cast<i64>(fir_[static_cast<std::size_t>(k)]);
            }
            const i64 pcm = sum * (1 << 7);
            out.push_back(static_cast<i32>(std::clamp<i64>(
                pcm, -(1 << 23), (1 << 23) - 1)));
            next_output_ += static_cast<std::size_t>(decim_);
        }

        // Сколько бит сохранить: max(taps-1, decim) — этого достаточно,
        // чтобы следующая позиция next_output_ оставалась валидной.
        const std::size_t keep_bits = std::max<std::size_t>(
            static_cast<std::size_t>(taps_ - 1),
            static_cast<std::size_t>(decim_));
        if (combined_bits > keep_bits) {
            const std::size_t start_bit = combined_bits - keep_bits;
            const std::size_t start_byte = start_bit / 8;
            history_.assign(combined.begin() + start_byte,
                            combined.end());
            history_bits_ = history_.size() * 8;
            next_output_ -= start_byte * 8; // byte-aligned history start
        } else {
            history_ = combined;
            history_bits_ = combined_bits;
        }
        (void)hist_bits_before;
        return out;
    }

    void reset() {
        history_.clear();
        history_bits_ = 0;
        next_output_  = 0;
    }

private:
    int              decim_ = 64;
    int              taps_  = 512;
    std::vector<i32> fir_;
    std::vector<u8>  history_;
    std::size_t      history_bits_ = 0;
    std::size_t      next_output_  = 0;
};


// Use DsdFirState so each block only re-decimates its own bytes.
struct DsfBlockDecoder::Impl {
    int channels      = 0;
    int block_size    = 0;
    u32 sampling_freq = 0;
    std::vector<DsdFirState> fir_state;
};

DsfBlockDecoder::DsfBlockDecoder() : impl_(std::make_unique<Impl>()) {}
DsfBlockDecoder::~DsfBlockDecoder() = default;

void DsfBlockDecoder::configure(int channels, int block_size, u32 freq) {
    impl_->channels      = channels;
    impl_->block_size    = block_size;
    impl_->sampling_freq = freq;
    const int decim      = decim_for_rate(freq);
    impl_->fir_state.assign(static_cast<std::size_t>(channels),
                            DsdFirState{});
    for (auto& s : impl_->fir_state) s.configure(decim);
}

encode::AudioBuffer DsfBlockDecoder::decode_block(
    std::span<const u8> block) {
    if (impl_->channels <= 0 || impl_->block_size <= 0) {
        throw FormatError("dsd: DsfBlockDecoder not configured");
    }
    const std::size_t expected = static_cast<std::size_t>(
        impl_->block_size) * static_cast<std::size_t>(impl_->channels);
    if (block.size() != expected) {
        throw FormatError("dsd: block size mismatch");
    }
    std::vector<std::vector<i32>> fresh(
        static_cast<std::size_t>(impl_->channels));
    std::size_t max_frames = 0;
    for (int c = 0; c < impl_->channels; ++c) {
        const std::span<const u8> channel_bytes(
            block.data() + static_cast<std::ptrdiff_t>(
                static_cast<std::size_t>(c) * impl_->block_size),
            static_cast<std::size_t>(impl_->block_size));
        fresh[static_cast<std::size_t>(c)] =
            impl_->fir_state[static_cast<std::size_t>(c)]
                .process(channel_bytes);
        max_frames = std::max(
            max_frames, fresh[static_cast<std::size_t>(c)].size());
    }
    encode::AudioBuffer buf;
    buf.channels        = impl_->channels;
    buf.bits_per_sample = 24;
    buf.sample_rate     = kOutputRateHz;
    buf.total_frames    = max_frames;
    buf.samples.assign(
        max_frames * static_cast<std::size_t>(impl_->channels), 0);
    for (std::size_t i = 0; i < max_frames; ++i) {
        for (int c = 0; c < impl_->channels; ++c) {
            const auto& src = fresh[static_cast<std::size_t>(c)];
            buf.samples[i * static_cast<std::size_t>(impl_->channels)
                        + static_cast<std::size_t>(c)] =
                i < src.size() ? src[i] : 0;
        }
    }
    return buf;
}

void DsfBlockDecoder::reset() {
    for (auto& s : impl_->fir_state) s.reset();
}
} // namespace flakepp::intermediate::dsd