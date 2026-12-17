// Flake++ — intermediate/shorten.cpp
// reference-faithful Shorten core: ported from FFmpeg libavcodec/shorten.c
// (LGPL-2.1+), rewritten for C++23. See NOTICE.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/shorten.hpp"
#include "flakepp/intermediate/multichannel.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/extended80.hpp"
#include "flakepp/core.hpp"
#include "flakepp/bitstream_msb.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::shorten {
namespace {
constexpr int FN_DIFF0 = 0, FN_DIFF1 = 1, FN_DIFF2 = 2, FN_DIFF3 = 3,
              FN_QUIT = 4, FN_BLOCKSIZE = 5, FN_BITSHIFT = 6,
              FN_QLPC = 7, FN_ZERO = 8, FN_VERBATIM = 9;
constexpr int ULONGSIZE = 2, TYPESIZE = 4, CHANSIZE = 0, LPCQSIZE = 2,
              ENERGYSIZE = 3, BITSHIFTSIZE = 2, FNSIZE = 2,
              VERBATIM_CKSIZE_SIZE = 5, VERBATIM_BYTE_SIZE = 8,
              LPCQUANT = 5, NWRAP = 3, DEFAULT_BLOCK_SIZE = 256;

class BitReader : public flakepp::bitstream::MsbReaderBase {
public:
    explicit BitReader(std::span<const u8> d) : MsbReaderBase(d) {}
    u32 read(int n) { return read_bits(n); }
    u32 ur_golomb(int k) {
        u32 q = 0;
        while (read(1) == 0) {
            if (++q > 1'000'000u) {
                throw FormatError("shorten: unary runaway");
            }
        }
        return (q << k) | read(k);
    }
    i32 sr_golomb(int k) {
        const u32 v = ur_golomb(k);
        return static_cast<i32>((v >> 1) ^ (0u - (v & 1u)));
    }
    u32 get_uint(int k, int version) {
        if (version != 0) {
            k = static_cast<int>(ur_golomb(ULONGSIZE));
            if (k > 31) throw FormatError("shorten: bad uint width");
        }
        return ur_golomb(k);
    }
    void skip_bytes(int n) { for (int i = 0; i < n; ++i) read(8); }
};

struct Ctx {
    int version = 0, channels = 1, ftype = 0, bits = 16;
    int blocksize = DEFAULT_BLOCK_SIZE, nwrap = NWRAP, nmean = 0;
    int bitshift = 0, lpcqoffset = 0;
    u32 sample_rate = 44100;
    std::vector<std::vector<i32>> decoded;   // [nwrap + blocksize]
    std::vector<std::vector<i32>> offset;    // [max(1,nmean)]
};

void alloc_buffers(Ctx& c) {
    c.decoded.assign(static_cast<std::size_t>(c.channels),
        std::vector<i32>(static_cast<std::size_t>(c.nwrap + c.blocksize), 0));
    const int nm = std::max(1, c.nmean);
    const i32 mean = (c.ftype == 2) ? 0x80 : 0;   // TYPE_U8
    c.offset.assign(static_cast<std::size_t>(c.channels),
                    std::vector<i32>(static_cast<std::size_t>(nm), mean));
}

void parse_embedded_header(Ctx& c, const std::vector<u8>& h) {
    if (h.size() >= 44 && std::memcmp(h.data(), "RIFF", 4) == 0) {
        std::size_t p = 12;
        while (p + 8 <= h.size()) {
            const u32 sz = u32(h[p+4]) | (u32(h[p+5]) << 8) |
                           (u32(h[p+6]) << 16) | (u32(h[p+7]) << 24);
            if (std::memcmp(h.data() + p, "fmt ", 4) == 0 && p + 8 + 16 <= h.size()) {
                const u8* f = h.data() + p + 8;
                c.sample_rate = u32(f[4]) | (u32(f[5]) << 8) |
                                (u32(f[6]) << 16) | (u32(f[7]) << 24);
                return;
            }
            p += 8 + sz + (sz & 1);
        }
    } else if (h.size() >= 30 && std::memcmp(h.data(), "FORM", 4) == 0) {
        std::size_t p = 12;
        while (p + 8 <= h.size()) {
            const u32 sz = (u32(h[p+4]) << 24) | (u32(h[p+5]) << 16) |
                           (u32(h[p+6]) << 8) | u32(h[p+7]);
            if (std::memcmp(h.data() + p, "COMM", 4) == 0 && p + 8 + 18 <= h.size()) {
                c.sample_rate = static_cast<u32>(
                    extended80::read(h.data() + p + 8 + 8));
                return;
            }
            p += 8 + sz + (sz & 1);
        }
    }
}

void read_header(BitReader& br, Ctx& c) {
    if (br.read(32) != 0x616A6B67u) throw FormatError("shorten: missing 'ajkg'");
    c.version = static_cast<int>(br.read(8));
    if (c.version > 2) throw FormatError("shorten: unsupported version");
    c.ftype = static_cast<int>(br.get_uint(TYPESIZE, c.version));
    if (c.ftype < 1 || c.ftype > 6) throw FormatError("shorten: unknown audio type");
    c.bits = (c.ftype <= 2) ? 8 : 16;
    c.channels = static_cast<int>(br.get_uint(CHANSIZE, c.version));
    if (c.channels < 1 || c.channels > 8)
        throw FormatError("shorten: channel count out of range");
    int maxnlpc = 0;
    if (c.version > 0) {
        c.blocksize = static_cast<int>(br.get_uint(8, c.version));
        if (c.blocksize < 1 || c.blocksize > 65535)
            throw FormatError("shorten: bad blocksize");
        maxnlpc = static_cast<int>(br.get_uint(LPCQSIZE, c.version));
        if (maxnlpc > 1024) throw FormatError("shorten: maxnlpc too large");
        c.nmean = static_cast<int>(br.get_uint(0, c.version));
        if (c.nmean > 32768) throw FormatError("shorten: nmean too large");
        const int skip = static_cast<int>(br.get_uint(1, c.version));
        br.skip_bytes(skip);
    }
    c.nwrap = std::max(NWRAP, maxnlpc);
    c.lpcqoffset = (c.version > 1) ? (1 << LPCQUANT) : 0;
    if (br.ur_golomb(FNSIZE) != static_cast<u32>(FN_VERBATIM))
        throw FormatError("shorten: missing verbatim header section");
    const int hsz = static_cast<int>(br.ur_golomb(VERBATIM_CKSIZE_SIZE));
    if (hsz < 44 || hsz >= 16384) throw FormatError("shorten: bad header size");
    std::vector<u8> hdr(static_cast<std::size_t>(hsz));
    for (int i = 0; i < hsz; ++i)
        hdr[static_cast<std::size_t>(i)] =
            static_cast<u8>(br.ur_golomb(VERBATIM_BYTE_SIZE));
    parse_embedded_header(c, hdr);
    alloc_buffers(c);
}

const std::array<std::array<i32, 3>, 4> kFixed = {{
    {{0, 0, 0}}, {{1, 0, 0}}, {{2, -1, 0}}, {{3, -3, 1}}
}};

void decode_subframe(BitReader& br, Ctx& c, int cmd, int channel,
                     int residual_size, i32 coffset) {
    auto& dec = c.decoded[static_cast<std::size_t>(channel)];
    const int nw = c.nwrap, bs = c.blocksize;
    std::array<i32, 1024> coeffs{};
    int pred_order = 0, qshift = 0;
    const i32* coef = nullptr;
    if (cmd == FN_QLPC) {
        pred_order = static_cast<int>(br.ur_golomb(LPCQSIZE));
        if (pred_order > c.nwrap || pred_order > 1024)
            throw FormatError("shorten: bad pred_order");
        for (int i = 0; i < pred_order; ++i)
            coeffs[static_cast<std::size_t>(i)] = br.sr_golomb(LPCQUANT);
        coef = coeffs.data(); qshift = LPCQUANT;
        if (coffset)
            for (int i = nw - pred_order; i < nw; ++i)
                dec[static_cast<std::size_t>(i)] -= coffset;
    } else if (cmd >= FN_DIFF0 && cmd <= FN_DIFF3) {
        pred_order = cmd; coef = kFixed[static_cast<std::size_t>(cmd)].data();
    }
    const i32 init = pred_order ? (cmd == FN_QLPC ? c.lpcqoffset : 0) : coffset;
    for (int i = 0; i < bs; ++i) {
        i64 sum = init;
        for (int j = 0; j < pred_order; ++j)
            sum += static_cast<i64>(coef[j]) *
                   dec[static_cast<std::size_t>(nw + i - j - 1)];
        dec[static_cast<std::size_t>(nw + i)] =
            br.sr_golomb(residual_size) + static_cast<i32>(sum >> qshift);
    }
    if (cmd == FN_QLPC && coffset)
        for (int i = 0; i < bs; ++i)
            dec[static_cast<std::size_t>(nw + i)] += coffset;
}
} // namespace

