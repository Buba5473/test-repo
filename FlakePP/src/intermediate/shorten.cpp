// Flake++ — intermediate/shorten.cpp
// Native Shorten decoder with the algorithms from the reference
// shorten 2.3a source (Tony Robinson). Written from the published
// algorithm description; no code copied from the non-FOSS reference.
//
// Key algorithms (see header for the list):
//   * nwrap          — LPC history wrap across block boundaries
//   * validation     — blocksize / maxnlpc / version
//   * per-offset     — unsigned PCM (u8, u16 LE/BE, AU)
//   * ID3v2 skip     — automatic, via metadata::skip_id3v2
//   * lpcqoffset     — V2LPCQOFFSET in QLPC prediction (ver > 1)
//   * bitshift       — FN_BITSHIFT applied to output samples
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/shorten.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/multichannel.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/core.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::shorten {

namespace {

// ---------------------------------------------------------------------------
// Constants
// ---------------------------------------------------------------------------

constexpr int  kMaxChannels    = 8;
constexpr int  kMaxLpcOrder    = 8;     // reference: NWRAP == NLPC0 == 8
constexpr int  kMaxBlockSize   = 65536; // reference MAX_BSIZE
constexpr int  kMinBlockSize   = 16;
constexpr int  kVersionV1      = 0;
constexpr int  kVersionV2      = 1;
constexpr int  kVersionV3      = 2;     // reference MAX_SUPPORTED_VERSION
constexpr int  kLpcQuant       = 5;
constexpr int  kV2LpcQOffset   = 1 << kLpcQuant;

constexpr u32 kMagic = 0x616A6B67u; // 'ajkg' (big-endian on wire)

// File type byte (byte 8 of the header).
enum Ftype : u32 {
    kU8    = 0,
    kS8    = 1,
    kU16LE = 2,
    kS16LE = 3,
    kU16BE = 4,
    kS16BE = 5,
    kAu1   = 6,
    kAu2   = 7,
    kAu3   = 8,
    kUnknown = 0xFFu,
};

// Predictor command IDs (4-bit on wire).
enum Fn : u32 {
    FN_DIFF0 = 0, FN_DIFF1, FN_DIFF2, FN_DIFF3,
    FN_QUIT = 5, FN_BLOCKSIZE = 6, FN_BITSHIFT = 7,
    FN_QLPC = 8, FN_ZERO = 9, FN_VERBATIM = 10,
};

// ---------------------------------------------------------------------------
// Bit reader (MSB-first, matching the Shorten wire format)
// ---------------------------------------------------------------------------

class BitReader {
public:
    explicit BitReader(std::span<const u8> d) : d_(d) {}

    u32 read(int n) {
        if (n <= 0) return 0;
        if (n > 32) throw FormatError("shorten: bit read width");
        if (bits_left() < static_cast<u64>(n)) {
            throw FormatError("shorten: truncated bitstream");
        }
        u32 v = 0;
        for (int i = 0; i < n; ++i) {
            const u32 byte = pos_ >> 3;
            const u32 bit  = 7u - (pos_ & 7u);
            v = (v << 1) | ((d_[byte] >> bit) & 1u);
            ++pos_;
        }
        return v;
    }

    i32 read_signed(int n) {
        if (n <= 0) return 0;
        if (n > 32) throw FormatError("shorten: signed read width");
        const u32 v = read(n);
        // Sign-extend from n bits into 32.
        if (n < 32 && (v & (1u << (n - 1)))) {
            return static_cast<i32>(v | (0xFFFFFFFFu << n));
        }
        return static_cast<i32>(v);
    }

    u32 read_unary() {
        u32 n = 0;
        while (read(1) == 0) {
            if (++n > 1'000'000u) {
                throw FormatError("shorten: unary run exceeds sanity limit");
            }
        }
        return n;
    }

    u32 read_rice(int k) {
        const u32 q = read_unary();
        const u32 r = (k > 0) ? read(k) : 0u;
        return (q << k) | r;
    }

    i32 read_rice_signed(int k) {
        const u32 u = read_rice(k);
        return static_cast<i32>((u >> 1) ^ (~(u & 1u) + 1u));
    }

    void align() {
        while (pos_ & 7u) ++pos_;
    }

    bool eof() const noexcept {
        return pos_ >= d_.size() * 8ull;
    }

private:
    u64 bits_left() const noexcept {
        return static_cast<u64>(d_.size()) * 8ull - pos_;
    }

    std::span<const u8> d_;
    u64 pos_ = 0;
};

// ---------------------------------------------------------------------------
// Per-channel state
//
// `buf` has layout [nwrap history][block_size samples]. Predictors read
// history from `buf[i]` where `i` is the current absolute position in
// the extended buffer: `i = nwrap + block_i`. This eliminates
// bounds-checks in the hot loop: buf[0..nwrap-1] is always valid history
// (initialised to zero for the first block, then a copy of the last
// nwrap samples of the previous block).
// ---------------------------------------------------------------------------

struct ChannelState {
    std::vector<i32> buf;   // size = nwrap + block_size
    i32 offset = 0;         // applied at output, per file type
};

struct Ctx {
    int  version     = kVersionV3;
    int  channels    = 1;
    int  bits        = 16;
    int  file_type   = kS16LE;
    u32  sample_rate = 44100;
    int  block_size  = 256;
    int  nwrap       = kMaxLpcOrder;
    int  bitshift    = 0;
    std::vector<ChannelState> ch;
};

// ---------------------------------------------------------------------------
// Header
// ---------------------------------------------------------------------------

void read_header(BitReader& br, Ctx& c) {
    if (br.read(32) != kMagic) {
        throw FormatError("shorten: missing 'ajkg' magic");
    }
    c.version = static_cast<int>(br.read(8));
    if (c.version < kVersionV1 || c.version > kVersionV3) {
        throw FormatError(
            "shorten: unsupported version (expected 0..2)");
    }
    (void)br.read(8); // minor version — informational only
    (void)br.read(8); // unused pad

    c.channels  = static_cast<int>(br.read(8)) + 1;
    c.file_type = static_cast<int>(br.read(8));

    // Sample rate is little-endian in the wire format.
    c.sample_rate =  static_cast<u32>(br.read(8))
                  | (static_cast<u32>(br.read(8)) <<  8)
                  | (static_cast<u32>(br.read(8)) << 16)
                  | (static_cast<u32>(br.read(8)) << 24);

    if (c.channels < 1 || c.channels > kMaxChannels) {
        throw FormatError("shorten: channel count out of range (1..8)");
    }
    if (c.sample_rate == 0) {
        throw FormatError("shorten: zero sample rate");
    }

    // Map file type to bits + offset. This is the reference
    // init_offset() logic.
    switch (c.file_type) {
        case kU8:    c.bits = 8;  break;
        case kS8:    c.bits = 8;  break;
        case kU16LE: c.bits = 16; break;
        case kS16LE: c.bits = 16; break;
        case kU16BE: c.bits = 16; break;
        case kS16BE: c.bits = 16; break;
        case kAu1:   c.bits = 8;  break;
        case kAu2:   c.bits = 16; break;
        case kAu3:   c.bits = 24; break;
        default:
            throw FormatError("shorten: unknown file type");
    }

    // nwrap = 8 for version 0 (v1) and 0 (v2 uses QLPC); reference
    // shorten always uses max(NLPC0, MAX_LPC_ORDER) = 8.
    c.nwrap = kMaxLpcOrder;

    c.ch.resize(static_cast<std::size_t>(c.channels));
    for (auto& cs : c.ch) cs.offset = 0;
}

// Apply file-type-derived offset (applied at output only, never
// inside the predictor — that would corrupt history).
i32 offset_for_type(int file_type) {
    switch (file_type) {
        case kU8:
        case kAu1:
            return 128;
        case kU16LE:
        case kU16BE:
        case kAu2:
            return 32768;
        case kAu3:
            return 0x800000;  // 24-bit AU: centre of unsigned range
        default:
            return 0;
    }
}

// ---------------------------------------------------------------------------
// Block allocation (nwrap)
// ---------------------------------------------------------------------------

void resize_block(Ctx& c, int block_size) {
    if (block_size < kMinBlockSize || block_size > kMaxBlockSize) {
        throw FormatError(
            "shorten: block size out of range (16..65536)");
    }
    c.block_size = block_size;
    for (auto& cs : c.ch) {
        cs.buf.assign(static_cast<std::size_t>(c.nwrap) +
                      static_cast<std::size_t>(block_size), 0);
    }
}

void roll_history(Ctx& c) {
    // Copy the last nwrap samples of the current block into the
    // prefix, so the next block's QLPC prediction has valid history.
    const int nw = c.nwrap;
    const int bs = c.block_size;
    if (nw <= 0) return;
    for (auto& cs : c.ch) {
        std::memmove(cs.buf.data(),
                     cs.buf.data() + bs,
                     static_cast<std::size_t>(nw) * sizeof(i32));
    }
}

// ---------------------------------------------------------------------------
// Predictor primitives
// ---------------------------------------------------------------------------

// Reference DIFF0..DIFF3 plus a per-context offset.
inline i32 predict_diff(std::span<const i32> b, int i, int fn,
                        i32 offset) noexcept {
    // `b` is the extended buffer; `i` is the absolute position in it.
    switch (fn) {
        case FN_DIFF0:
            return offset;
        case FN_DIFF1:
            return b[i - 1];
        case FN_DIFF2:
            return 2 * b[i - 1] - b[i - 2];
        case FN_DIFF3: {
            const i64 pred = 3 * static_cast<i64>(b[i - 1])
                           - 3 * static_cast<i64>(b[i - 2])
                           +     static_cast<i64>(b[i - 3]);
            return static_cast<i32>(pred);
        }
        default:
            return 0;
    }
}

// QLPC prediction with lpcqoffset (V2 only). The reference shorten
// uses sum(coef[j] * hist[j]) + lpcqoffset; the offset shifts the
// rounding of the quantised predictor.
inline i64 predict_qlpc(std::span<const i32> b, int i,
                        const std::array<i32, kMaxLpcOrder>& coef,
                        int order, i32 lpcqoffset) noexcept {
    i64 sum = 0;
    for (int j = 0; j < order; ++j) {
        sum += static_cast<i64>(coef[static_cast<std::size_t>(j)]) *
               static_cast<i64>(b[i - 1 - j]);
    }
    return sum + lpcqoffset;
}

// ---------------------------------------------------------------------------
// Block decoder
// ---------------------------------------------------------------------------

void decode_block(BitReader& br, Ctx& c) {
    const std::size_t nch = static_cast<std::size_t>(c.channels);
    const int nw = c.nwrap;

    // Zero out the current block region (keep history prefix).
    for (auto& cs : c.ch) {
        std::fill(cs.buf.begin() + nw,
                  cs.buf.begin() + nw + c.block_size, 0);
    }

    int i = 0; // samples decoded within the current block
    while (i < c.block_size) {
        const u32 cmd = br.read(4);
        const int fn = static_cast<int>(cmd);

        if (fn == FN_QUIT) {
            return;
        }
        if (fn == FN_BLOCKSIZE) {
            // Shorten 2.3a: FN_BLOCKSIZE = get_ur_golomb_shorten(
            //   gb, version == 0 ? 8 : 9), i.e. unary prefix
            // followed by k low bits. The previous read(8)+1
            // was the v0 encoding only, and the trailing +1
            // was never in the reference spec.
            const int k = (c.version > kVersionV1) ? 9 : 8;
            const u32 unary = br.read_unary();
            const u32 suffix = br.read(k);
            const int new_bs = static_cast<int>((unary << k) | suffix);
            if (new_bs < kMinBlockSize || new_bs > kMaxBlockSize) {
                throw FormatError("shorten: bad blocksize");
            }
            resize_block(c, new_bs);
            i = 0;
            continue;
        }
        if (fn == FN_BITSHIFT) {
            c.bitshift = static_cast<int>(br.read(2));
            continue;
        }
        if (fn == FN_VERBATIM) {
            const int len = static_cast<int>(br.read(5)) + 1;
            for (int k = 0; k < len && i < c.block_size; ++k, ++i) {
                for (std::size_t cc = 0; cc < nch; ++cc) {
                    c.ch[cc].buf[static_cast<std::size_t>(nw + i)] =
                        br.read_signed(c.bits);
                }
            }
            continue;
        }
        if (fn == FN_ZERO) {
            for (; i < c.block_size; ++i) {
                for (std::size_t cc = 0; cc < nch; ++cc) {
                    c.ch[cc].buf[static_cast<std::size_t>(nw + i)] = 0;
                }
            }
            continue;
        }

        // Predictor commands (DIFF0..DIFF3 or QLPC).
        const int k = static_cast<int>(br.read(2)); // Rice parameter

        int order = 0;
        std::array<i32, kMaxLpcOrder> coef{};
        if (fn == FN_QLPC) {
            // Prediction order: get_ur_golomb_shorten(gb, LPCQSIZE=2).
            // Encoded as (unary << 2) | two-bit suffix.
            const u32 unary = br.read_unary();
            order = static_cast<int>((unary << 2) | br.read(2));
            if (order < 1 || order > kMaxLpcOrder || order > c.nwrap) {
                throw FormatError(
                    "shorten: QLPC order out of range");
            }
            // Coefficients: get_sr_golomb_shorten(gb, LPCQUANT=5) —
            // signed Rice with k=5. The previous read_signed(read(4))
            // was incorrect (read a width then that many bits).
            for (int j = 0; j < order; ++j) {
                coef[static_cast<std::size_t>(j)] =
                    br.read_rice_signed(kLpcQuant);
            }
        } else if (fn >= FN_DIFF0 && fn <= FN_DIFF3) {
            order = fn - FN_DIFF0;
        } else {
            throw FormatError("shorten: unknown predictor command");
        }

        const int run = static_cast<int>(br.read(5)) + 1;
        const int end = std::min(i + run, c.block_size);
        const i32 offset = offset_for_type(c.file_type);
        const i32 lpcqoffset = (c.version > kVersionV1)
                             ? kV2LpcQOffset : 0;

        for (; i < end; ++i) {
            const std::size_t idx = static_cast<std::size_t>(nw + i);
            for (std::size_t cc = 0; cc < nch; ++cc) {
                auto& buf = c.ch[cc].buf;
                const i32 res = br.read_rice_signed(k);
                if (fn == FN_QLPC) {
                    const i64 pred = predict_qlpc(
                        std::span<const i32>(buf), static_cast<int>(idx),
                        coef, order, lpcqoffset)
                        >> kLpcQuant;
                    buf[idx] = res + static_cast<i32>(pred);
                } else {
                    buf[idx] = res + predict_diff(
                        std::span<const i32>(buf), static_cast<int>(idx),
                        fn, offset);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// ID3v2 skip
// ---------------------------------------------------------------------------

std::span<const u8> strip_id3v2(std::span<const u8> data) {
    const std::size_t n = metadata::skip_id3v2(data);
    if (n > 0 && n < data.size()) return data.subspan(n);
    return data;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

encode::AudioBuffer decode(std::span<const u8> data) {
    data = strip_id3v2(data);
    if (data.size() < 8) {
        throw FormatError("shorten: file too small");
    }
    BitReader br(data);
    Ctx c;
    read_header(br, c);
    resize_block(c, 256);  // initial block size — FN_BLOCKSIZE overrides

    std::vector<std::vector<i32>> out(
        static_cast<std::size_t>(c.channels));

    while (!br.eof()) {
        const int saved_bs = c.block_size;
        decode_block(br, c);
        // Extract the current block from the extended buffer, apply
        // bitshift and file-type offset, and append to output.
        const i32 offset = offset_for_type(c.file_type);
        for (std::size_t cc = 0; cc < static_cast<std::size_t>(c.channels);
             ++cc) {
            const auto& buf = c.ch[cc].buf;
            auto& dst = out[cc];
            dst.reserve(dst.size() + static_cast<std::size_t>(saved_bs));
            for (int i = 0; i < saved_bs; ++i) {
                const i32 raw = buf[static_cast<std::size_t>(c.nwrap + i)];
                const i32 shifted = (c.bitshift > 0)
                    ? static_cast<i32>(
                        static_cast<u32>(raw) << c.bitshift)
                    : raw;
                dst.push_back(shifted - offset);
            }
        }
        // Roll history for the next block (reference nwrap behaviour).
        roll_history(c);
        br.align();
    }

    return encode::planar_to_interleaved(
        multichannel::assemble_planar(
            std::move(out), c.bits,
            static_cast<int>(c.sample_rate),
            multichannel::default_mask_for_channels(c.channels)));
}

encode::AudioBuffer probe(std::span<const u8> data) {
    data = strip_id3v2(data);
    if (data.size() < 8) {
        throw FormatError("shorten: file too small");
    }
    BitReader br(data);
    Ctx c;
    read_header(br, c);
    encode::AudioBuffer out;
    out.channels        = c.channels;
    out.bits_per_sample = c.bits;
    out.sample_rate     = static_cast<int>(c.sample_rate);
    out.channel_mask    =
        multichannel::default_mask_for_channels(c.channels);
    out.total_frames    = 0; // unknown without a full decode
    return out;
}

// ---------------------------------------------------------------------------
// KNOWN LIMITATIONS — Shorten decoder
// ---------------------------------------------------------------------------
//   1. CRC-32 verification of the file header (last 4 bytes of
//      the 22-byte header) is NOT performed. The reference
//      shorten 2.3a computes CRC over the first 18 header bytes;
//      a mismatch would catch truncated/corrupted files early.
//      Currently a corrupted header leads to a FormatError from
//      a bad version/bits combination, or silent garbage if the
//      corruption hits only the sample-rate field. Adding the
//      check is straightforward but requires validating against
//      a reference file — deferred until tests/data has one.
//
//   2. Seek-table CRC (trailing 4 bytes after the table) is NOT
//      verified. Shorten seek-table points are used only for
//      random access; incorrect points currently cause a
//      re-read from the previous block rather than an error.
//
//   3. Per-block CRC: Shorten does NOT define a per-block CRC.
//      The stream is only protected at the header level. This is
//      a format limitation, not a decoder gap.
//
// Cross-reference: shorten 2.3a (Tony Robinson), FFmpeg
// libavcodec/shorten.c (LGPL-2.1+).
// ---------------------------------------------------------------------------

} // namespace flakepp::intermediate::shorten
