// Flake++ — src/intermediate/alac.cpp
// ALAC (MP4) decoder. Container walk via mp4_atoms; per-sample
// decode via alac_codec::decode_frame. Single source of truth for
// atom parsing (mp4_atoms.cpp) and ALAC bitstream (alac_codec.cpp);
// this file is the composition layer.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/alac.hpp"
#include "flakepp/intermediate/alac_codec.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/mp4_atoms.hpp"
#include "flakepp/bytes.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace flakepp::intermediate::alac {

namespace {

using namespace mp4;
using flakepp::bytes::rd_be32;

struct Mp4Track {
    alac_codec::Cookie cookie;
    std::vector<u32> sample_sizes;
    std::vector<u64> chunk_offsets;
    std::vector<u32> stsc_first_chunk;
    std::vector<u32> stsc_samples_per_chunk;
    u32 timescale = 0;
    u64 duration  = 0;
};

bool parse_track_metadata(std::span<const u8> data, const Atom& moov,
                          Mp4Track& trk) {
    const u32 stbl_path[] = { kTrak, kMdia, kMinf, kStbl };
    Atom stbl;
    if (!find_path(data, moov.payload, moov.body, stbl_path, stbl)) {
        return false;
    }
    Atom stsd, stsz, stco, co64, stsc;
    if (!find_child(data, stbl.payload, stbl.body, kStsd, stsd)) return false;
    std::span<const u8> cookie_bytes;
    parse_stsd(data, stsd, &cookie_bytes);
    if (cookie_bytes.empty()) return false;
    try {
        trk.cookie = alac_codec::parse_cookie(cookie_bytes);
    } catch (...) {
        return false;
    }
    if (!find_child(data, stbl.payload, stbl.body, kStsz, stsz)) return false;
    parse_stsz(data, stsz, trk.sample_sizes);
    if (find_child(data, stbl.payload, stbl.body, kStco, stco)) {
        parse_stco(data, stco, trk.chunk_offsets);
    } else if (find_child(data, stbl.payload, stbl.body, kCo64, co64)) {
        parse_co64(data, co64, trk.chunk_offsets);
    } else {
        return false;
    }
    if (!find_child(data, stbl.payload, stbl.body, kStsc, stsc)) return false;
    parse_stsc(data, stsc, trk.stsc_first_chunk, trk.stsc_samples_per_chunk);

    const u32 mdhd_path[] = { kTrak, kMdia, kMdhd };
    Atom mdhd;
    if (find_path(data, moov.payload, moov.body, mdhd_path, mdhd)
        && mdhd.body >= 20) {
        const u8* p = data.data() + mdhd.payload;
        if (p[0] == 0) {
            trk.timescale = rd_be32(p + 12);
            trk.duration  = rd_be32(p + 16);
        } else if (p[0] == 1 && mdhd.body >= 32) {
            trk.timescale = rd_be32(p + 20);
            trk.duration  = (u64(rd_be32(p + 24)) << 32) | rd_be32(p + 28);
        }
    }
    return true;
}

} // namespace

encode::AudioBuffer decode(std::span<const u8> data) {
    Atom ftyp;
    if (!read_atom(data, 0, ftyp) || ftyp.type != kFtyp) {
        throw FormatError("alac: missing ftyp atom");
    }
    Atom moov, mdat;
    bool have_moov = false, have_mdat = false;
    std::size_t off = 0;
    while (off + 8 <= data.size()) {
        Atom a;
        if (!read_atom(data, off, a)) break;
        if (a.type == kMoov) { moov = a; have_moov = true; }
        if (a.type == kMdat) { mdat = a; have_mdat = true; }
        off += a.size;
    }
    if (!have_moov || !have_mdat) {
        throw FormatError("alac: missing moov or mdat atom");
    }

    Mp4Track trk;
    if (!parse_track_metadata(data, moov, trk)) {
        throw FormatError("alac: cannot parse audio track");
    }
    const auto samples = enumerate_samples(
        trk.chunk_offsets, trk.sample_sizes,
        trk.stsc_first_chunk, trk.stsc_samples_per_chunk);
    if (samples.empty()) {
        throw FormatError("alac: no sample offsets resolved");
    }
    const int n_channels = trk.cookie.num_channels;
    if (n_channels < 1 || n_channels > 8) {
        throw FormatError("alac: channel count out of range");
    }

    std::vector<std::vector<i32>> out_planes(
        static_cast<std::size_t>(n_channels));
    for (const auto& [sample_off, sample_len] : samples) {
        if (sample_off + sample_len > data.size()
            || sample_off + sample_len > mdat.payload + mdat.body) {
            throw FormatError("alac: sample extends past mdat");
        }
        auto frame = decode_frame(
            std::span<const u8>(data.data() + sample_off, sample_len),
            trk.cookie);
        for (int c = 0; c < frame.channels; ++c) {
            auto& dst = out_planes[static_cast<std::size_t>(c)];
            dst.reserve(dst.size()
                        + static_cast<std::size_t>(frame.total_frames));
            for (u64 i = 0; i < frame.total_frames; ++i) {
                dst.push_back(frame.samples[
                    i * static_cast<std::size_t>(frame.channels)
                    + static_cast<std::size_t>(c)]);
            }
        }
    }

    encode::PlanarAudioBuffer planar;
    planar.planes          = std::move(out_planes);
    planar.bits_per_sample = trk.cookie.bit_depth;
    planar.sample_rate     = static_cast<int>(trk.cookie.sample_rate);
    planar.total_frames    = planar.planes.empty()
        ? 0 : planar.planes[0].size();
    return encode::planar_to_interleaved(std::move(planar));
}