encode::AudioBuffer decode(std::span<const u8> data) {
    const std::size_t id3 = metadata::skip_id3v2(data);
    if (id3 > 0 && id3 < data.size()) data = data.subspan(id3);
    if (data.size() < 8) throw FormatError("shorten: file too small");
    BitReader br(data);
    Ctx c;
    read_header(br, c);
    std::vector<std::vector<i32>> out(static_cast<std::size_t>(c.channels));
    bool quit = false;
    while (!br.eof() && !quit) {
        int chan = 0;
        while (chan < c.channels && !br.eof()) {
            const int cmd = static_cast<int>(br.ur_golomb(FNSIZE));
            if (cmd > FN_VERBATIM) throw FormatError("shorten: unknown function");
            if (cmd == FN_QUIT) { quit = true; break; }
            if (cmd == FN_VERBATIM) {
                const int len = static_cast<int>(br.ur_golomb(VERBATIM_CKSIZE_SIZE));
                br.skip_bytes(len);
                continue;
            }
            if (cmd == FN_BITSHIFT) {
                c.bitshift = static_cast<int>(br.ur_golomb(BITSHIFTSIZE));
                if (c.bitshift > 32) throw FormatError("shorten: bad bitshift");
                continue;
            }
            if (cmd == FN_BLOCKSIZE) {
                int k = 0; while ((1 << k) < c.blocksize) ++k;
                const int nbs = static_cast<int>(br.get_uint(k, c.version));
                if (nbs < 1 || nbs > c.blocksize)
                    throw FormatError("shorten: bad blocksize change");
                c.blocksize = nbs;
                alloc_buffers(c);
                continue;
            }
            int residual_size = 0;
            if (cmd != FN_ZERO) {
                residual_size = static_cast<int>(br.ur_golomb(ENERGYSIZE));
                if (c.version == 0) --residual_size;
                if (residual_size < 0 || residual_size > 30)
                    throw FormatError("shorten: bad residual size");
            }
            auto& off = c.offset[static_cast<std::size_t>(chan)];
            i32 coffset = 0;
            if (c.nmean == 0) {
                coffset = off[0];
            } else {
                i64 sum = (c.version < 2) ? 0 : c.nmean / 2;
                for (int i = 0; i < c.nmean; ++i)
                    sum += off[static_cast<std::size_t>(i)];
                coffset = static_cast<i32>(sum / c.nmean);
                if (c.version >= 2 && c.bitshift)
                    coffset = coffset >> c.bitshift;
            }
            auto& dec = c.decoded[static_cast<std::size_t>(chan)];
            if (cmd == FN_ZERO) {
                for (int i = 0; i < c.blocksize; ++i)
                    dec[static_cast<std::size_t>(c.nwrap + i)] = 0;
            } else {
                decode_subframe(br, c, cmd, chan, residual_size, coffset);
            }
            if (c.nmean > 0) {
                i64 sum = (c.version < 2) ? 0 : c.blocksize / 2;
                for (int i = 0; i < c.blocksize; ++i)
                    sum += dec[static_cast<std::size_t>(c.nwrap + i)];
                for (int i = 1; i < c.nmean; ++i)
                    off[static_cast<std::size_t>(i - 1)] =
                        off[static_cast<std::size_t>(i)];
                off[static_cast<std::size_t>(c.nmean - 1)] =
                    static_cast<i32>((sum / c.blocksize) *
                        (c.version < 2 ? 1 : (i64{1} << c.bitshift)));
            }
            for (int i = 0; i < c.nwrap; ++i)
                dec[static_cast<std::size_t>(i)] =
                    dec[static_cast<std::size_t>(c.blocksize + i)];
            auto& dst = out[static_cast<std::size_t>(chan)];
            dst.reserve(dst.size() + static_cast<std::size_t>(c.blocksize));
            for (int i = 0; i < c.blocksize; ++i) {
                i32 s = dec[static_cast<std::size_t>(c.nwrap + i)];
                if (c.bitshift && c.bitshift < 32)
                    s = static_cast<i32>(static_cast<u32>(s) << c.bitshift);
                else if (c.bitshift == 32) s = 0;
                if (c.ftype == 2) s -= 0x80;   // TYPE_U8 -> signed convention
                dst.push_back(s);
            }
            ++chan;
        }
    }
    return encode::planar_to_interleaved(
        multichannel::assemble_planar(std::move(out), c.bits,
            static_cast<int>(c.sample_rate),
            multichannel::default_mask_for_channels(c.channels)));
}

encode::AudioBuffer probe(std::span<const u8> data) {
    const std::size_t id3 = metadata::skip_id3v2(data);
    if (id3 > 0 && id3 < data.size()) data = data.subspan(id3);
    if (data.size() < 8) throw FormatError("shorten: file too small");
    BitReader br(data);
    Ctx c;
    read_header(br, c);
    encode::AudioBuffer out;
    out.channels        = c.channels;
    out.bits_per_sample = c.bits;
    out.sample_rate     = static_cast<int>(c.sample_rate);
    out.channel_mask    = multichannel::default_mask_for_channels(c.channels);
    out.total_frames    = 0;
    return out;
}
} // namespace flakepp::intermediate::shorten
