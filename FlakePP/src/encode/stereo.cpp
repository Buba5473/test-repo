// Flake++ — stereo.cpp
// Реализация Mid/Side. SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/stereo.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/detmath.hpp"
#include <limits>

#include <algorithm>
#include <cmath>

namespace flakepp::stereo {

Splits split(std::span<const i32> interleaved, int channels, int bits,
             Mode mode) {
    Splits s;
    if (channels != 2) {
        // Моно и >2 каналов — только independent.
        s.a.assign(interleaved.begin(), interleaved.end());
        s.bits_a = bits;
        return s;
    }

    // a decorrelated side channel needs bits+1
    // bits; above 31 that is unrepresentable in a FLAC subframe.
    if (bits > 31 && mode != Mode::Independent) {
        throw FormatError(
            "stereo::split: decorrelation requires bits <= 31");
    }
    const std::size_t frames = interleaved.size() / 2;
    s.a.resize(frames);
    s.b.resize(frames);

    switch (mode) {
        case Mode::Independent:
            for (std::size_t i = 0; i < frames; ++i) {
                s.a[i] = interleaved[i * 2 + 0];
                s.b[i] = interleaved[i * 2 + 1];
            }
            s.bits_a = bits;
            s.bits_b = bits;
            break;
        case Mode::LeftSide:
            for (std::size_t i = 0; i < frames; ++i) {
                const i64 l = interleaved[i * 2 + 0];
                const i64 r = interleaved[i * 2 + 1];
                s.a[i] = static_cast<i32>(l);
                s.b[i] = static_cast<i32>(l - r);
            }
            s.bits_a = bits;
            s.bits_b = bits + 1;
            break;
        case Mode::RightSide:
            for (std::size_t i = 0; i < frames; ++i) {
                const i64 l = interleaved[i * 2 + 0];
                const i64 r = interleaved[i * 2 + 1];
                s.a[i] = static_cast<i32>(r);
                s.b[i] = static_cast<i32>(l - r);
            }
            s.bits_a = bits;
            s.bits_b = bits + 1;
            break;
        case Mode::MidSide:
            for (std::size_t i = 0; i < frames; ++i) {
                const i64 l = interleaved[i * 2 + 0];
                const i64 r = interleaved[i * 2 + 1];
                s.a[i] = static_cast<i32>((l + r) >> 1);
                s.b[i] = static_cast<i32>(l - r);
            }
            s.bits_a = bits;
            s.bits_b = bits + 1;
            break;
    }
    return s;
}

void merge(std::span<const i32> a, std::span<const i32> b, int bits,
           Mode mode, std::span<i32> out) {
    (void)bits;
    const std::size_t frames = std::min(a.size(), b.size());
    switch (mode) {
        case Mode::Independent:
            for (std::size_t i = 0; i < frames; ++i) {
                out[i * 2 + 0] = a[i];
                out[i * 2 + 1] = b[i];
            }
            break;
        case Mode::LeftSide:
            for (std::size_t i = 0; i < frames; ++i) {
                const i32 l = a[i];
                const i32 side = b[i];
                out[i * 2 + 0] = l;
                out[i * 2 + 1] = l - side;
            }
            break;
        case Mode::RightSide:
            for (std::size_t i = 0; i < frames; ++i) {
                const i32 r = a[i];
                const i32 side = b[i];
                out[i * 2 + 0] = r + side;
                out[i * 2 + 1] = r;
            }
            break;
        case Mode::MidSide:
            for (std::size_t i = 0; i < frames; ++i) {
                const i32 mid  = a[i];
                const i32 side = b[i];
                // l = mid + (side>>1) + (side&1); r = mid - (side>>1)
                const i32 half = side >> 1;
                const i32 odd  = side & 1;
                out[i * 2 + 0] = mid + half + odd;
                out[i * 2 + 1] = mid - half;
            }
            break;
    }
}


// Four unique FLAC stereo signals (L, R, S = L-R, M = (L+R)>>1).
// Every stereo mode is a pair drawn from this set:
//   Independent = (L, R), LeftSide = (L, S),
//   RightSide   = (R, S), MidSide    = (M, S).
// Building them once avoids four separate loops in the callers.
struct AllModeSignals {
    std::vector<i32> L, R, S, M;
};

AllModeSignals build_all_mode_signals(std::span<const i32> interleaved) {
    AllModeSignals out;
    const std::size_t frames = interleaved.size() / 2;
    out.L.resize(frames);
    out.R.resize(frames);
    out.S.resize(frames);
    out.M.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const i64 l = interleaved[i * 2 + 0];
        const i64 r = interleaved[i * 2 + 1];
        out.L[i] = static_cast<i32>(l);
        out.R[i] = static_cast<i32>(r);
        out.S[i] = static_cast<i32>(l - r);
        out.M[i] = static_cast<i32>((l + r) >> 1);
    }
    return out;
}

