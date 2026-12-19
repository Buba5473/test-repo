// Flake++ — wma_lossless_common.hpp
// Internal structures for the WMA Lossless decoder.
// Ported from FFmpeg wmalosslessdec.c (LGPL-2.1+).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include "flakepp/bitstream_lsb.hpp"
#include <cstring>
#include <vector>

namespace flakepp::intermediate::wma_lossless::detail {

inline constexpr int kMaxChannels   = 8;
inline constexpr int kMaxMclmsOrder = 32;  // (4-bit + 1) * 2 <= 32

class BitReader : public flakepp::bitstream::LsbReaderBase {
public:
    BitReader(const u8* d, std::size_t n)
        : LsbReaderBase(d, n) {}
    u32 read(int bits) { return read_bits(bits); }
    u32 read_unary() {
        return LsbReaderBase::read_unary();
    }
};
struct LmsFilter {
    static constexpr int kMaxOrder = 32;
    i16 coefs[kMaxOrder] = {};
    i16 lms_updates[kMaxOrder] = {};
    i16 prevvalues[kMaxOrder] = {};
    int order = 0;
    int recent = 0;
    int scaling = 0;

    i32 predict() const {
        i64 s = 0;
        const int sh = (scaling >= 0 && scaling <= 15) ? scaling : 0;
        for (int i = 0; i < order; ++i)
            s += i64(coefs[i]) * i64(prevvalues[i]);
        return static_cast<i32>((s + (i64{1} << sh) / 2) >> sh);
    }

    // The previous update() only flipped the sign of lms_updates[] and
    // never touched coefs[], so the predictor was permanently zero.
    // Reference behaviour: adapt each coefficient by sign(error) times
    // sign(history), and refresh the update vector from the same product.
    void update(i32 input) {
        const int s = (input > 0) - (input < 0);
        for (int i = 0; i < order; ++i) {
            const int hs = (prevvalues[i] > 0) - (prevvalues[i] < 0);
            const int d  = s * hs;
            coefs[i]       = static_cast<i16>(coefs[i] + d);
            lms_updates[i] = static_cast<i16>(d);
        }
        if (order > 1) {
            std::memmove(prevvalues + 1, prevvalues,
                         sizeof(prevvalues[0]) * (order - 1));
        }
        prevvalues[0] = static_cast<i16>(input);
        recent = 0;
    }
};

struct ChannelState {
    std::vector<LmsFilter> cdlms;
    int cdlms_ttl = 0;
    std::vector<i32> residues;
    int acfilter_order = 0;
    int acfilter_scaling = 0;
    i16 acfilter_coeffs[16] = {};
    std::vector<i32> acfilter_prev;
    bool is_channel_coded = false;
};

struct DecodeCtx {
    int channels = 2;
    int bits_per_sample = 16;
    int sample_rate = 44100;

    // --- MCLMS (multi-channel LMS) state --------------------------
    // mclms_coeffs:      [order * nc * nc]
    // mclms_coeffs_cur:  [nc * nc] (lower triangle only)
    // mclms_prevvalues:  [2 * order * nc] ring
    // mclms_updates:     [2 * order * nc] ring
    // mclms_recent walks down from order*nc; on reaching 0, the
    // lower half is copied into the upper half.
    bool do_mclms = false;
    int mclms_order = 0;
    int mclms_scaling = 0;
    i16 mclms_coeffs[kMaxChannels * kMaxChannels * kMaxMclmsOrder] = {};
    i16 mclms_coeffs_cur[kMaxChannels * kMaxChannels] = {};
    i32 mclms_prevvalues[kMaxChannels * 2 * kMaxMclmsOrder] = {};
    i32 mclms_updates[kMaxChannels * 2 * kMaxMclmsOrder] = {};
    int mclms_recent = 0;

    // Set by the fail-safe guards when the predictor diverges from
// the reference. decode() must rethrow instead of truncating.
bool diverged = false;
std::vector<ChannelState> ch;
};

} // namespace flakepp::intermediate::wma_lossless::detail