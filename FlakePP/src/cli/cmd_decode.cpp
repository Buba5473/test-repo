// Flake++ — main.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/region_decoder.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/encode/lossy_config.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/simd.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/stereo.hpp"
#include <iterator>
#if defined(_WIN32)
#  include <io.h>
#else
#  include <unistd.h>
#endif
#include "flakepp/metadata.hpp"
#include "flakepp/split.hpp"
#include "flakepp/config.hpp"
#include "flakepp/glob.hpp"
#include "flakepp/signal.hpp"
#include "flakepp/i18n.hpp"
#include "flakepp/presets.hpp"
#include "flakepp/replaygain.hpp"
#include "self_test.hpp"
#include "flakepp/wav_writer.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/cue.hpp"
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/io.hpp"
#include "flakepp/aiff.hpp"
#include "flakepp/caf.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/metadata/wave_metadata.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "options.hpp"
#include "output.hpp"
#include "batch.hpp"
#include "commands.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;


// ===========================================================================
// main
// ===========================================================================


// ===========================================================================
// cmd_decode — FLAC (native or Ogg) -> WAV
// ===========================================================================
namespace {

flakepp::decode::DecodedStream decode_flac_bytes(
    std::vector<flakepp::u8> data, bool verify_md5) {
    // Skip ID3v2 prefix: taggers sometimes
    // prepend it to FLAC files. parse_flac()
    // and verify_flac() already do this; the
    // CLI decode path did not, so such files
    // failed decode even though `verify`
    // accepted them.
    {
        const std::size_t id3 =
            flakepp::metadata::skip_id3v2(
                std::span<const flakepp::u8>(
                    data.data(), data.size()));
        if (id3 > 0 && id3 < data.size()) {
            data.erase(
                data.begin(),
                data.begin() +
                    static_cast<std::ptrdiff_t>(id3));
        }
    }
    if (data.size() >= 4 && data[0] == 'O' && data[1] == 'g' &&
        data[2] == 'g' && data[3] == 'S') {
        try {
            flakepp::ogg::ChainedInfo info;
            data = flakepp::ogg::unwrap_flac_chained(data, &info);
            if (info.links.size() != 1) {
                fail("decode: multi-link Ogg not supported; run "
                     "'flakepp ogg --action unwrap' first");
            }
        } catch (const flakepp::FlakeError& e) {
            fail(std::string("decode: ") + e.what());
        }
    }

    flakepp::metadata::BlockWalk walk;
    try {
        walk = flakepp::metadata::walk_metadata(data);
    } catch (const flakepp::FormatError& e) {
        fail(std::string("decode: ") + e.what());
    }
    if (!walk.found_streaminfo) fail("decode: missing STREAMINFO");

    const auto si = flakepp::metadata::StreamInfo::parse(
        std::span<const flakepp::u8>(
            data.data() + walk.streaminfo_body_pos,
            walk.streaminfo_body_len));

    auto ds = flakepp::decode::decode_stream(data);
    if (ds.channels == 0) fail("decode: cannot parse STREAMINFO");

    if (verify_md5) {
        static constexpr flakepp::u8 kZeroMd5[16] = {};
        if (std::memcmp(si.md5.data(), kZeroMd5, 16) != 0) {
            const auto actual = flakepp::compute_audio_md5_digest(
                ds.samples, si.bits_per_sample);
            if (std::memcmp(actual.data(), si.md5.data(), 16) != 0) {
                fail("decode: MD5 mismatch (corrupt stream)");
            }
        }
    }
    return ds;
}

} // namespace