// Fast mode selection.
//
// For each mode, estimate the number of bits needed to code the two
// channels as the sum of log2(1 + |s|) over their samples. This
// Laplacian proxy ranks modes without running LPC, then the caller
// can verify the winner with a full evaluation if desired.
namespace {

double channel_entropy_cost(std::span<const i32> ch) {
    double acc = 0.0;
    for (i32 s : ch) {
        const double a = s < 0 ? -static_cast<double>(s)
                              :  static_cast<double>(s);
        acc += flakepp::detmath::log2(1.0 + a);
    }
    return acc;
}

} // namespace

Mode choose_mode_fast(std::span<const i32> interleaved, int bits) {
    if (interleaved.size() < 4) return Mode::Independent;
    // no decorrelation above 24-bit.
    if (bits > 24) return Mode::Independent;
    const std::size_t frames = interleaved.size() / 2;

    // Fast path: if the two channels are bit-identical, MidSide is
    // always optimal. With L == R the side channel (L - R) is
    // exactly zero, so it collapses to a constant subframe that
    // costs only a header; the mid channel carries the original
    // signal unchanged. Independent would encode the same signal
    // twice, and LeftSide / RightSide would match MidSide exactly.
    {
        bool identical = true;
        for (std::size_t i = 0; i < frames; ++i) {
            if (interleaved[i * 2 + 0] != interleaved[i * 2 + 1]) {
                identical = false;
                break;
            }
        }
        if (identical) return Mode::MidSide;
    }

    const auto signals = build_all_mode_signals(interleaved);
    // Side-канал в FLAC шире на 1 бит: учитываем это как
    // штраф frames * 1.0, чтобы не выбирать L/S, R/S, M/S
    // там, где Independent дешевле.
    const double side_penalty = static_cast<double>(frames);
    auto cost_side = [&](std::span<const i32> ch) {
        return channel_entropy_cost(ch) + side_penalty;
    };

    double best = channel_entropy_cost(signals.L) +
                  channel_entropy_cost(signals.R);
    Mode best_mode = Mode::Independent;

    double c = channel_entropy_cost(signals.L) +
               cost_side(signals.S);
    if (c < best) { best = c; best_mode = Mode::LeftSide; }

    c = channel_entropy_cost(signals.R) + cost_side(signals.S);
    if (c < best) { best = c; best_mode = Mode::RightSide; }

    c = channel_entropy_cost(signals.M) + cost_side(signals.S);
    if (c < best) { best = c; best_mode = Mode::MidSide; }

    return best_mode;
}

// Pair analysis: Pearson correlation between the two channels.
PairInfo analyze_channel_pair(std::span<const i32> a,
                              std::span<const i32> b) {
    PairInfo info;
    const std::size_t n = std::min(a.size(), b.size());
    if (n < 4) return info;

    double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double x = static_cast<double>(a[i]);
        const double y = static_cast<double>(b[i]);
        sa += x; sb += y; saa += x * x; sbb += y * y; sab += x * y;
    }
    const double inv = 1.0 / static_cast<double>(n);
    const double ma = sa * inv, mb = sb * inv;
    const double va = saa * inv - ma * ma;
    const double vb = sbb * inv - mb * mb;
    const double cov = sab * inv - ma * mb;
    if (va > 1e-12 && vb > 1e-12)
        info.correlation = cov / std::sqrt(va * vb);

    // Strong positive correlation -> MidSide is usually best.
    // Moderate positive -> LeftSide or RightSide, whichever of
    // the two channels is cheaper to code with the nominal bps.
    // Since the side channel is L-R in both modes, the choice
    // reduces to picking the less energetic channel as the
    // bit-exact one. This makes the heuristic fully symmetric
    // with respect to L/R.
    // Weak or negative -> Independent.
    const double c = info.correlation;
    if (c > 0.85) {
        info.suggested = Mode::MidSide;
    } else if (c > 0.5) {
        const double energy_a = saa * inv - ma * ma;
        const double energy_b = sbb * inv - mb * mb;
        info.suggested = (energy_a <= energy_b)
            ? Mode::LeftSide : Mode::RightSide;
    } else {
        info.suggested = Mode::Independent;
    }

    return info;
}
ModeChoice choose_mode_adaptive(std::span<const i32> interleaved, int bits,
                                const lpc::SearchConfig& lpc_cfg) {
    ModeChoice result;
    if (interleaved.size() < 4) return result;
    // skip four LPC searches on a 33-bit side.
    if (bits > 24) return result;

    const std::size_t frames = interleaved.size() / 2;

    // Every FLAC stereo mode is a pair drawn from
    // {L, R, S = L-R, M = (L+R)>>1}; building them once keeps the
    // number of LPC searches per block at four.
    const auto signals = build_all_mode_signals(interleaved);
    const std::vector<i32>& sig_L = signals.L;
    const std::vector<i32>& sig_R = signals.R;
    const std::vector<i32>& sig_S = signals.S;
    const std::vector<i32>& sig_M = signals.M;

    // Evaluate each unique signal exactly once. Side channel is
    // one bit wider than nominal, matching split().
    lpc::LpcResult lpc_L, lpc_R, lpc_S, lpc_M;
    const u64 bits_L = lpc::estimate_channel_bits_with_lpc(
        sig_L, bits, lpc_cfg, &lpc_L);
    const u64 bits_R = lpc::estimate_channel_bits_with_lpc(
        sig_R, bits, lpc_cfg, &lpc_R);
    const u64 bits_S = lpc::estimate_channel_bits_with_lpc(
        sig_S, bits + 1, lpc_cfg, &lpc_S);
    const u64 bits_M = lpc::estimate_channel_bits_with_lpc(
        sig_M, bits, lpc_cfg, &lpc_M);

    // idx_a / idx_b index into { L, R, S, M } and select the pair the
    // mode actually codes, so the winning LpcResults can be handed
    // straight to plan_channel().
    struct Candidate { Mode mode; u64 bits; int idx_a; int idx_b; };
    const Candidate candidates[] = {
        { Mode::Independent, bits_L + bits_R, 0, 1 },
        { Mode::LeftSide,    bits_L + bits_S, 0, 2 },
        { Mode::RightSide,   bits_R + bits_S, 1, 2 },
        { Mode::MidSide,     bits_M + bits_S, 3, 2 },
    };

    std::size_t best = 0;
    for (std::size_t i = 1; i < 4; ++i) {
        if (candidates[i].bits < candidates[best].bits) best = i;
    }

    const lpc::LpcResult* all[4] = { &lpc_L, &lpc_R, &lpc_S, &lpc_M };
    result.mode  = candidates[best].mode;
    result.lpc_a = *all[candidates[best].idx_a];
    result.lpc_b = *all[candidates[best].idx_b];
    return result;
}

