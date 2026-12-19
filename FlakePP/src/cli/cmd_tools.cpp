// Flake++ — cmd_tools.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"
#include "flakepp/metadata/reader.hpp"
#include "flakepp/streaming_decoder.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;

int cmd_info(const Options& opt) {
    ensure_input_exists(opt.input);
    // APE fast-path: detect format from the first 32 bytes.
    // If Monkey's Audio and --ape-verify/--ape-md5 are set,
    // handle here rather than letting parse_flac() fail.
    {
        std::ifstream probe(opt.input, std::ios::binary);
        if (probe) {
            flakepp::u8 head[32] = {};
            probe.read(reinterpret_cast<char*>(head), 32);
            const auto got = static_cast<std::size_t>(probe.gcount());
            probe.close();
            const auto fmt = flakepp::intermediate::detect(
                std::span<const flakepp::u8>(head, got));
            if (fmt == flakepp::intermediate::Format::Monkey) {
                flakepp::u8 ahead[512] = {};
                std::ifstream ain(opt.input, std::ios::binary);
                ain.read(reinterpret_cast<char*>(ahead), sizeof(ahead));
                const auto agot = static_cast<std::size_t>(ain.gcount());
                const auto info = flakepp::intermediate::ape::probe(
                    std::span<const flakepp::u8>(ahead, agot));
                const bool need_blob =
                    opt.ape_tags || opt.ape_verify || opt.ape_md5;
                const auto blob = need_blob
                    ? flakepp::io::read_all(opt.input)
                    : std::vector<flakepp::u8>{};
                std::printf("APE stream info for %s\n", opt.input.c_str());
                std::printf("  channels          : %d\n", info.channels);
                std::printf("  sample_rate       : %d Hz\n", info.sample_rate);
                std::printf("  bits_per_sample   : %d\n", info.bits_per_sample);
                std::printf("  total_frames      : %llu\n",
                    static_cast<unsigned long long>(info.total_frames));
                if (opt.ape_tags) {
                    const auto tags = flakepp::intermediate::ape::read_tags(
                        std::span<const flakepp::u8>(blob.data(), blob.size()));
                    for (const auto& t : tags)
                        std::printf("  %s=%s\n", t.key.c_str(), t.value.c_str());
                }
                if (opt.ape_verify) {
                    const auto r = flakepp::intermediate::ape::verify_structure(
                        std::span<const flakepp::u8>(blob.data(), blob.size()));
                    std::printf("  structure         : %s\n",
                        r.blocks_ok ? "OK" : "FAILED");
                    std::printf("  blocks verified   : %u\n",
                        r.blocks_verified);
                    if (r.blocks_failed)
                        std::printf("  blocks failed     : %u\n",
                            r.blocks_failed);
                }
                if (opt.ape_md5) {
                    const auto r = flakepp::intermediate::ape::compute_md5(
                        std::span<const flakepp::u8>(blob.data(), blob.size()));
                    if (r.computed_md5) {
                        std::printf("  audio MD5         : ");
                        for (auto b : *r.computed_md5)
                            std::printf("%02x", b);
                        std::printf("\n");
                    } else {
                        std::printf("  audio MD5         : failed\n");
                    }
                }
                return 0;
            }
        }
    }

    if (opt.info_incremental) {
        std::ifstream in(opt.input, std::ios::binary);
        if (!in) fail("info: cannot open " + opt.input);
        flakepp::u8 head[16] = {};
        in.read(reinterpret_cast<char*>(head), 16);
        std::size_t got = static_cast<std::size_t>(in.gcount());

        // Skip ID3v2 prefix: some taggers prepend it to FLAC files.
        // Compute ID3v2 size from the 10-byte header directly.
        // (skip_id3v2() requires the whole tag in the buffer, which
        // a 16-byte head does not contain for real tags.)
        std::size_t id3_len = 0;
        if (got >= 10 && head[0] == 'I' && head[1] == 'D' && head[2] == '3' &&
            ((head[6] | head[7] | head[8] | head[9]) & 0x80u) == 0) {
            const std::size_t body =
                (static_cast<std::size_t>(head[6]) << 21) |
                (static_cast<std::size_t>(head[7]) << 14) |
                (static_cast<std::size_t>(head[8]) <<  7) |
                 static_cast<std::size_t>(head[9]);
            const std::size_t footer = (head[5] & 0x10u) ? 10u : 0u;
            id3_len = 10 + body + footer;
            in.clear();
            in.seekg(static_cast<std::streamoff>(id3_len));
            in.read(reinterpret_cast<char*>(head), 16);
            got = static_cast<std::size_t>(in.gcount());
        }

        if (got >= 4 && std::memcmp(head, "fLaC", 4) == 0) {
            in.clear();
            in.seekg(static_cast<std::streamoff>(id3_len));
            flakepp::metadata::MetadataStreamParser parser;
            char buf[4096];
            while (in) {
                in.read(buf, sizeof(buf));
                if (in.gcount() > 0) {
                    parser.feed(std::span<const flakepp::u8>(
                        reinterpret_cast<const flakepp::u8*>(buf),
                        static_cast<std::size_t>(in.gcount())));
                }
                if (parser.done()) break;
            }
            std::printf("incremental metadata for %s:\n",
                        opt.input.c_str());
            int idx = 0;
            for (const auto& [type, payload] : parser.blocks()) {
                std::printf("  [%d] type=%d len=%zu\n",
                            idx++, static_cast<int>(type),
                            payload.size());
            }
            return 0;
        }

        const auto fmt = flakepp::intermediate::detect(
            std::span<const flakepp::u8>(head, got));
        if (fmt != flakepp::intermediate::Format::Unknown) {
            if (fmt == flakepp::intermediate::Format::Alac ||
                fmt == flakepp::intermediate::Format::WmaLossless) {
                std::fprintf(stderr,
                    "flakepp: info --incremental: %s requires "
                    "a full header walk (may be slow)\n",
                    flakepp::intermediate::name(fmt));
            }
            try {
                const auto info =
                    flakepp::intermediate::probe_file(opt.input);
                if (opt.info_properties) {
                    const auto blob = flakepp::io::read_all(opt.input);
                    const auto props =
                        flakepp::intermediate::probe_extended(
                            fmt,
                            std::span<const flakepp::u8>(
                                blob.data(), blob.size()));
                    std::printf("  channels          : %d\n", props.channels);
                    std::printf("  bits_per_sample   : %d\n", props.bits_per_sample);
                    std::printf("  sample_rate       : %d Hz\n", props.sample_rate);
                    std::printf("  total_frames      : %llu\n",
                        static_cast<unsigned long long>(props.total_frames));
                    if (props.channel_mask != 0)
                        std::printf("  channel_mask      : 0x%08X\n",
                            props.channel_mask);
                    if (props.encoder_version)
                        std::printf("  encoder_version   : %d\n",
                            *props.encoder_version);
                    if (props.preset)
                        std::printf("  preset            : %d\n",
                            *props.preset);
                    if (props.last_frame_pos)
                        std::printf("  last_frame_pos    : %llu\n",
                            static_cast<unsigned long long>(*props.last_frame_pos));
                    if (props.last_frame_size)
                        std::printf("  last_frame_size   : %u\n",
                            *props.last_frame_size);
                    if (props.md5) {
                        std::printf("  audio MD5         : ");
                        for (auto b : *props.md5)
                            std::printf("%02x", b);
                        std::printf("\n");
                    }
                }
                if (opt.info_properties) {
                    const auto fcaps =
                        flakepp::intermediate::capabilities(fmt);
                    std::printf("  streaming         : %s\n",
                                fcaps.supports_streaming ? "yes" : "no");
                    std::printf("  seek              : %s\n",
                                fcaps.supports_seek ? "yes" : "no");
                }
                if (!opt.info_properties) {
                std::printf("incremental metadata for %s (%s):\n",
                                            opt.input.c_str(),
                                            flakepp::intermediate::name(fmt));
                                std::printf("  channels          : %d\n",
                                            info.channels);
                                std::printf("  bits_per_sample   : %d\n",
                                            info.bits_per_sample);
                                std::printf("  sample_rate       : %d Hz\n",
                                            info.sample_rate);
                                std::printf("  total_frames      : %llu\n",
                                    static_cast<unsigned long long>(info.total_frames));
                }
                std::printf("  samples           : (not decoded)\n");
                return 0;
            } catch (const flakepp::FlakeError& e) {
                fail(std::string("info --incremental: ") + e.what());
            }
        }

        fail("info --incremental: unknown container");
    }

    if (opt.info_stereo_analysis) {
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        if (parsed.channels != 2) {
            fail("info --stereo-analysis: not stereo");
        }
        if (parsed.frames.empty()) {
            fail("info --stereo-analysis: no frames");
        }
        auto fr = flakepp::decode::decode_frame(
            parsed.frames[0], parsed.bits_per_sample);
        const int bs = fr.block_size;
        if (fr.samples.size() <
            static_cast<std::size_t>(bs) * 2) {
            fail("info --stereo-analysis: frame samples too small");
        }
        std::vector<flakepp::i32> L(static_cast<std::size_t>(bs));
        std::vector<flakepp::i32> R(static_cast<std::size_t>(bs));
        for (int i = 0; i < bs; ++i) {
            L[static_cast<std::size_t>(i)] = fr.samples[static_cast<std::size_t>(i) * 2];
            R[static_cast<std::size_t>(i)] = fr.samples[static_cast<std::size_t>(i) * 2 + 1];
        }
        const auto pair = flakepp::stereo::analyze_channel_pair(L, R);
        const char* mode_name = "?";
        switch (pair.suggested) {
            case flakepp::stereo::Mode::Independent: mode_name = "independent"; break;
            case flakepp::stereo::Mode::LeftSide:    mode_name = "left-side";    break;
            case flakepp::stereo::Mode::RightSide:   mode_name = "right-side";   break;
            case flakepp::stereo::Mode::MidSide:     mode_name = "mid-side";     break;
        }
        std::printf("stereo analysis for %s:\n", opt.input.c_str());
        std::printf("  correlation     : %.4f\n", pair.correlation);
        std::printf("  suggested mode  : %s\n", mode_name);
        return 0;
    }

    // Full parse; falls back to metadata-only for chained Ogg files,
    // which parse_flac() rejects ("multi-link chained Ogg FLAC is not
    // supported for recompression").
    std::optional<flakepp::recompress::ParsedFlac> parsed_opt;
    try {
        parsed_opt = flakepp::recompress::parse_flac(opt.input);
    } catch (const flakepp::FlakeError&) {
        // fall through to metadata-only path
    }

    if (!parsed_opt) {
        const flakepp::u64 total =
            flakepp::recompress::find_total_samples(opt.input);
        std::printf("FLAC stream info for %s (metadata only)\n",
                    opt.input.c_str());
        std::printf("  total samples     : %llu\n",
                    static_cast<unsigned long long>(total));
        return 0;
    }

    const auto& parsed = *parsed_opt;

    const char* container = "FLAC (native)";
    {
        std::ifstream probe(opt.input, std::ios::binary);
        char m[4] = {};
        if (probe.read(m, 4)) {
            if (m[0] == 'O' && m[1] == 'g' && m[2] == 'g' && m[3] == 'S')
                container = "Ogg-FLAC";
        }
    }

    const double duration = parsed.sample_rate > 0
        ? static_cast<double>(parsed.total_samples) /
          static_cast<double>(parsed.sample_rate) : 0.0;
    if (opt.json_output) {
        std::printf("{\n"
                    "  \"file\": \"%s\",\n"
                    "  \"container\": \"%s\",\n"
                    "  \"channels\": %d,\n"
                    "  \"sample_rate\": %d,\n"
                    "  \"bits_per_sample\": %d,\n"
                    "  \"total_samples\": %llu,\n"
                    "  \"duration_seconds\": %.6f,\n"
                    "  \"frames\": %zu,\n"
                    "  \"metadata_blocks\": %d,\n"
                    "  \"metadata_bytes\": %zu,\n"
                    "  \"md5\": \"%s\"\n"
                    "}\n",
                    escape_json(opt.input).c_str(), container,
                    parsed.channels, parsed.sample_rate,
                    parsed.bits_per_sample,
                    static_cast<unsigned long long>(parsed.total_samples),
                    duration, parsed.frames.size(),
                    parsed.block_count, parsed.metadata_blocks.size(),
                    parsed.md5.c_str());
        return 0;
    }
    std::printf("FLAC stream info for %s\n", opt.input.c_str());
    std::printf("  container         : %s\n", container);
    std::printf("  channels          : %d\n", parsed.channels);
    std::printf("  sample rate       : %d Hz\n", parsed.sample_rate);
    std::printf("  bits per sample   : %d\n", parsed.bits_per_sample);
    std::printf("  total samples     : %llu\n",
                static_cast<unsigned long long>(parsed.total_samples));
    std::printf("  duration          : %.3f s\n", duration);
    std::printf("  frames            : %zu\n", parsed.frames.size());
    std::printf("  metadata blocks   : %d block(s), %zu bytes\n",
                parsed.block_count, parsed.metadata_blocks.size());
    std::printf("  MD5               : %s\n", parsed.md5.c_str());

if (opt.info_properties) {
// Previously a no-op for native FLAC: the flag only worked on the
// intermediate/incremental path.
try {
const auto blob = flakepp::io::read_all(opt.input);
const std::size_t id3 = flakepp::metadata::skip_id3v2(
std::span<const flakepp::u8>(blob.data(), blob.size()));
const auto body = std::span<const flakepp::u8>(
blob.data() + id3, blob.size() - id3);
const auto wk = flakepp::metadata::walk_metadata(body);
if (wk.found_streaminfo) {
const auto si = flakepp::metadata::StreamInfo::parse(
body.subspan(wk.streaminfo_body_pos, wk.streaminfo_body_len));
std::printf("  min_block_size    : %d\n", si.min_block_size);
std::printf("  max_block_size    : %d\n", si.max_block_size);
std::printf("  min_frame_size    : %d\n", si.min_frame_size);
std::printf("  max_frame_size    : %d\n", si.max_frame_size);
std::printf("  audio_start       : %zu\n", wk.audio_start + id3);
}
} catch (const std::exception& e) {
std::fprintf(stderr, "flakepp: info: properties: %s\n", e.what());
}
}
const auto tags = flakepp::metadata::read_tags(opt.input);
if (!tags.empty()) {
std::printf("  tags:\n");
for (const auto& t : tags)
std::printf("    %s=%s\n", t.key.c_str(), t.value.c_str());
}
return 0;
}

