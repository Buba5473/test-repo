// Flake++ — bonk.cpp
// Native Bonk decoder. Reimplementation from Paul Harrison's bonk.cc
// (GPLv2+, 2001). No code copied; algorithm ported from the
// published source. See NOTICE.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/bonk.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/core.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace flakepp::intermediate::bonk {

namespace {

constexpr int kLatticeShift  = 10;
constexpr int kSampleShift   = 4;
constexpr int kLatticeFactor = 1 << kLatticeShift;
constexpr int kSampleFactor  = 1 << kSampleShift;
constexpr int kMaxTap        = 2048;
constexpr int kAdaptLevel    = 8;

inline int round_div(int a, int b) {
    return a < 0 ? -((-a + b / 2) / b) : (a + b / 2) / b;
}

inline int shift_down(int a, int b) {
    return (a >> b) + (a < 0 ? 1 : 0);
}

inline int round_shift(int a, int b) {
    return (a + (1 << (b - 1))) >> b;
}

const std::array<int, kMaxTap>& tap_quant() {
    static const std::array<int, kMaxTap> t = []() {
        std::array<int, kMaxTap> r{};
        for (int i = 0; i < kMaxTap; ++i) {
            r[static_cast<std::size_t>(i)] =
                static_cast<int>(std::sqrt(static_cast<double>(i + 1)));
        }
        return r;
    }();
    return t;
}

// API-HOOK: local BitReader — интерфейс read_bit/read_uint_max отличается от LsbReaderBase
// FLAKEPP_REFACTOR:bonk_bitreader_hook
class BitReader {
public:
    BitReader(std::span<const u8> d, std::size_t pos)
        : d_(d), byte_pos_(pos) {}

    int read_bit() {
        if (byte_pos_ >= d_.size())
            throw FormatError("bonk: bitstream ended");
        const int bit = (d_[byte_pos_] >> bit_no_) & 1;
        if (++bit_no_ == 8) { bit_no_ = 0; ++byte_pos_; }
        return bit;
    }

    u32 read_uint(int n) {
        u32 v = 0;
        for (int i = 0; i < n; ++i) {
            v |= static_cast<u32>(read_bit()) << static_cast<unsigned>(i);
        }
        return v;
    }

    u32 read_uint_max(int max) {
        if (!max) return 0;
        int bits = bits_to_store(static_cast<u32>(max));
        u32 value = 0;
        for (int i = 0; i < bits - 1; ++i) {
            if (read_bit()) value += 1u << static_cast<unsigned>(i);
        }
        if ((value | (1u << static_cast<unsigned>(bits - 1)))
            <= static_cast<u32>(max)) {
            if (read_bit()) {
                value += 1u << static_cast<unsigned>(bits - 1);
            }
        }
        return value;
    }

    std::size_t byte_pos() const noexcept { return byte_pos_; }

private:
    static int bits_to_store(u32 v) {
        int r = 0;
        while (v) { ++r; v >>= 1; }
        return r;
    }

    std::span<const u8> d_;
    std::size_t byte_pos_ = 0;
    int bit_no_ = 0;
};

void read_list(std::vector<int>& list, bool base_2_part, BitReader& in) {
    const int low_bits = base_2_part ? static_cast<int>(in.read_uint(4)) : 0;
    for (std::size_t i = 0; i < list.size(); ++i) {
        list[i] = static_cast<int>(in.read_uint(low_bits));
    }

    std::vector<u8> bits;
    int n_zeros = 0;
    int step = 256;
    bool dominant = false;
    const int list_size = static_cast<int>(list.size());

    while (n_zeros < list_size) {
        const int steplet = step >> 8;
        if (!in.read_bit()) {
            for (int i = 0; i < steplet; ++i) {
                bits.push_back(static_cast<u8>(dominant ? 1 : 0));
            }
            if (!dominant) n_zeros += steplet;
            step += step / kAdaptLevel;
        } else {
            const int actual_run = static_cast<int>(in.read_uint_max(steplet - 1));
            for (int i = 0; i < actual_run; ++i) {
                bits.push_back(static_cast<u8>(dominant ? 1 : 0));
            }
            bits.push_back(static_cast<u8>(dominant ? 0 : 1));
            if (!dominant) n_zeros += actual_run;
            if (dominant) ++n_zeros;
            step -= step / kAdaptLevel;
        }
        if (step < 256) {
            step = 65536 / step;
            dominant = !dominant;
        }
    }

    n_zeros = 0;
    int pos = 0;
    int level = 0;
    const int low_bits_inc = 1 << low_bits;
    for (std::size_t i = 0; n_zeros < list_size && i < bits.size(); ++i) {
        for (;;) {
            if (pos >= list_size) {
                pos = 0;
                level += low_bits_inc;
            }
            if (list[static_cast<std::size_t>(pos)] >= level) break;
            ++pos;
        }
        if (bits[i]) {
            list[static_cast<std::size_t>(pos)] += low_bits_inc;
        } else {
            ++n_zeros;
        }
        ++pos;
    }

    for (int i = 0; i < list_size; ++i) {
        if (list[static_cast<std::size_t>(i)] && in.read_bit()) {
            list[static_cast<std::size_t>(i)] = -list[static_cast<std::size_t>(i)];
        }
    }
}

class Lattice {
public:
    void init(int order) {
        order_ = order;
        k_.assign(static_cast<std::size_t>(order), 0);
        state_.assign(static_cast<std::size_t>(order), 0);
    }