// ---------------------------------------------------------------------------
// clip_pair_to_range
//
// Lossy pre-processing quantises the two payloads with possibly DIFFERENT
// wasted-bit counts, so the reconstructed L/R can leave the nominal bit
// depth. Operates in the RECONSTRUCTED domain: each payload is shifted back
// up by its own wasted count, L/R are computed exactly as merge() does, and
// the side payload is nudged in its own LSB units. If the common payload
// alone is out of range it is moved too; the final fallback collapses the
// pair to a clamped common value, which is always representable.
// ---------------------------------------------------------------------------
std::size_t clip_pair_to_range(std::span<i32> a, std::span<i32> b,
                               int bits, Mode mode, int w_a, int w_b) {
    if (bits < 1 || bits > 31) return 0;
    if (mode == Mode::Independent) return 0;
    if (w_a < 0 || w_b < 0 || w_a >= bits || w_b >= bits + 1) return 0;
    const std::size_t n = std::min(a.size(), b.size());
    const i64 lim = i64{1} << (bits - 1);
    const i64 lo = -lim, hi = lim - 1;
    const i64 step_a = i64{1} << w_a;
    const i64 step_b = i64{1} << w_b;
    const i64 qmin = static_cast<i64>(INT32_MIN);
    const i64 qmax = static_cast<i64>(INT32_MAX);
    std::size_t adjusted = 0;

    auto reconstruct = [&](i64 A, i64 B, i64& L, i64& R) {
        switch (mode) {
        case Mode::LeftSide:  L = A;     R = A - B; break;
        case Mode::RightSide: L = A + B; R = A;     break;
        default:
            L = A + (B >> 1) + (B & 1);
            R = A - (B >> 1);
            break;
        }
    };

    for (std::size_t i = 0; i < n; ++i) {
        i64 A = static_cast<i64>(a[i]) * step_a;
        i64 B = static_cast<i64>(b[i]) * step_b;
        i64 L = 0, R = 0;
        reconstruct(A, B, L, R);
        if (L >= lo && L <= hi && R >= lo && R <= hi) continue;

        bool ok = false;
        for (int t = 0; t < 64 && !ok; ++t) {
            const i64 nb = (L > hi || R < lo) ? B - step_b : B + step_b;
            const i64 nq = nb / step_b;
            if (nq < qmin || nq > qmax) break;
            B = nq * step_b;
            reconstruct(A, B, L, R);
            ok = (L >= lo && L <= hi && R >= lo && R <= hi);
        }
        for (int t = 0; t < 64 && !ok; ++t) {
            const i64 na = (L > hi || R > hi) ? A - step_a : A + step_a;
            const i64 nq = na / step_a;
            if (nq < qmin || nq > qmax) break;
            A = nq * step_a;
            reconstruct(A, B, L, R);
            ok = (L >= lo && L <= hi && R >= lo && R <= hi);
        }
        if (!ok) {
            B = 0;
            const i64 qlo = lo / step_a, qhi = hi / step_a;
            A = std::clamp(A / step_a, qlo, qhi) * step_a;
            reconstruct(A, B, L, R);
            if (L < lo || L > hi || R < lo || R > hi) { A = 0; B = 0; }
        }
        a[i] = static_cast<i32>(A / step_a);
        b[i] = static_cast<i32>(B / step_b);
        ++adjusted;
    }
    return adjusted;
}

} // namespace flakepp::stereo