// Flake++ — src/encode/pcm_probe.cpp
// Header-only PCM probe (encode.hpp declares four overloads;
// cmd_encode --dry-run and info call them).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"
#include "flakepp/pcm_header.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/io.hpp"
#include <cstring>
#include <vector>
namespace flakepp::encode {
namespace {
constexpr std::size_t kHead = 256u * 1024u;

bool is_riff(std::span<const u8> d) {
    return d.size() >= 4 &&
        (std::memcmp(d.data(), "RIFF", 4) == 0 ||
         std::memcmp(d.data(), "RF64", 4) == 0 ||
         std::memcmp(d.data(), "BW64", 4) == 0);
}

PcmProbeInfo from_pcm_header(std::span<const u8> data) {
    PcmProbeInfo out;
    auto src = pcm_header::make_span_source(data);
    if (is_riff(data)) {
        const auto h = pcm_header::parse_wav(*src);
        out.container       = PcmProbeInfo::Container::Wav;
        out.channels        = h.channels;
        out.bits_per_sample = h.valid_bits;
        out.sample_rate     = h.sample_rate;
        out.total_frames    = h.total_frames;
    } else if (data.size() >= 4 &&
               std::memcmp(data.data(), "FORM", 4) == 0) {
        const auto h = pcm_header::parse_aiff(*src);
        out.container       = PcmProbeInfo::Container::Aiff;
        out.channels        = h.channels;
        out.bits_per_sample = h.valid_bits;
        out.sample_rate     = h.sample_rate;
        out.total_frames    = h.total_frames;
    } else if (data.size() >= 4 &&
               std::memcmp(data.data(), "caff", 4) == 0) {
        const auto h = pcm_header::parse_caf(*src);
        out.container       = PcmProbeInfo::Container::Caf;
        out.channels        = h.channels;
        out.bits_per_sample = h.valid_bits;
        out.sample_rate     = h.sample_rate;
        out.total_frames    = h.total_frames;
    } else if (data.size() >= 4 &&
               std::memcmp(data.data(), ".snd", 4) == 0) {
        const auto h = pcm_header::parse_au(*src);
        out.container       = PcmProbeInfo::Container::Au;
        out.channels        = h.channels;
        out.bits_per_sample = h.container_bits;
        out.sample_rate     = h.sample_rate;
        out.total_frames    = h.total_frames;
    } else {
        const auto h = pcm_header::parse_wave64(*src);
        out.container       = PcmProbeInfo::Container::Wave64;
        out.channels        = h.channels;
        out.bits_per_sample = h.valid_bits;
        out.sample_rate     = h.sample_rate;
        out.total_frames    = h.total_frames;
    }
    out.is_intermediate     = false;
    out.intermediate_format = 0;
    return out;
}

bool looks_like_pcm(std::span<const u8> d) {
    if (d.size() < 4) return false;
    if (is_riff(d)) return true;
    if (std::memcmp(d.data(), "FORM", 4) == 0) return true;
    if (std::memcmp(d.data(), "caff", 4) == 0) return true;
    if (std::memcmp(d.data(), ".snd", 4) == 0) return true;
    if (d.size() >= 16 && std::memcmp(d.data(), "riff", 4) == 0 &&
        d[8] == 0x2E && d[9] == 0x91) return true;
    return false;
}

PcmProbeInfo from_intermediate(const intermediate::Format fmt,
                               const encode::AudioBuffer& buf) {
    PcmProbeInfo out;
    out.container           = PcmProbeInfo::Container::Intermediate;
    out.channels            = buf.channels;
    out.bits_per_sample     = buf.bits_per_sample;
    out.sample_rate         = buf.sample_rate;
    out.total_frames        = buf.total_frames;
    out.is_intermediate     = true;
    out.intermediate_format = static_cast<int>(fmt);
    return out;
}
} // namespace

PcmProbeInfo probe_pcm(std::span<const u8> data, std::string_view hint) {
    if (data.size() < 4) throw FormatError("probe_pcm: too small");
    if (looks_like_pcm(data)) return from_pcm_header(data);
    const auto fmt = intermediate::detect(data, hint);
    if (fmt == intermediate::Format::Unknown) {
        throw FormatError("probe_pcm: unknown container");
    }
    return from_intermediate(fmt, intermediate::probe(data));
}

PcmProbeInfo probe_pcm(std::span<const u8> data) {
    return probe_pcm(data, {});
}

PcmProbeInfo probe_pcm(const std::filesystem::path& path) {
    // read kHead bytes first. The whole point of the
    // probe (encode --dry-run, info) is to avoid O(file) I/O; the
    // previous version slurped the file before sniffing.
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw IoError("probe_pcm: cannot open " + path.string());
    }
    std::vector<u8> head(kHead);
    in.read(reinterpret_cast<char*>(head.data()),
            static_cast<std::streamsize>(kHead));
    head.resize(static_cast<std::size_t>(in.gcount()));
    if (head.size() < 4) throw FormatError("probe_pcm: too small");
    const std::span<const u8> hs(head.data(), head.size());
    if (looks_like_pcm(head)) {
        try {
            return from_pcm_header(hs);
        } catch (const FormatError&) {
            // Pre-data chunks larger than the head window: retry whole.
        }
    } else {
        const auto fmt =
            intermediate::detect(hs, path.extension().string());
        if (fmt == intermediate::Format::Unknown) {
            throw FormatError("probe_pcm: unknown container");
        }
        // probe_file() is header-only for most intermediate formats.
        return from_intermediate(fmt, intermediate::probe_file(path));
    }
    in.close();
    const auto all = io::read_all(path);
    return probe_pcm(std::span<const u8>(all.data(), all.size()),
                     path.extension().string());
}


PcmProbeInfo probe_pcm(io::Source& src) {
    // peek the head on seekable sources; only drain
    // when the container actually needs the whole stream.
    if (src.is_seekable()) {
        std::vector<u8> head(kHead);
        const std::size_t n =
            src.read(std::span<u8>(head.data(), kHead));
        head.resize(n);
        if (head.size() >= 4 && looks_like_pcm(head)) {
            try {
                return from_pcm_header(
                    std::span<const u8>(head.data(), head.size()));
            } catch (const FormatError&) {
                // fall through to a full read
            }
        }
        src.seek(0);
    }
    const auto all = io::drain(src);
    return probe_pcm(std::span<const u8>(all.data(), all.size()));
}

} // namespace flakepp::encode
