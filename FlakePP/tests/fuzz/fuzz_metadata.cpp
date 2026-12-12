// Flake++ — tests/fuzz/fuzz_metadata.cpp
// libFuzzer entry point for the metadata parsers.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/metadata.hpp"
#include "flakepp/core.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                       std::size_t size) {
    if (size < 4 || size > (1u << 20)) return 0;

    std::span<const flakepp::u8> span(data, size);

    try {
        auto walk = flakepp::metadata::walk_metadata(span);
        (void)walk;
    } catch (const flakepp::FlakeError&) {}

    try {
        auto chain = flakepp::metadata::MetadataChain::parse(span);
        (void)chain;
    } catch (const flakepp::FlakeError&) {}

    try {
        auto si = flakepp::metadata::StreamInfo::parse(span);
        (void)si;
    } catch (const flakepp::FlakeError&) {}

    // skip_id3v2 is noexcept — a throw here is a contract violation.
    try {
        (void)flakepp::metadata::skip_id3v2(span);
    } catch (...) {
        __builtin_trap();
    }
    return 0;
}