int cmd_verify(const Options& opt) {
if (opt.max_decode_mem > 0) {
struct DecodeMemGuard {
~DecodeMemGuard() { decode::set_max_decode_allocation_bytes(0); }
} decode_mem_guard;
decode::set_max_decode_allocation_bytes(
static_cast<std::size_t>(opt.max_decode_mem));
}
    ensure_input_exists(opt.input);

    if (!opt.quiet) {
        std::cerr << "Verifying " << opt.input << "...\n";
    }

    const bool ok = flakepp::encode::verify_flac(opt.input);
if (opt.verify_detailed && ok) {
try {
const auto blob = flakepp::io::read_all(opt.input);
flakepp::decode::StreamingDecoder sd(
std::span<const flakepp::u8>(blob.data(), blob.size()));
sd.enable_md5_check(true);
sd.set_damage_policy(
flakepp::decode::StreamingDecoder::DamagePolicy::Skip);
sd.set_damage_callback([](const auto& d) {
std::fprintf(stderr, "  damaged frame at sample %llu (%llu samples)\n",
static_cast<unsigned long long>(d.sample_position),
static_cast<unsigned long long>(d.sample_size));
});
while (!sd.eof()) (void)sd.nextFrame();
const auto st = sd.stats();
std::printf("  frames            : %u\n", st.total_frames);
std::printf("  damaged frames    : %zu\n", st.damaged_frames);
std::printf("  md5 verified      : %s\n", st.md5_verified ? "yes" : "no");
std::printf("  md5 matches       : %s\n", st.md5_matches ? "yes" : "no");
std::printf("  last frame bitrate: %u bit/s\n", sd.last_frame_bits());
} catch (...) {}
}
    if (!ok) {
        if (opt.verify_detailed) {
            try {
                const auto parsed = flakepp::recompress::parse_flac(opt.input);
                std::cerr << "  stored MD5        : " << parsed.md5 << "\n";
                std::cerr << "  total_samples     : " << parsed.total_samples << "\n";
                std::cerr << "  frames            : " << parsed.frames.size() << "\n";
            } catch (const std::exception& e) {
                std::cerr << "  (parse also failed: " << e.what() << ")\n";
            }
        }
        std::cerr << "flakepp: verification FAILED for " << opt.input << '\n';
        return 1;
    }

    if (!opt.quiet) {
        std::cout << "OK\n";
    }
    return 0;
}

