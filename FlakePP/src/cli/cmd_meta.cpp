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
    // canonical metadata walker.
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


// Single source of truth for the 4-byte metadata-block header.
void append_block(std::vector<flakepp::u8>& out, int type,
std::span<const flakepp::u8> payload) {
out.push_back(static_cast<flakepp::u8>(type & 0x7F));
const auto len = static_cast<flakepp::u32>(payload.size());
out.push_back(static_cast<flakepp::u8>((len >> 16) & 0xFF));
out.push_back(static_cast<flakepp::u8>((len >>  8) & 0xFF));
out.push_back(static_cast<flakepp::u8>( len        & 0xFF));
out.insert(out.end(), payload.begin(), payload.end());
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
// APEv2 inputs: show/set/remove operate on the APE tag, not FLAC blocks.
{
std::ifstream probe(opt.input, std::ios::binary);
char m[4] = {};
if (probe.read(m, 4) && std::memcmp(m, "MAC ", 4) == 0) {
probe.close();
const auto blob = flakepp::io::read_all(opt.input);
const std::string act = opt.action.empty() ? std::string("show") : opt.action;
auto entries = flakepp::intermediate::ape::read_tags(
std::span<const flakepp::u8>(blob.data(), blob.size()));
if (act == "show") {
std::printf("APEv2 tags for %s:\n", opt.input.c_str());
for (const auto& t : entries)
std::printf("  %s=%s\n", t.key.c_str(), t.value.c_str());
return 0;
}
if (act == "set" || act == "remove") {
if (opt.tags.empty()) fail("meta: at least one --tag required");
if (opt.dry_run) {
std::printf("meta: --dry-run: would %s %zu APE tag(s)\n",
act.c_str(), opt.tags.size());
return 0;
}
std::vector<flakepp::intermediate::ape::TagEntry> out;
for (const auto& e : entries) {
bool drop = false;
for (const auto& t : opt.tags) {
const auto eq = t.find('=');
const auto key = (act == "set") ? t.substr(0, eq) : t;
if (e.key == key) { drop = true; break; }
}
if (!drop) out.push_back(e);
}
if (act == "set") {
for (const auto& t : opt.tags) {
const auto eq = t.find('=');
if (eq == std::string::npos)
fail("meta set: expected KEY=VALUE, got: " + t);
out.push_back({t.substr(0, eq), t.substr(eq + 1)});
}
}
const auto new_blob = flakepp::intermediate::ape::write_tags(
std::span<const flakepp::u8>(blob.data(), blob.size()),
std::span<const flakepp::intermediate::ape::TagEntry>(
out.data(), out.size()));
flakepp::io::atomic_write(opt.input, new_blob);
return 0;
}
fail("meta: APE input supports only show|set|remove");
}
}
    const std::string action = opt.action.empty() ? "show" : opt.action;

    if (action == "show") {
        auto parsed = flakepp::recompress::parse_flac(opt.input);
        const auto& mb = parsed.metadata_blocks;
        std::printf("metadata for %s:\n", opt.input.c_str());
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
const auto tags = flakepp::metadata::Tags::from_vorbis_comment(vc);
for (const auto& [k, v] : tags.entries())
std::printf("        %s=%s\n", k.c_str(), v.c_str());
} catch (...) {}
}
if (type == 6 && len >= 4) {
try {
const auto pic = flakepp::metadata::Picture::parse(
std::span<const flakepp::u8>(mb.data() + h->header_offset + 4, len));
std::printf("        picture: type=%u %s %ux%u %zu bytes\n",
pic.picture_type, pic.mime_type.c_str(), pic.width, pic.height,
pic.data.size());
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
        // `set` merges into the first VorbisComment block. Stripping every VC
        // block dropped tags the caller never mentioned (the APE path already
        // merges, and metaflac --set-tag preserves the rest).
        const auto& mb = parsed.metadata_blocks;
        flakepp::metadata::VorbisComment vc;
        std::size_t vp = 0;
        while (auto h = flakepp::metadata::read_block_header(mb, vp)) {
        if (h->type == 4) {
        vc = flakepp::metadata::VorbisComment::parse(
        std::span<const flakepp::u8>(mb.data() + h->header_offset + 4,
        h->length));
        break;
        }
        if (h->is_last) break;
        }
        for (const auto& t : opt.tags) {
        const auto eq = t.find('=');
        if (eq == std::string::npos) {
        fail("meta set: expected KEY=VALUE, got: " + t);
        }
        vc.set(t.substr(0, eq), t.substr(eq + 1));
        }
        const auto payload = vc.serialize();
        std::vector<flakepp::u8> blocks;
        std::size_t pos = 0;
        bool written = false;
        while (auto h = flakepp::metadata::read_block_header(mb, pos)) {
        if (h->type == 4) {
        // Readers only see the first VC block; fold everything into it.
        if (!written) { append_block(blocks, 4, payload); written = true; }
        } else {
        blocks.insert(blocks.end(),
        mb.begin() + static_cast<std::ptrdiff_t>(h->header_offset),
        mb.begin() + static_cast<std::ptrdiff_t>(
        h->header_offset + 4 + h->length));
        }
        if (h->is_last) break;
        }
        if (!written) append_block(blocks, 4, payload);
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
while (auto h = flakepp::metadata::read_block_header(mb, pos)) {
const int type = h->type;
const flakepp::u32 len = h->length;
if (type == 4 && !vc_done) {
auto vc = flakepp::metadata::VorbisComment::parse(
std::span<const flakepp::u8>(mb.data() + h->header_offset + 4, len));
const auto existing =
flakepp::metadata::Tags::from_vorbis_comment(vc);
for (const auto& k : opt.tags) {
if (existing.contains(k)) vc.remove(k);
}
const auto payload = vc.serialize();
append_block(blocks, 4, payload);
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
            const std::vector<flakepp::u8> zeros(static_cast<std::size_t>(sz), 0);
            append_block(blocks, 1, zeros);
        }
        flakepp::metadata::finalize_last_flag(blocks);
        return replace_metadata_atomically(opt.input, std::move(blocks));
    }

    fail("meta: unknown --action (show|set|remove|copy|padding)");
}
} // namespace flakepp::cli