int cmd_decode(const Options& opt) {
    const bool use_stdin  = (opt.input == "-");
    const bool use_stdout = (opt.output == "-");
    if (!use_stdin) ensure_input_exists(opt.input);
    if (!use_stdout) {
        if (opt.output.empty()) fail("decode: missing output file");
        ensure_output_writable(opt.output, opt.force);
    }

    // --decode-range: native-FLAC-only region decode using
    // the SFBAudioEngine-inspired RegionDecoder. Parses
    // START:END, strips ID3v2, then decodes only the
    // requested sample range.
    if (!opt.decode_range.empty()) {
        const auto colon = opt.decode_range.find(':');
        if (colon == std::string::npos) {
            fail("--decode-range: expected START:END");
        }
        u64 rs = 0, re = 0;
        try {
            rs = std::stoull(opt.decode_range.substr(0, colon));
            re = std::stoull(opt.decode_range.substr(colon + 1));
        } catch (...) {
            fail("--decode-range: expected numeric START:END");
        }
        if (rs >= re) fail("--decode-range: START must be < END");
        std::vector<flakepp::u8> blob;
        if (use_stdin) blob = slurp_stream(std::cin);
        else blob = flakepp::io::read_all(opt.input);
        const std::size_t id3 = flakepp::metadata::skip_id3v2(
            std::span<const flakepp::u8>(blob.data(), blob.size()));
        if (id3 > 0 && id3 < blob.size()) {
            blob.erase(blob.begin(),
                       blob.begin() + static_cast<std::ptrdiff_t>(id3));
        }
        if (blob.size() < 4 || blob[0] != 'f' || blob[1] != 'L' ||
            blob[2] != 'a' || blob[3] != 'C') {
            fail("--decode-range: native FLAC only "
                 "(use 'flakepp ogg --action unwrap' first)");
        }
        flakepp::decode::RegionDecoder reader(
            std::span<const flakepp::u8>(blob.data(), blob.size()),
            rs, re);
        std::vector<flakepp::i32> out_samples;
        int ch = 0, bps = 0, sr = 0;
        const auto info = reader.info();
        ch  = info.channels;
        bps = info.bits_per_sample;
        sr  = info.sample_rate;
        while (!reader.eof()) {
            auto fr = reader.nextFrame();
            if (fr.channels == 0) break;
            out_samples.insert(out_samples.end(),
                               fr.samples.begin(), fr.samples.end());
        }
        flakepp::decode::WavWriteOptions wopts;
        wopts.channels = ch;
        wopts.bits_per_sample = bps;
        wopts.sample_rate = sr;
        if (use_stdout) {
            flakepp::decode::write_wav(std::cout, out_samples, wopts);
        } else {
            flakepp::decode::write_wav(opt.output, out_samples, wopts);
        }
        if (!opt.quiet) {
            std::printf("  range decoded     : [%llu, %llu) of samples\n",
                static_cast<unsigned long long>(rs),
                static_cast<unsigned long long>(re));
            std::printf("  written           : %zu samples\n",
                out_samples.size() / static_cast<std::size_t>(ch ? ch : 1));
        }
        return 0;
    }
flakepp::decode::DecodedStream ds;
    if (use_stdin) {
        const bool v = opt.md5_check_decode;
        auto raw = slurp_stream(std::cin);
        ds = decode_flac_bytes(std::move(raw), v);
    } else {
        ds = decode_flac_bytes(
                    flakepp::io::read_all(opt.input),
                    opt.md5_check_decode);
    }

    if (ds.damaged_frames > 0 && !opt.quiet) {
        std::fprintf(stderr,
            "flakepp: decode: %zu damaged frame(s) skipped\n",
            ds.damaged_frames);
    }
    const std::string fmt = opt.output_format.empty()
        ? "wav" : opt.output_format;
    if (fmt == "aiff") {
        if (use_stdout) {
            fail("decode: AIFF output requires a file path (-o FILE)");
        }
        flakepp::aiff::write_aiff(opt.output, ds.samples,
                                  ds.channels, ds.bits_per_sample,
                                  ds.sample_rate);
    } else if (fmt == "caf") {
        if (use_stdout) {
            fail("decode: CAF output requires a file path (-o FILE)");
        }
        flakepp::caf::write_caf(opt.output, ds.samples,
                                ds.channels, ds.bits_per_sample,
                                ds.sample_rate);
    } else {
        flakepp::decode::WavWriteOptions wopts;
        wopts.channels        = ds.channels;
        wopts.bits_per_sample = ds.bits_per_sample;
        wopts.sample_rate     = ds.sample_rate;
        // Restore original WAV non-PCM chunks if present.
        flakepp::metadata::wave_preserve::Chunks preserved;
        if (opt.preserve_wave && !use_stdin) {
            const auto flac_bytes = flakepp::io::read_all(opt.input);
            (void)flakepp::metadata::wave_preserve::extract_from_flac(
                std::span<const flakepp::u8>(flac_bytes.data(),
                                             flac_bytes.size()),
                preserved);
        }
        if (use_stdout) {
            flakepp::decode::write_wav(std::cout, ds.samples, wopts);
        } else {
            flakepp::decode::write_wav(
            opt.output, ds.samples, wopts,
            std::span<const flakepp::u8>(preserved.head.data(),
                                         preserved.head.size()),
            std::span<const flakepp::u8>(preserved.tail.data(),
                                         preserved.tail.size()));
        }
    }

    if (!opt.quiet) {
        std::printf("  decoded           : %zu frames, %zu samples\n",
                    ds.frames_seen, ds.samples.size() /
                        static_cast<std::size_t>(ds.channels));
        std::printf("  format            : %d Hz / %d ch / %d bps\n",
                    ds.sample_rate, ds.channels, ds.bits_per_sample);
        std::printf("  output            : %s\n", opt.output.c_str());
    }
    return 0;
}

int cmd_apply_correction(const Options& opt) {
    ensure_input_exists(opt.input);
    if (opt.output.empty()) fail("apply-correction: missing output file");
    if (opt.hybrid_correction_path.empty()) {
        fail("apply-correction: --with-correction PATH is required");
    }
    ensure_input_exists(opt.hybrid_correction_path);

    auto ds = decode_flac_bytes(flakepp::io::read_all(opt.input),
                                /*verify_md5=*/false);

    flakepp::lossy::hybrid::HybridCorrection corr;
    try {
        corr = flakepp::lossy::hybrid::read_correction_file(
            opt.hybrid_correction_path);
    } catch (const flakepp::FlakeError& e) {
        fail(std::string("apply-correction: ") + e.what());
    }
    flakepp::lossy::hybrid::apply_hybrid(ds.samples, corr);

    flakepp::decode::WavWriteOptions wopts;
    wopts.channels        = ds.channels;
    wopts.bits_per_sample = ds.bits_per_sample;
    wopts.sample_rate     = ds.sample_rate;
    flakepp::decode::write_wav(opt.output, ds.samples, wopts);

    if (!opt.quiet) {
        std::printf("  correction applied: %zu samples\n",
                    ds.samples.size());
        std::printf("  output: %s\n", opt.output.c_str());
    }
    return 0;
}
} // namespace flakepp::cli