int cmd_ogg(const Options& opt) {
    ensure_input_exists(opt.input);
    if (opt.output.empty()) fail("ogg: missing output file");
    const std::string action = opt.action.empty() ? "wrap" : opt.action;

    std::vector<flakepp::u8> data;
    try {
        data = flakepp::io::read_all(opt.input);
    } catch (const flakepp::IoError& e) {
        fail(std::string("ogg: ") + e.what());
    }

    std::vector<flakepp::u8> out;
    if (action == "wrap") {
        // Deterministic serial from stream params (same formula the
        // encoder uses, so round-trip is stable).
        const flakepp::u32 serial =
flakepp::ogg::deterministic_serial(0, 0, 0, data.size());
        try {
            out = flakepp::ogg::wrap_flac(data, serial);
        } catch (const flakepp::FlakeError& e) {
            fail(std::string("ogg wrap: ") + e.what());
        }
    } else if (action == "unwrap") {
        flakepp::ogg::ChainedInfo info;
        try {
            out = flakepp::ogg::unwrap_flac_chained(data, &info);
        } catch (const flakepp::FlakeError& e) {
            fail(std::string("ogg unwrap: ") + e.what());
        }
        if (info.links.size() > 1) {
            std::cerr << "flakepp: ogg unwrap: " << info.links.size()
                      << " links concatenated into output\n";
        }
    } else {
        fail("ogg: unknown --action (wrap|unwrap)");
    }

    if (opt.dry_run) {
        std::printf("ogg: --dry-run: would %s %s -> %s "
                    "(%zu -> %zu bytes)\n",
                    action.c_str(), opt.input.c_str(),
                    opt.output.c_str(), data.size(), out.size());
        return 0;
    }
    std::ofstream fout(opt.output, std::ios::binary | std::ios::trunc);
    fout.write(reinterpret_cast<const char*>(out.data()),
               static_cast<std::streamsize>(out.size()));
    if (!fout) fail("ogg: write failed");

    if (!opt.quiet) {
        std::printf("  %s: %zu -> %zu bytes\n",
                    action.c_str(), data.size(), out.size());
    }
    return 0;
}