    void dequantize() {
        const auto& tq = tap_quant();
        for (int i = 0; i < order_; ++i) {
            k_[static_cast<std::size_t>(i)] *=
                tq[static_cast<std::size_t>(i)];
        }
    }

    void init_state() {
        for (int i = order_ - 2; i >= 0; --i) {
            int x = state_[static_cast<std::size_t>(i)];
            for (int j = 0, p = i + 1; p < order_; ++j, ++p) {
                const int k_j = k_[static_cast<std::size_t>(j)];
                const int new_x = x + shift_down(
                    k_j * state_[static_cast<std::size_t>(p)],
                    kLatticeShift);
                state_[static_cast<std::size_t>(p)] += shift_down(
                    k_j * x, kLatticeShift);
                x = new_x;
            }
        }
    }

    int advance_by_error(int error) {
        int x = error;
        x -= shift_down(k_[static_cast<std::size_t>(order_ - 1)]
                        * state_[static_cast<std::size_t>(order_ - 1)],
                        kLatticeShift);
        for (int i = order_ - 2; i >= 0; --i) {
            const int k_value = k_[static_cast<std::size_t>(i)];
            const int state_value = state_[static_cast<std::size_t>(i)];
            x -= shift_down(k_value * state_value, kLatticeShift);
            state_[static_cast<std::size_t>(i + 1)] =
                state_value + shift_down(k_value * x, kLatticeShift);
        }
        const int lim = kSampleFactor << 16;
        if (x >  lim) x =  lim;
        if (x < -lim) x = -lim;
        state_[0] = x;
        return x;
    }

    void set_state(std::span<const int> s) {
        std::copy_n(s.begin(),
                    static_cast<std::size_t>(order_), state_.begin());
    }
    std::span<int> k() { return k_; }
    std::span<const int> k() const { return k_; }

private:
    int order_ = 0;
    std::vector<int> k_;
    std::vector<int> state_;
};

struct Header {
    u32 length = 0;
    u32 rate = 0;
    int channels = 0;
    bool lossless = false;
    bool mid_side = false;
    int n_taps = 0;
    int down_sampling = 0;
    int samples_per_packet = 0;
    std::size_t audio_start = 0;
};

Header parse_header(std::span<const u8> data) {
    if (data.size() < 5) throw FormatError("bonk: file too small");
    std::size_t pos = 0;
    bool found = false;
    const std::size_t limit = std::min<std::size_t>(data.size(), 1u << 20);
    while (pos + 5 <= limit) {
        if (data[pos] == 0 && data[pos + 1] == 'B' &&
            data[pos + 2] == 'O' && data[pos + 3] == 'N' &&
            data[pos + 4] == 'K') {
            pos += 5;
            found = true;
            break;
        }
        ++pos;
    }
    if (!found) throw FormatError("bonk: missing \\0BONK magic");

    if (pos >= data.size())
        throw FormatError("bonk: truncated after magic");
    const u8 version = data[pos++];
    if (version != 0)
        throw FormatError("bonk: unsupported format version (expected 0)");

    auto rd_u32_le = [&]() -> u32 {
        if (pos + 4 > data.size())
            throw FormatError("bonk: truncated header");
        const u32 v = static_cast<u32>(data[pos])
                    | (static_cast<u32>(data[pos + 1]) << 8)
                    | (static_cast<u32>(data[pos + 2]) << 16)
                    | (static_cast<u32>(data[pos + 3]) << 24);
        pos += 4;
        return v;
    };
    auto rd_u16_le = [&]() -> u16 {
        if (pos + 2 > data.size())
            throw FormatError("bonk: truncated header");
        const u16 v = static_cast<u16>(data[pos])
                    | static_cast<u16>(static_cast<u16>(data[pos + 1]) << 8);
        pos += 2;
        return v;
    };
    auto rd_u8 = [&]() -> u8 {
        if (pos >= data.size())
            throw FormatError("bonk: truncated header");
        return data[pos++];
    };

    Header h;
    h.length              = rd_u32_le();
    h.rate                = rd_u32_le();
    h.channels            = static_cast<int>(rd_u8());
    h.lossless            = rd_u8() != 0;
    h.mid_side            = rd_u8() != 0;
    h.n_taps              = static_cast<int>(rd_u16_le());
    h.down_sampling       = static_cast<int>(rd_u8());
    h.samples_per_packet  = static_cast<int>(rd_u16_le());
    h.audio_start = pos;

    if (h.channels < 1 || h.channels > 2)
        throw FormatError("bonk: unsupported channel count (1-2)");
    if (h.n_taps < 1 || h.n_taps > kMaxTap)
        throw FormatError("bonk: bad tap count");
    if (h.down_sampling < 1)
        throw FormatError("bonk: bad down-sampling ratio");
    if (h.samples_per_packet < 1)
        throw FormatError("bonk: bad packet size");
    if (h.mid_side && h.channels < 2) h.mid_side = false;
    if (h.rate < 1000 || h.rate > 1000000)
        throw FormatError("bonk: bad sample rate");
    return h;
}

} // namespace

