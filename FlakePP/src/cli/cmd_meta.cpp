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
#include <iterator>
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
// cmd_meta — inspect / edit metadata
// ===========================================================================
namespace {

std::vector<flakepp::u8> strip_block_type(
    std::span<const flakepp::u8> raw, int type_to_drop) {
    std::vector<flakepp::u8> out;
    std::size_t pos = 0;
    while (pos + 4 <= raw.size()) {
        const int type = raw[pos] & 0x7F;
        const flakepp::u32 len = (flakepp::u32(raw[pos+1]) << 16)
                               | (flakepp::u32(raw[pos+2]) << 8)
                               |  flakepp::u32(raw[pos+3]);
        if (pos + 4 + len > raw.size()) break;
        if (type != type_to_drop) {
            out.insert(out.end(),
                raw.begin() + static_cast<std::ptrdiff_t>(pos),
                raw.begin() + static_cast<std::ptrdiff_t>(pos + 4 + len));
        }
        pos += 4 + len;
    }
    return out;
}

int replace_metadata_atomically(
    const std::filesystem::path& target,
    std::vector<flakepp::u8> new_blocks) {
    auto chain = flakepp::metadata::MetadataChain::parse(new_blocks);
    const auto tmp = std::filesystem::path(target.string() + ".flakepp.meta.tmp");
    chain.write_new_file(target, tmp);
    std::error_code ec;
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        throw IoError("meta: rename failed: " + ec.message());
    }
    return 0;
}

} // namespace


int cmd_meta(const Options& opt) {
    ensure_input_exists(opt.input);
    const std::string action = opt.action.empty() ? "show" : opt.action;

    if (action == "show") {
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        const auto& mb = parsed.metadata_blocks;
        std::printf("metadata for %s:\n", opt.input.c_str());
        std::size_t pos = 0;
        while (pos + 4 <= mb.size()) {
            const int type = mb[pos] & 0x7F;
            const bool last = (mb[pos] & 0x80) != 0;
            const flakepp::u32 len = (flakepp::u32(mb[pos+1]) << 16)
                                   | (flakepp::u32(mb[pos+2]) << 8)
                                   |  flakepp::u32(mb[pos+3]);
            std::printf("  [%d] type=%d len=%u%s\n",
                        static_cast<int>(pos), type, len,
                        last ? " (last)" : "");
            if (type == 4) {
                try {
                    auto vc = flakepp::metadata::VorbisComment::parse(
                        std::span<const flakepp::u8>(mb.data() + pos + 4, len));
                    for (const auto& [k, v] : vc.entries) {
                        std::printf("        %s=%s\n",
                                    k.c_str(), v.c_str());
                    }
                } catch (...) {}
            }
            pos += 4 + len;
            if (last) break;
        }
        return 0;
    }

    if (action == "set") {
        if (opt.tags.empty()) fail("meta set: at least one --tag required");
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would set %zu tag(s) in %s\n",
                        opt.tags.size(), opt.input.c_str());
            for (const auto& t : opt.tags) {
                std::printf("  + %s\n", t.c_str());
            }
            return 0;
        }
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        auto blocks = strip_block_type(parsed.metadata_blocks, 4);
        flakepp::metadata::VorbisComment vc;
        for (const auto& t : opt.tags) {
            const auto eq = t.find('=');
            if (eq == std::string::npos) {
                fail("meta set: expected KEY=VALUE, got: " + t);
            }
            vc.set(t.substr(0, eq), t.substr(eq + 1));
        }
        auto payload = vc.serialize();
        blocks.push_back(0x04u);  // header, last-flag set later
        blocks.push_back(static_cast<flakepp::u8>((payload.size() >> 16) & 0xFF));
        blocks.push_back(static_cast<flakepp::u8>((payload.size() >>  8) & 0xFF));
        blocks.push_back(static_cast<flakepp::u8>( payload.size()        & 0xFF));
        blocks.insert(blocks.end(), payload.begin(), payload.end());
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    if (action == "remove") {
        if (opt.tags.empty()) fail("meta remove: at least one --tag required");
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would remove %zu key(s) from %s\n",
                        opt.tags.size(), opt.input.c_str());
            for (const auto& k : opt.tags) {
                std::printf("  - %s\n", k.c_str());
            }
            return 0;
        }
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        // Find the first VC block and remove keys from it.
        const auto& mb = parsed.metadata_blocks;
        std::vector<flakepp::u8> blocks;
        std::size_t pos = 0;
        bool vc_done = false;
        while (pos + 4 <= mb.size()) {
            const int type = mb[pos] & 0x7F;
            const flakepp::u32 len = (flakepp::u32(mb[pos+1]) << 16)
                                   | (flakepp::u32(mb[pos+2]) << 8)
                                   |  flakepp::u32(mb[pos+3]);
            if (pos + 4 + len > mb.size()) break;
            if (type == 4 && !vc_done) {
                auto vc = flakepp::metadata::VorbisComment::parse(
                    std::span<const flakepp::u8>(mb.data() + pos + 4, len));
                for (const auto& k : opt.tags) vc.remove(k);
                auto payload = vc.serialize();
                blocks.push_back(0x04u);
                blocks.push_back(static_cast<flakepp::u8>((payload.size() >> 16) & 0xFF));
                blocks.push_back(static_cast<flakepp::u8>((payload.size() >>  8) & 0xFF));
                blocks.push_back(static_cast<flakepp::u8>( payload.size()        & 0xFF));
                blocks.insert(blocks.end(), payload.begin(), payload.end());
                vc_done = true;
            } else {
                blocks.insert(blocks.end(),
                    mb.begin() + static_cast<std::ptrdiff_t>(pos),
                    mb.begin() + static_cast<std::ptrdiff_t>(pos + 4 + len));
            }
            pos += 4 + len;
        }
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    if (action == "copy") {
        if (opt.output.empty()) fail("meta copy: missing destination");
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would copy metadata "
                        "%s -> %s\n",
                        opt.input.c_str(), opt.output.c_str());
            return 0;
        }
        auto src = flakepp::recompress::parse_flac(opt.input);
        auto src_chain = flakepp::metadata::MetadataChain::parse(
            std::span<const flakepp::u8>(
                src.metadata_blocks.data(), src.metadata_blocks.size()));
        flakepp::metadata::MetadataChain dst;
        flakepp::metadata::copy_metadata(src_chain, dst);
        auto blocks = dst.serialize();
        // copy_metadata preserves STREAMINFO exclusion already.
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.output, std::move(blocks));
    }

    if (action == "padding") {
        const int sz = (opt.padding_size < 0) ? 8192 : opt.padding_size;
        if (opt.dry_run) {
            std::printf("meta: --dry-run: would set padding to %d bytes "
                        "in %s\n", sz, opt.input.c_str());
            return 0;
        }
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        auto blocks = strip_block_type(parsed.metadata_blocks, 1);
        if (sz > 0) {
            blocks.push_back(0x01u);
            blocks.push_back(static_cast<flakepp::u8>((sz >> 16) & 0xFF));
            blocks.push_back(static_cast<flakepp::u8>((sz >>  8) & 0xFF));
            blocks.push_back(static_cast<flakepp::u8>( sz        & 0xFF));
            blocks.resize(blocks.size() + static_cast<std::size_t>(sz), 0);
        }
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    fail("meta: unknown --action (show|set|remove|copy|padding)");
}
} // namespace flakepp::cli