int cmd_cue(const Options& opt) {
    ensure_input_exists(opt.input);
    const std::string action = opt.action.empty() ? "show" : opt.action;

    flakepp::cue::Album album;
    try {
        album = flakepp::cue::parse_file(opt.input);
    } catch (const flakepp::FlakeError& e) {
        fail(std::string("cue: ") + e.what());
    }

    if (action == "show" || action == "validate") {
        if (opt.dry_run) {
            std::printf("cue %s is read-only; --dry-run has no effect\n",
                        action.c_str());
        }
        std::printf("album: %s\n", album.title.c_str());
        std::printf("performer: %s\n", album.performer.c_str());
        std::printf("tracks: %zu\n", album.tracks.size());
        for (const auto& t : album.tracks) {
            std::printf("  %02d  %-40s start=%llu pregap=%s\n",
                        t.number, t.title.c_str(),
                        static_cast<unsigned long long>(t.start_sample()),
                        t.has_pregap ? "yes" : "no");
        }
        if (action == "validate") {
            bool ok = true;
            for (std::size_t i = 1; i < album.tracks.size(); ++i) {
                if (album.tracks[i].start_sample() <
                    album.tracks[i - 1].start_sample()) {
                    std::fprintf(stderr,
                        "cue: track %d starts before track %d\n",
                        album.tracks[i].number,
                        album.tracks[i - 1].number);
                    ok = false;
                }
            }
            return ok ? 0 : 1;
        }
    } else {
        fail("cue: unknown --action (show|validate)");
    }
    return 0;
}