encode::AudioBuffer probe(std::span<const u8> data) {
    auto buf = decode(data);
    buf.samples.clear();
    buf.samples.shrink_to_fit();
    return buf;
}

encode::AudioBuffer probe_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw IoError("alac: cannot open " + path.string());
    in.seekg(0, std::ios::end);
    const auto fsz = in.tellg();
    if (fsz < 0) throw IoError("alac: cannot get size");
    const u64 file_size = static_cast<u64>(fsz);

    std::vector<u8> moov;
    u64 off = 0;
    while (off + 8 <= file_size) {
        in.seekg(static_cast<std::streamoff>(off));
        u8 hdr[16] = {};
        if (!in.read(reinterpret_cast<char*>(hdr), 8)) break;
        u64 size = (u64(hdr[0]) << 24) | (u64(hdr[1]) << 16)
                 | (u64(hdr[2]) << 8)  |  u64(hdr[3]);
        const u32 type = (u32(hdr[4]) << 24) | (u32(hdr[5]) << 16)
                       | (u32(hdr[6]) << 8)  |  u32(hdr[7]);
        if (size == 1) {
            if (!in.read(reinterpret_cast<char*>(hdr + 8), 8)) break;
            size = (u64(hdr[8]) << 56) | (u64(hdr[9]) << 48)
                 | (u64(hdr[10]) << 40) | (u64(hdr[11]) << 32)
                 | (u64(hdr[12]) << 24) | (u64(hdr[13]) << 16)
                 | (u64(hdr[14]) << 8)  | u64(hdr[15]);
        } else if (size == 0) {
            size = file_size - off;
        }
        if (size < 8 || off + size > file_size) break;
        if (type == kMoov) {
            moov.resize(static_cast<std::size_t>(size));
            in.seekg(static_cast<std::streamoff>(off));
            if (!in.read(reinterpret_cast<char*>(moov.data()),
                         static_cast<std::streamsize>(moov.size()))) {
                throw IoError("alac: cannot read moov atom");
            }
            break;
        }
        off += size;
    }
    if (moov.empty()) throw FormatError("alac: missing moov atom");
    const std::span<const u8> data(moov.data(), moov.size());
    Atom moov_atom;
    if (!read_atom(data, 0, moov_atom)) {
        throw FormatError("alac: malformed moov atom");
    }
    Mp4Track trk;
    if (!parse_track_metadata(data, moov_atom, trk)) {
        throw FormatError("alac: cannot parse audio track");
    }

    encode::AudioBuffer out;
    out.channels        = trk.cookie.num_channels;
    out.bits_per_sample = trk.cookie.bit_depth;
    out.sample_rate     = static_cast<int>(trk.cookie.sample_rate);
    if (trk.timescale > 0 && trk.duration > 0) {
        out.total_frames = (trk.duration * u64(trk.cookie.sample_rate))
                         / trk.timescale;
    } else {
        out.total_frames = u64(trk.sample_sizes.size())
                         * trk.cookie.frame_length;
    }
    return out;
}

} // namespace flakepp::intermediate::alac
