// Flake++ — cmd_meta.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"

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
    // v10-dedup: canonical metadata walker.
    std::vector<flakepp::u8> out;
    std::size_t pos = 0;
    while (auto h = flakepp::metadata::read_block_header(raw, pos)) {
        if (h->type != type_to_drop) {
            out.insert(out.end(),
                raw.begin() + static_cast<std::ptrdiff_t>(h->header_offset),
                raw.begin() + static_cast<std::ptrdiff_t>(
                    h->header_offset + 4 + h->length));
        }
        if (h->is_last) break;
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
        // dedup:meta-show
std::size_t pos = 0;
while (auto h = flakepp::metadata::read_block_header(mb, pos)) {
const int type = h->type;
const bool last = h->is_last;
const flakepp::u32 len = h->length;
std::printf("  [%d] type=%d len=%u%s\n",
static_cast<int>(h->header_offset), type, len, last ? " (last)" : "");
if (type == 4) {
try {
auto vc = flakepp::metadata::VorbisComment::parse(
std::span<const flakepp::u8>(mb.data() + h->header_offset + 4, len));
for (const auto& [k, v] : vc.entries)
std::printf("        %s=%s\n", k.c_str(), v.c_str());
} catch (...) {}
}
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
        // dedup:meta-remove
std::size_t pos = 0;
bool vc_done = false;
while (auto h = flakepp::metadata::read_block_header(mb, pos)) {
const int type = h->type;
const flakepp::u32 len = h->length;
if (type == 4 && !vc_done) {
auto vc = flakepp::metadata::VorbisComment::parse(
std::span<const flakepp::u8>(mb.data() + h->header_offset + 4, len));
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
mb.begin() + static_cast<std::ptrdiff_t>(h->header_offset),
mb.begin() + static_cast<std::ptrdiff_t>(h->header_offset + 4 + len));
}
if (h->is_last) break;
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