// FLAKEPP_REFACTOR2:bonk_hook
// API-HOOK: Bonk остаётся в SingleShotDemuxer. Per-packet
// decode требует выделения packet-loop из decode() с
// сохранением Lattice + initers state между пакетами;
// реализация отложена.
encode::AudioBuffer probe(std::span<const u8> data) {
    const Header h = parse_header(data);
    encode::AudioBuffer buf;
    buf.channels        = h.channels;
    buf.bits_per_sample = 16;
    buf.sample_rate     = static_cast<int>(h.rate);
    buf.total_frames    = h.length;
    return buf;
}

encode::AudioBuffer decode(std::span<const u8> data) {
    const Header h = parse_header(data);
    const int channels = h.channels;
    const int spp      = h.samples_per_packet;
    const int d_s      = h.down_sampling;
    const int ch_frame = spp * d_s;

    Lattice predictor;
    predictor.init(h.n_taps);

    std::vector<std::vector<int>> initers(
        static_cast<std::size_t>(channels),
        std::vector<int>(static_cast<std::size_t>(h.n_taps), 0));

    BitReader br(data, h.audio_start);

    std::vector<i32> samples;
    samples.reserve(static_cast<std::size_t>(h.length) * channels);
    u64 produced = 0;
    u64 remaining = h.length;

    std::vector<int> coeffs(static_cast<std::size_t>(h.n_taps));
    std::vector<int> in_samples(static_cast<std::size_t>(spp));
    std::vector<int> packet(static_cast<std::size_t>(ch_frame) * channels);

    while (remaining > 0) {
        read_list(coeffs, false, br);
        // Transfer decoded coefficients into the lattice
        // predictor. Without this copy, dequantize() runs on
        // the zero-initialised k_ vector and the adaptive
        // predictor silently degenerates to a residual pass-
        // through, breaking bit-exactness on every real file.
        std::copy(coeffs.begin(), coeffs.end(),
                  predictor.k().begin());
        predictor.dequantize();

        const int quant_raw = h.lossless
            ? 1
            : static_cast<int>(br.read_uint(16)) * kSampleFactor;
        const u32 samples_to_read =
            (remaining < static_cast<u64>(ch_frame))
                ? static_cast<u32>(remaining)
                : static_cast<u32>(ch_frame);

        for (int c = 0; c < channels; ++c) {
            predictor.set_state(initers[static_cast<std::size_t>(c)]);
            predictor.init_state();
            read_list(in_samples, true, br);

            int* sample = packet.data() + c;
            for (int i = 0; i < spp; ++i) {
                for (int j = 0; j < d_s - 1; ++j) {
                    *sample = predictor.advance_by_error(0);
                    sample += channels;
                }
                *sample = predictor.advance_by_error(
                    in_samples[static_cast<std::size_t>(i)] * quant_raw);
                sample += channels;
            }

            const std::size_t psize = packet.size();
            for (int i = 0; i < h.n_taps; ++i) {
                initers[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                    packet[psize - static_cast<std::size_t>(channels + c)
                           - static_cast<std::size_t>(i) * static_cast<std::size_t>(channels)];
            }
        }

        if (h.mid_side) {
            for (std::size_t i = 0; i + 1 < packet.size(); i += 2) {
                packet[i + 1] += round_shift(packet[i], 1);
                packet[i]     -= packet[i + 1];
            }
        }

        const std::size_t use = static_cast<std::size_t>(samples_to_read) * channels;
        if (!h.lossless) {
            for (std::size_t i = 0; i < use; ++i) {
                packet[i] = round_shift(packet[i], kSampleShift);
            }
        }

        for (std::size_t i = 0; i < use; ++i) {
            samples.push_back(static_cast<i32>(packet[i]));
        }
        produced += samples_to_read;
        remaining -= samples_to_read;
    }

    encode::AudioBuffer buf;
    buf.channels        = channels;
    buf.bits_per_sample = 16;
    buf.sample_rate     = static_cast<int>(h.rate);
    buf.total_frames    = produced;
    buf.samples         = std::move(samples);
    return buf;
}

} // namespace flakepp::intermediate::bonk