int cmd_simd(const Options& opt) {
    const auto& f = flakepp::cpu_features();
    const auto cur = flakepp::simd::current_level();
    std::printf("SIMD dispatch:\n");
    std::printf("  current level : %s\n",
                    flakepp::simd::level_name(cur));
    if (!opt.simd_level.empty()) {
    std::printf("  forced via CLI: %s\n", opt.simd_level.c_str());
    }
    std::printf("\nAvailable levels:\n");
    std::printf("  %-8s : always\n", "scalar");
    if (f.sse41) std::printf("  %-8s : yes\n", "sse41");
    else         std::printf("  %-8s : no (not on CPU)\n", "sse41");
    if (f.avx2 && f.fma) std::printf("  %-8s : yes\n", "avx2");
    else                 std::printf("  %-8s : no (CPU or build)\n", "avx2");
    if (f.avx512f && f.avx512bw && f.avx512vl)
        std::printf("  %-8s : yes\n", "avx512");
    else
        std::printf("  %-8s : no (CPU or build)\n", "avx512");
#if defined(__aarch64__) || defined(__ARM_NEON)
    std::printf("  %-8s : yes (AArch64 baseline)\n", "neon");
#endif
    std::printf("\nUse --simd=<level> to force a level.\n");
    const auto caps = flakepp::capabilities();
    std::printf("\nEncoder features:\n");
    std::printf("  %-22s : %s\n", "extreme-blocksize",
        caps.extreme_blocksize ? "yes (compiled in)"
            : "no (rebuild with "
              "-DFLAKEPP_ENABLE_EXTREME_BLOCKSIZE=ON)");
    std::printf("\nInput formats:\n");
    for (const auto& f : caps.input_formats)
        std::printf("  %-22s decode=%s%s\n", f.name,
                    f.decode ? "yes" : "no",
                    f.experimental ? " (experimental)" : "");
    return 0;
}
} // namespace flakepp::cli
