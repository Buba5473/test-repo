// Flake++ — intermediate/dispatch.cpp
// Routes detected input formats to decoders (or stubs).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/alac.hpp"
#include "flakepp/intermediate/wavpack.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/tta.hpp"
#include "flakepp/intermediate/dsd.hpp"
#include "flakepp/intermediate/wma_lossless.hpp"
#include "flakepp/io.hpp"
#include "flakepp/intermediate/shorten.hpp"
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/intermediate/bonk.hpp"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <span>
#include <string>

namespace flakepp::intermediate {

namespace {

[[noreturn]] [[maybe_unused]] void stub_error(Format f, const char* roadmap) {
    throw FormatError(
        std::string("intermediate: ") + name(f) +
        " decoder is not implemented in this build. " + roadmap);
}

} // namespace

encode::AudioBuffer decode(std::span<const u8> data) {
    const Format f = detect(data);
    const DecoderPlugin* p = find_plugin(f);
    if (!p) {
        throw FormatError(
            "intermediate: unrecognised container");
    }
    if (!p->available() || !p->decode) {
        throw FormatError(
            std::string("intermediate: ") + p->name +
            " decoder is not implemented in this build");
    }
    if (f == Format::WmaLossless || f == Format::Tta ||
        f == Format::Monkey || f == Format::Tak) {
        static std::atomic<bool> warned[4] = {};
        const int idx = f == Format::WmaLossless ? 0 :
                        f == Format::Tta ? 1 :
                        f == Format::Monkey ? 2 : 3;
        if (!warned[idx].exchange(true))
            std::fprintf(stderr,
                "flakepp: %s decoder is experimental; "
                "output may not be bit-exact\n", p->name);
    }
    return p->decode(data);
}

encode::AudioBuffer probe(std::span<const u8> data) {
    const Format f = detect(data);
    const DecoderPlugin* p = find_plugin(f);
    if (!p) {
        throw FormatError(
            "intermediate: unrecognised container for probe");
    }
    if (!p->available() || !p->probe) {
        throw FormatError(
            std::string("intermediate: ") + p->name +
            " decoder is not implemented in this build");
    }
    return p->probe(data);
}

encode::AudioBuffer probe_file(const std::filesystem::path& path) {
    constexpr std::size_t kHead = 256u * 1024u;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw IoError("probe_file: cannot open " + path.string());
    }
    std::vector<u8> head(kHead);
    in.read(reinterpret_cast<char*>(head.data()),
            static_cast<std::streamsize>(kHead));
    head.resize(static_cast<std::size_t>(in.gcount()));

    const Format fmt = detect(std::span<const u8>(
        head.data(), head.size()));
    if (fmt == Format::Unknown) {
        throw FormatError("probe_file: unknown container");
    }

    switch (fmt) {
        case Format::Monkey:
#if defined(FLAKEPP_HAVE_MONKEY)
            return ape::probe(std::span<const u8>(head.data(),
                                                    head.size()));
#else
            stub_error(fmt,
                "Rebuild with -DFLAKEPP_INTERMEDIATE_MONKEY=ON.");
#endif
        case Format::Tta:
#if defined(FLAKEPP_HAVE_TTA)
            return tta::probe(std::span<const u8>(head.data(),
                                                    head.size()));
#else
            stub_error(fmt,
                "Rebuild with -DFLAKEPP_INTERMEDIATE_TTA=ON.");
#endif
        case Format::WavPack:
#if defined(FLAKEPP_HAVE_WAVPACK)
            return wavpack::probe(std::span<const u8>(head.data(),
                                                        head.size()));
#else
            stub_error(fmt,
                "Rebuild with -DFLAKEPP_INTERMEDIATE_WAVPACK=ON.");
#endif
        case Format::Dsd:
#if defined(FLAKEPP_HAVE_DSD)
            return dsd::probe(std::span<const u8>(head.data(),
                                                    head.size()));
#else
            stub_error(fmt,
                "Rebuild with -DFLAKEPP_INTERMEDIATE_DSD=ON.");
#endif
        // Shorten / TAK / Bonk are always compiled and their
        // probe() paths are header-only (22 B, <256 KiB, 20 B
        // respectively). They used to fall through to a full
        // io::read_all() below, needlessly O(file).
        case Format::Shorten:
            return shorten::probe(std::span<const u8>(
                head.data(), head.size()));
        case Format::Tak:
            return tak::probe(std::span<const u8>(
                head.data(), head.size()));
        case Format::Bonk:
            return bonk::probe(std::span<const u8>(
                head.data(), head.size()));
        case Format::Alac:
#if defined(FLAKEPP_HAVE_ALAC)
            return alac::probe_file(path);
#else
            stub_error(fmt,
                "Rebuild with -DFLAKEPP_INTERMEDIATE_ALAC=ON.");
#endif
        case Format::WmaLossless:
#if defined(FLAKEPP_HAVE_WMA)
            return wma_lossless::probe_file(path);
#else
            stub_error(fmt,
                "Rebuild with -DFLAKEPP_INTERMEDIATE_WMA=ON.");
#endif
        default:
            break;  // unknown: fall through to full read
    }

    const auto data = io::read_all(path);
    return probe(std::span<const u8>(data.data(), data.size()));
}

DecoderProperties probe_extended(Format f,
                                  std::span<const u8> data) {
    DecoderProperties props;
    const auto buf = probe(data);
    props.channels        = buf.channels;
    props.bits_per_sample = buf.bits_per_sample;
    props.sample_rate     = buf.sample_rate;
    props.total_frames    = buf.total_frames;
    props.channel_mask    = buf.channel_mask;
    // Per-format extras.
    if (f == Format::Tak) {
        try {
            auto ti = tak::probe_info(data).to_decoder_properties();
            // Preserve channel_mask from probe() — TakInfo does
            // not carry it.
            ti.channel_mask = props.channel_mask;
            return ti;
        } catch (...) { /* extras are best-effort */ }
    }
    return props;
}

encode::AudioBuffer decode_file(const std::filesystem::path& path) {
    const auto data = io::read_all(path);
    return decode(std::span<const u8>(data.data(), data.size()));
}

} // namespace flakepp::intermediate