// Flake++ — intermediate/detect.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/io.hpp"

#include <algorithm>
#include <cstring>

namespace flakepp::intermediate {

Format detect(std::span<const u8> head) noexcept {
    if (head.size() < 12) return Format::Unknown;

    // WavPack: "wvpk" at offset 0.
    if (std::memcmp(head.data(), "wvpk", 4) == 0) {
        return Format::WavPack;
    }
    // Monkey's Audio: "MAC " (compressed), "MACF" (fast), "MACR"
    // (redundancy). All start with "MAC".
    if (std::memcmp(head.data(), "MAC ", 4) == 0 ||
        std::memcmp(head.data(), "MACF", 4) == 0 ||
        std::memcmp(head.data(), "MACR", 4) == 0) {
        return Format::Monkey;
    }
    // ASF (container for WMA Lossless): 16-byte GUID
    // 30 26 B2 75 8E 66 CF 11 A6 D9 00 AA 00 62 CE 6C.
    static const u8 kAsfGuid[16] = {
        0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
        0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C
    };
    if (head.size() >= 16 &&
        std::memcmp(head.data(), kAsfGuid, 16) == 0) {
        return Format::WmaLossless;
    }
    // TTA1: "TTA1" magic at offset 0.
    if (std::memcmp(head.data(), "TTA1", 4) == 0) {
        return Format::Tta;
    }
    // Shorten: "ajkg" at offset 0.
    if (std::memcmp(head.data(), "ajkg", 4) == 0) {
        return Format::Shorten;
    }
    // TAK: "tBaK" at offset 0.
    if (std::memcmp(head.data(), "tBaK", 4) == 0) {
        return Format::Tak;
    }
    // Bonk: '\0BONK' magic, optionally preceded by arbitrary
    // text (bonk.cc writes it after a free-text description).
    // Scan the first 1 MiB for the marker.
    {
        const std::size_t limit = std::min<std::size_t>(head.size(), 1u << 20);
        for (std::size_t p = 0; p + 5 <= limit; ++p) {
            if (head[p] == 0 && head[p + 1] == 'B' &&
                head[p + 2] == 'O' && head[p + 3] == 'N' &&
                head[p + 4] == 'K') {
                return Format::Bonk;
            }
        }
    }

    // DSD: DSF ("DSD " chunk) or DFF ("FRM8" + "DSD " form type).
    if (std::memcmp(head.data(), "DSD ", 4) == 0) {
        return Format::Dsd;
    }
    if (head.size() >= 16 &&
        std::memcmp(head.data(), "FRM8", 4) == 0 &&
        std::memcmp(head.data() + 12, "DSD ", 4) == 0) {
        return Format::Dsd;
    }
    // MP4/M4A/M4B: bytes 4..8 are "ftyp". We need to look for
    // the ALAC sample-description later; here we only detect the
    // container. If a non-ALAC codec is inside, the ALAC parser
    // will reject it with a precise message.
    if (std::memcmp(head.data() + 4, "ftyp", 4) == 0) {
        // Skip free atoms until we can confirm codec; for
        // detection purposes, "MP4 container" is enough.
        // Return Alac and let the parser validate.
        return Format::Alac;
    }
    return Format::Unknown;
}

namespace {

// Normalise a hint to lowercase, dot-stripped form.
std::string normalise_hint(std::string_view hint) {
    std::string h(hint);
    // Take the part after the last '.' (so "file.wv" and
    // ".wv" both become "wv").
    const auto dot = h.find_last_of('.');
    if (dot != std::string::npos) h = h.substr(dot + 1);
    for (auto& c : h) {
        c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)));
    }
    return h;
}

} // namespace

Format detect(std::span<const u8> head,
               std::string_view hint) noexcept {
    // Magic first: a valid signature always wins.
    const Format by_magic = detect(head);
    if (by_magic != Format::Unknown) return by_magic;
    if (hint.empty()) return Format::Unknown;

    // Fall back to the hint only when magic was inconclusive.
    const std::string h = normalise_hint(hint);
    if (h == "wv" || h == "wvc") return Format::WavPack;
    if (h == "ape")                return Format::Monkey;
    if (h == "wma" || h == "asf") return Format::WmaLossless;
    if (h == "tta")                return Format::Tta;
    if (h == "dsf" || h == "dff") return Format::Dsd;
    if (h == "shn")                return Format::Shorten;
    if (h == "tak")                return Format::Tak;
    if (h == "bonk")               return Format::Bonk;
    if (h == "m4a" || h == "m4b" || h == "mp4")
        return Format::Alac;
    return Format::Unknown;
}

const char* name(Format f) noexcept {
    switch (f) {
        case Format::Alac:       return "ALAC (MP4)";
        case Format::WavPack:    return "WavPack";
        case Format::Monkey:     return "Monkey's Audio (APE)";
        case Format::WmaLossless:return "WMA Lossless";
        case Format::Tta:        return "True Audio (TTA)";
        case Format::Dsd:        return "DSD (DSF/DFF)";
        case Format::Shorten:    return "Shorten (SHN)";
        case Format::Tak:        return "TAK";
    case Format::Bonk:       return "Bonk";
    case Format::Unknown:    return "unknown";
    }
    return "unknown";
}

FormatCapabilities capabilities(Format f) noexcept {
    FormatCapabilities c;
    switch (f) {
        case Format::Alac:
        c.probe_is_header_only = false;  // span probe decodes
        c.supports_seek       = true;   // Mp4Demuxer
        c.supports_streaming  = true;
        break;
        case Format::WavPack:
            c.probe_is_header_only = true;
            c.supports_streaming  = true;
            break;
        case Format::Monkey:
        c.probe_is_header_only = true;
        c.supports_streaming  = true;   // ApeDemuxer
        break;
        case Format::WmaLossless:
            c.probe_is_header_only = true;  // ASF header only
            break;
        case Format::Tta:
            c.probe_is_header_only = true;
            break;
        case Format::Dsd:
        c.output              = FormatCapabilities::OutputKind::Dsd;
        c.probe_is_header_only = true;
        c.supports_streaming  = true;   // DsfDemuxer
        break;
        case Format::Shorten:
        c.probe_is_header_only = true;
        c.supports_streaming  = false;  // SingleShot only
        break;
        case Format::Tak:
        c.probe_is_header_only = true;
        c.supports_streaming  = true;   // TakDemuxer
        break;
        case Format::Bonk:
        c.probe_is_header_only = true;
        c.supports_streaming  = false;  // SingleShot only
        break;
        case Format::Unknown:
            break;
    }
    return c;
}

bool available(Format f) noexcept {
#if defined(FLAKEPP_HAVE_ALAC)
    if (f == Format::Alac) return true;
#endif
#if defined(FLAKEPP_HAVE_WAVPACK)
    if (f == Format::WavPack) return true;
#endif
#if defined(FLAKEPP_HAVE_MONKEY)
    if (f == Format::Monkey) return true;
#endif
#if defined(FLAKEPP_HAVE_WMA)
    if (f == Format::WmaLossless) return true;
#endif
#if defined(FLAKEPP_HAVE_TTA)
    if (f == Format::Tta) return true;
#endif
#if defined(FLAKEPP_HAVE_DSD)
    if (f == Format::Dsd) return true;
#endif

    // Shorten, TAK and Bonk are compiled unconditionally
    // (see CMakeLists.txt); available() must reflect that so
    // probe_pcm()/CLI can rely on it before decoding.
    if (f == Format::Shorten) return true;
    if (f == Format::Tak)     return true;
    if (f == Format::Bonk)    return true;

    (void)f;
    return false;
}

} // namespace flakepp::intermediate