// Flake++ — decoder.cpp
// Implementation of the public FLAC frame decoder.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/decode.hpp"
#include "flakepp/pcm_common.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/stereo.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/metadata.hpp"
#include <cstring>

#include <atomic>
#include <algorithm>
#include <vector>

namespace flakepp::decode {

namespace {
std::atomic<std::size_t> g_max_decode_alloc{0};
}

void set_max_decode_allocation_bytes(std::size_t bytes) {
    g_max_decode_alloc.store(bytes, std::memory_order_release);
}

namespace {

void decode_residual_impl(BitReader& br, std::span<i32> out,
                          int block_size, int order) {
    const int method = static_cast<int>(br.read_bits(2));
    if (method > 1) throw FormatError("decode: unsupported residual method");
    const int param_bits = (method == 0) ? 4 : 5;
    const int escape_val = (1 << param_bits) - 1;
    const int partition_order = static_cast<int>(br.read_bits(4));
    const int partitions = 1 << partition_order;
    if (block_size % partitions != 0) {
        throw FormatError("decode: block size not divisible by partitions");
    }
    const int partition_samples = block_size / partitions;
    int idx = order;
    for (int p = 0; p < partitions; ++p) {
        int count = partition_samples;
        if (p == 0) count -= order;
        const int param = static_cast<int>(br.read_bits(param_bits));
        if (param == escape_val) {
            const int raw_bits = static_cast<int>(br.read_bits(5));
            if (raw_bits == 0) {
                for (int i = 0; i < count; ++i) out[idx++] = 0;
            } else {
                for (int i = 0; i < count; ++i) {
                    out[idx++] = br.read_signed(raw_bits);
                }
            }
        } else {
            for (int i = 0; i < count; ++i) {
                out[idx++] = br.read_rice_signed(param);
            }
        }
    }
}

void decode_subframe_impl(BitReader& br, std::span<i32> out,
                          int block_size, int bps) {
    br.read_bits(1);
    const int type = static_cast<int>(br.read_bits(6));
    const bool has_wasted = br.read_bits(1) != 0;
    int wasted = 0;
    if (has_wasted) {
        wasted = 1;
        while (br.read_bits(1) == 0) ++wasted;
    }
    const int eff_bps = bps - wasted;
    if (eff_bps <= 0) throw FormatError("decode: invalid wasted bits");

    if (type == 0b000000) {
        const i32 v = br.read_signed(eff_bps) << wasted;
        for (int i = 0; i < block_size; ++i) out[i] = v;
        return;
    }
    if (type == 0b000001) {
        for (int i = 0; i < block_size; ++i) {
            out[i] = br.read_signed(eff_bps) << wasted;
        }
        return;
    }
    if ((type & 0b111000) == 0b001000) {
        const int order = type & 0b000111;
        if (order > 4) throw FormatError("decode: bad fixed order");
        for (int i = 0; i < order; ++i) {
            out[i] = br.read_signed(eff_bps);
        }
        std::vector<i32> res(static_cast<std::size_t>(block_size), 0);
        decode_residual_impl(br, res, block_size, order);
        for (int i = order; i < block_size; ++i) {
            const i64 pred = lpc::fixed_predictor(
                out, static_cast<std::size_t>(i), order);
            const i64 x = static_cast<i64>(res[static_cast<std::size_t>(i)]) + pred;
            if (x < INT32_MIN || x > INT32_MAX) {
                throw FormatError("decode: reconstructed sample out of range (corrupted stream?)");
            }
            out[i] = static_cast<i32>(x);
        }
        if (wasted) {
            for (int i = 0; i < block_size; ++i) out[i] <<= wasted;
        }
        return;
    }
    if ((type & 0b100000) != 0) {
        const int order = (type & 0b011111) + 1;
        for (int i = 0; i < order; ++i) out[i] = br.read_signed(eff_bps);
        const int precision = static_cast<int>(br.read_bits(4)) + 1;
        if (precision == 16) throw FormatError("decode: invalid LPC precision");
        const int shift = static_cast<int>(br.read_signed(5));  // RFC 9639 §9.2.6: signed 5-bit QLP shift
        std::vector<i32> coeffs(static_cast<std::size_t>(order));
        for (int i = 0; i < order; ++i) {
            coeffs[static_cast<std::size_t>(i)] = br.read_signed(precision);
        }
        std::vector<i32> res(static_cast<std::size_t>(block_size), 0);
        decode_residual_impl(br, res, block_size, order);
        for (int i = order; i < block_size; ++i) {
            i64 sum = 0;
            for (int j = 0; j < order; ++j) {
                sum += static_cast<i64>(coeffs[static_cast<std::size_t>(j)]) *
                       static_cast<i64>(out[i - 1 - j]);
            }
            // RFC 9639 allows signed 5-bit QLP shift.
            // Left-shift of a negative i64 is UB; use
            // multiplication instead.
            const i64 pred = (shift > 0)
                ? (sum >> shift)
                : (shift < 0)
                    ? (sum * (i64{1} << static_cast<unsigned>(-shift)))
                    : sum;
            const i64 x = static_cast<i64>(res[static_cast<std::size_t>(i)]) + pred;
            if (x < INT32_MIN || x > INT32_MAX) {
                throw FormatError("decode: reconstructed sample out of range (corrupted stream?)");
            }
            out[i] = static_cast<i32>(x);
        }
        if (wasted) {
            for (int i = 0; i < block_size; ++i) out[i] <<= wasted;
        }
        return;
    }
    throw FormatError("decode: unsupported subframe type");
}

} // namespace

std::vector<u8> DecodedStream::raw_bytes() const {
    const int bytes_per_sample = (bits_per_sample + 7) / 8;
    if (bytes_per_sample <= 0 || samples.empty()) return {};
    std::vector<u8> out(
        samples.size() * static_cast<std::size_t>(bytes_per_sample));
    u8* dst = out.data();
    for (i32 s : samples) {
        pcm_common::pack_i32_le(dst, s, bytes_per_sample);
        dst += bytes_per_sample;
    }
    return out;
}

DecodedStream decode_stream(std::span<const u8> flac) {
    DecodedStream out;
    if (flac.size() < 4) return out;
    if (std::memcmp(flac.data(), "fLaC", 4) != 0) return out;
    metadata::BlockWalk walk;
    try {
        walk = metadata::walk_metadata(flac);
    } catch (...) {
        return out;
    }
    if (!walk.found_streaminfo) return out;
    metadata::StreamInfo si;
    try {
        si = metadata::StreamInfo::parse(
            std::span<const u8>(flac.data() + walk.streaminfo_body_pos,
                                walk.streaminfo_body_len));
    } catch (...) {
        return out;
    }
    out.channels = si.channels;
    out.bits_per_sample = si.bits_per_sample;
    out.sample_rate = si.sample_rate;
    out.total_samples = si.total_samples;
    out.stored_md5 = si.md5;
    static constexpr std::array<u8, 16> kZero{};
    out.has_md5 = (si.md5 != kZero);
    const std::size_t cap =
        g_max_decode_alloc.load(std::memory_order_acquire);
    if (cap > 0 && si.total_samples > 0 && si.channels > 0) {
        const std::size_t need =
            static_cast<std::size_t>(si.total_samples) *
            static_cast<std::size_t>(si.channels) * sizeof(i32);
        if (need > cap) {
            // decode_stream() contract: empty on failure.
            return DecodedStream{};
        }
    }
    std::size_t pos = walk.audio_start;
    while (pos + 2 <= flac.size()) {
        if (!(flac[pos] == 0xFFu &&
              (flac[pos + 1] & 0xFEu) == 0xF8u)) {
            break;
        }
        const std::size_t end = frame::find_frame_end(
            flac.data(), flac.size(), pos, si.bits_per_sample);
        if (end == frame::npos) break;
        try {
            auto fr = decode_frame(
                std::span<const u8>(flac.data() + pos, end - pos),
                si.bits_per_sample);
            // STREAMINFO.total_samples == 0 (unknown) is legal, so the up-front
            // check alone can be bypassed by a crafted stream. Enforce the cap
            // on every append as well.
            if (cap > 0 &&
            (out.samples.size() + fr.samples.size()) * sizeof(i32) > cap) {
            return DecodedStream{};
            }
            out.samples.insert(out.samples.end(),
                                           fr.samples.begin(), fr.samples.end());
            ++out.frames_seen;
        } catch (...) {
            ++out.damaged_frames;
            break;
        }
        pos = end;
    }
    // Trailing extra samples. Some FLAC encoders (notably
    // early proprietary rippers) append one spurious block of
    // 4608 zero samples without updating total_samples.
    // Truncate them here so the decoded PCM matches libFLAC.
    // The count is exposed via out.truncated_samples so the
    // caller can warn or log it.
    if (si.total_samples > 0 && out.channels > 0) {
        const std::size_t expected =
            static_cast<std::size_t>(si.total_samples) *
            static_cast<std::size_t>(out.channels);
        if (out.samples.size() > expected) {
            out.truncated_samples =
                out.samples.size() - expected;
            out.samples.resize(expected);
        }
    }
    return out;
}

void decode_residual(BitReader& br, std::span<i32> out,
                     int block_size, int order) {
    decode_residual_impl(br, out, block_size, order);
}

void decode_subframe(BitReader& br, std::span<i32> out,
                     int block_size, int bps) {
    decode_subframe_impl(br, out, block_size, bps);
}

Frame decode_frame(std::span<const u8> raw, int stream_bps) {
    BitReader br(raw.data(), raw.size());
    const flakepp::frame::Header h =
        flakepp::frame::parse_header(br, stream_bps);
    Frame out;
    out.channels = h.channels;
    out.bits_per_sample = h.bits_per_sample;
    out.block_size = h.block_size;
    const int bs = h.block_size;
    const int ch = h.channels;
    out.samples.assign(
        static_cast<std::size_t>(bs) * static_cast<std::size_t>(ch), 0);
    std::vector<i32> ch0(static_cast<std::size_t>(bs), 0);
    std::vector<i32> ch1(static_cast<std::size_t>(bs), 0);
    if (ch == 2 && h.chan_code >= 8) {
        // Route through the public API so external tools and the
        // codec share one implementation.
        decode_subframe(br, ch0, bs, h.bits_per_sample);
        decode_subframe(br, ch1, bs, h.bits_per_sample + 1);
        stereo::Mode mode = stereo::Mode::Independent;
        switch (h.chan_code) {
            case 8:  mode = stereo::Mode::LeftSide; break;
            case 9:  mode = stereo::Mode::RightSide; break;
            case 10: mode = stereo::Mode::MidSide; break;
        }
        stereo::merge(ch0, ch1, h.bits_per_sample, mode, out.samples);
        return out;
    }
    for (int c = 0; c < ch; ++c) {
        decode_subframe(br, ch0, bs, h.bits_per_sample);
        for (int i = 0; i < bs; ++i) {
            out.samples[static_cast<std::size_t>(i) *
                        static_cast<std::size_t>(ch) +
                        static_cast<std::size_t>(c)] =
                ch0[static_cast<std::size_t>(i)];
        }
    }
    return out;
}

} // namespace flakepp::decode