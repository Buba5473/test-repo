// Flake++ — cmd_decode.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"
#include "flakepp/intermediate/wavpack.hpp"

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
// Extract WAVEFORMATEXTENSIBLE_CHANNEL_MASK from the first VorbisComment.
flakepp::u32 mask_from_flac(std::span<const flakepp::u8> blob) {
try {
const auto wk = flakepp::metadata::walk_metadata(blob);
for (const auto& b : wk.blocks) {
if (b.type != 4 || b.length < 4) continue;
const auto vc = flakepp::metadata::VorbisComment::parse(
std::span<const flakepp::u8>(blob.data() + b.offset + 4, b.length - 4));
const auto m = vc.get("WAVEFORMATEXTENSIBLE_CHANNEL_MASK");
if (m) return static_cast<flakepp::u32>(
std::strtoul(m->c_str(), nullptr, 0));
break;
}
} catch (...) {}
return 0;
}
} // namespace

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
            const auto raw = ds.raw_bytes();
flakepp::Md5 raw_md5;
raw_md5.update(raw.data(), raw.size());
const auto actual = raw_md5.finalize();
            if (std::memcmp(actual.data(), si.md5.data(), 16) != 0) {
                fail("decode: MD5 mismatch (corrupt stream)");
            }
        }
    }
    return ds;
}

} // namespace


int cmd_decode(const Options& opt) {
if (opt.max_decode_mem > 0) {
flakepp::decode::set_max_decode_allocation_bytes(
static_cast<std::size_t>(opt.max_decode_mem));
}
    const bool use_stdin  = (opt.input == "-");
    const bool use_stdout = (opt.output == "-");
// WavPack input: native decode, optionally lossless via .wvc correction.
{
bool is_wv = false;
if (!use_stdin) {
std::ifstream probe(opt.input, std::ios::binary);
char m[4] = {};
is_wv = probe.read(m, 4) && std::memcmp(m, "wvpk", 4) == 0;
}
if (is_wv) {
std::vector<flakepp::u8> corr;
if (!opt.hybrid_correction_path.empty())
corr = flakepp::io::read_all(opt.hybrid_correction_path);
auto src = flakepp::io::make_file_source(opt.input);
const auto buf = flakepp::intermediate::wavpack::decode_stream(
*src, std::span<const flakepp::u8>(corr.data(), corr.size()));
flakepp::decode::WavWriteOptions ww;
ww.channels = buf.channels; ww.bits_per_sample = buf.bits_per_sample;
ww.sample_rate = buf.sample_rate; ww.channel_mask = buf.channel_mask;
if (use_stdout) flakepp::decode::write_wav(std::cout, buf.samples, ww);
else flakepp::decode::write_wav(opt.output, buf.samples, ww);
if (!opt.quiet)
std::printf("  decoded (WavPack) : %llu frames\n",
static_cast<unsigned long long>(buf.total_frames));
return 0;
}
}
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
        if (blob.size() >= 4 && std::memcmp(blob.data(), "MAC ", 4) == 0) {
const auto ab = flakepp::intermediate::ape::decode_range(
std::span<const flakepp::u8>(blob.data(), blob.size()), rs, re - rs);
flakepp::decode::WavWriteOptions aw;
aw.channels = ab.channels; aw.bits_per_sample = ab.bits_per_sample;
aw.sample_rate = ab.sample_rate; aw.channel_mask = ab.channel_mask;
if (use_stdout) flakepp::decode::write_wav(std::cout, ab.samples, aw);
else flakepp::decode::write_wav(opt.output, ab.samples, aw);
if (!opt.quiet)
std::printf("  range decoded (APE): %llu frames\n",
static_cast<unsigned long long>(ab.total_frames));
return 0;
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
wopts.channel_mask = mask_from_flac(std::span<const flakepp::u8>(
blob.data(), blob.size()));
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
std::vector<flakepp::u8> src_blob;
if (!use_stdin && (opt.preserve_wave || ds.channels > 2))
src_blob = flakepp::io::read_all(opt.input);
if (!src_blob.empty())
wopts.channel_mask = mask_from_flac(std::span<const flakepp::u8>(
src_blob.data(), src_blob.size()));
        if (opt.preserve_wave && !use_stdin) {
            (void)flakepp::metadata::wave_preserve::extract_from_flac(
std::span<const flakepp::u8>(src_blob.data(), src_blob.size()),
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
