// Flake++ — src/intermediate/registry.cpp
// Static DecoderPlugin table. Adapted from XLD's XLDDecoder.h.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/alac.hpp"
#include "flakepp/intermediate/wavpack.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/tta.hpp"
#include "flakepp/intermediate/dsd.hpp"
#include "flakepp/intermediate/wma_lossless.hpp"
#include "flakepp/intermediate/shorten.hpp"
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/intermediate/bonk.hpp"

namespace flakepp::intermediate {

namespace {

// FormatCapabilities::OutputKind::Pcm unless noted.
[[maybe_unused]] constexpr FormatCapabilities kPcmNoSeekNoStream  = {FormatCapabilities::OutputKind::Pcm, false, false, false};
constexpr FormatCapabilities kPcmHeaderOnlyNoSeek = {FormatCapabilities::OutputKind::Pcm, false, false, true};
constexpr FormatCapabilities kPcmHeaderOnlyStream = {FormatCapabilities::OutputKind::Pcm, false, true,  true};
[[maybe_unused]] constexpr FormatCapabilities kDsdHeaderOnly       = {FormatCapabilities::OutputKind::Dsd, false, false, true};
constexpr FormatCapabilities kPcmSeekStream       = {FormatCapabilities::OutputKind::Pcm, true, true, false};
constexpr FormatCapabilities kDsdHeaderOnlyStream = {FormatCapabilities::OutputKind::Dsd, false, true, true};

const DecoderPlugin kPlugins[] = {
    // ---- ALAC (MP4 container, atoms) ----
    {Format::Alac, "ALAC (MP4)", kPcmSeekStream,
#if defined(FLAKEPP_HAVE_ALAC)
     []() noexcept { return true; }, &alac::probe, &alac::decode,
#else
     []() noexcept { return false; }, nullptr, nullptr,
#endif
    },
    // ---- WavPack ----
    {Format::WavPack, "WavPack", kPcmHeaderOnlyStream,
#if defined(FLAKEPP_HAVE_WAVPACK)
[]() noexcept { return true; }, &wavpack::probe,
[](std::span<const u8> d) { return wavpack::decode(d); },
#else
     []() noexcept { return false; }, nullptr, nullptr,
#endif
    },
    // ---- Monkey's Audio ----
    {Format::Monkey, "Monkey's Audio (APE)", kPcmHeaderOnlyStream,
#if defined(FLAKEPP_HAVE_MONKEY)
     []() noexcept { return true; }, &ape::probe, &ape::decode,
#else
     []() noexcept { return false; }, nullptr, nullptr,
#endif
    },
    // ---- WMA Lossless ----
    {Format::WmaLossless, "WMA Lossless", kPcmHeaderOnlyNoSeek,
#if defined(FLAKEPP_HAVE_WMA)
     []() noexcept { return true; }, &wma_lossless::probe, &wma_lossless::decode,
#else
     []() noexcept { return false; }, nullptr, nullptr,
#endif
    },
    // ---- TTA ----
    {Format::Tta, "True Audio (TTA)", kPcmHeaderOnlyNoSeek,
#if defined(FLAKEPP_HAVE_TTA)
     []() noexcept { return true; }, &tta::probe, &tta::decode,
#else
     []() noexcept { return false; }, nullptr, nullptr,
#endif
    },
    // ---- DSD ----
    {Format::Dsd, "DSD (DSF/DFF)", kDsdHeaderOnlyStream,
#if defined(FLAKEPP_HAVE_DSD)
     []() noexcept { return true; }, &dsd::probe, &dsd::decode,
#else
     []() noexcept { return false; }, nullptr, nullptr,
#endif
    },
    // ---- Shorten / TAK / Bonk: always compiled ----
    {Format::Shorten, "Shorten (SHN)", kPcmHeaderOnlyNoSeek,
     []() noexcept { return true; }, &shorten::probe, &shorten::decode},
    {Format::Tak, "TAK", kPcmHeaderOnlyStream,
     []() noexcept { return true; }, &tak::probe, &tak::decode},
    {Format::Bonk, "Bonk", kPcmHeaderOnlyNoSeek,
     []() noexcept { return true; }, &bonk::probe, &bonk::decode},
};

} // namespace

const DecoderPlugin* find_plugin(Format f) noexcept {
    for (const auto& p : kPlugins) {
        if (p.format == f) return &p;
    }
    return nullptr;
}

} // namespace flakepp::intermediate