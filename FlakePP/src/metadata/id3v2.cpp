// Flake++ — src/metadata/id3v2.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/metadata/id3v2.hpp"

#include <algorithm>
#include <cstring>

namespace flakepp::metadata::id3v2 {

namespace {

struct Frame {
    std::string     id;
    std::vector<u8> body;
    u16  flags  = 0;
    bool unsync = false;   // v2.4 frame flag 0x0002
};

// Remove ID3v2 unsynchronisation: the encoder stuffs a 0x00 after
// every 0xFF that is followed by 0x00 or by a byte with the high
// bits set. Undoing it is exactly 'drop the 0x00 after 0xFF'.
std::vector<u8> strip_unsync(std::span<const u8> in) {
    std::vector<u8> out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        out.push_back(in[i]);
        if (in[i] == 0xFF && i + 1 < in.size() && in[i + 1] == 0x00)
            ++i;
    }
    return out;
}

bool next_frame_v22(std::span<const u8> data, std::size_t& pos, Frame& out) {
    if (pos + 6 > data.size()) return false;
    if (data[pos] == 0) return false;  // padding starts
    out.id.assign(reinterpret_cast<const char*>(data.data() + pos), 3);
    const u32 size = (u32(data[pos + 3]) << 16)
                   | (u32(data[pos + 4]) << 8)
                   |  u32(data[pos + 5]);
    pos += 6;
    if (pos + size > data.size()) return false;
    out.body.assign(data.begin() + static_cast<std::ptrdiff_t>(pos),
                    data.begin() + static_cast<std::ptrdiff_t>(pos + size));
    pos += size;
    return true;
}

bool next_frame_v23(std::span<const u8> data, std::size_t& pos, Frame& out) {
    if (pos + 10 > data.size()) return false;
    if (data[pos] == 0) return false;
    out.id.assign(reinterpret_cast<const char*>(data.data() + pos), 4);
    const u32 size = (u32(data[pos + 4]) << 24)
                   | (u32(data[pos + 5]) << 16)
                   | (u32(data[pos + 6]) << 8)
                   |  u32(data[pos + 7]);
    out.flags = static_cast<u16>((u16(data[pos + 8]) << 8) | data[pos + 9]);
out.unsync = false;   // v2.3 has no per-frame unsynchronisation
pos += 10;
    if (pos + size > data.size()) return false;
    out.body.assign(data.begin() + static_cast<std::ptrdiff_t>(pos),
                    data.begin() + static_cast<std::ptrdiff_t>(pos + size));
    pos += size;
    return true;
}

bool next_frame_v24(std::span<const u8> data, std::size_t& pos, Frame& out) {
    if (pos + 10 > data.size()) return false;
    if (data[pos] == 0) return false;
    out.id.assign(reinterpret_cast<const char*>(data.data() + pos), 4);
    // Syncsafe size (7 bits per byte, high bit must be clear).
    if ((data[pos + 4] | data[pos + 5] | data[pos + 6] | data[pos + 7]) & 0x80u)
        return false;
    const u32 size = (u32(data[pos + 4]) << 21)
                   | (u32(data[pos + 5]) << 14)
                   | (u32(data[pos + 6]) << 7)
                   |  u32(data[pos + 7]);
    out.flags = static_cast<u16>((u16(data[pos + 8]) << 8) | data[pos + 9]);
out.unsync = (out.flags & 0x0002u) != 0;
pos += 10;
    if (pos + size > data.size()) return false;
    out.body.assign(data.begin() + static_cast<std::ptrdiff_t>(pos),
                    data.begin() + static_cast<std::ptrdiff_t>(pos + size));
    pos += size;
    return true;
}

std::string utf16_to_utf8(std::span<const u8> d, bool big_endian) {
    std::string out;
    out.reserve(d.size());
    for (std::size_t i = 0; i + 1 < d.size(); i += 2) {
        u32 cp = big_endian
            ? (u32(d[i]) << 8) | d[i + 1]
            : (u32(d[i + 1]) << 8) | d[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < d.size()) {
            const u32 lo = big_endian
                ? (u32(d[i + 2]) << 8) | d[i + 3]
                : (u32(d[i + 3]) << 8) | d[i + 2];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string decode_text_body(std::span<const u8> body) {
    if (body.empty()) return {};
    const u8 enc = body[0];
    std::span<const u8> data = body.subspan(1);
    while (!data.empty() && data.back() == 0) {
        data = data.first(data.size() - 1);
    }
    switch (enc) {
case 0: {
    // ID3v2 encoding 0 is ISO-8859-1, not UTF-8. Emitting the raw
    // bytes produced invalid UTF-8 for every non-ASCII tag.
    std::string s;
    s.reserve(data.size());
    for (u8 b : data) {
        if (b < 0x80) {
            s.push_back(static_cast<char>(b));
        } else {
            s.push_back(static_cast<char>(0xC0 | (b >> 6)));
            s.push_back(static_cast<char>(0x80 | (b & 0x3F)));
        }
    }
    return s;
}
        case 1: {
            if (data.size() < 2) return {};
            const u8 b0 = data[0], b1 = data[1];
            if (b0 == 0xFF && b1 == 0xFE) {
                return utf16_to_utf8(data.subspan(2), false);
            }
            if (b0 == 0xFE && b1 == 0xFF) {
                return utf16_to_utf8(data.subspan(2), true);
            }
            return utf16_to_utf8(data, true);
        }
        case 2:
            return utf16_to_utf8(data, true);
        case 3:
            return std::string(reinterpret_cast<const char*>(data.data()),
                               data.size());
        default:
            return {};
    }
}

void handle_text_frame(const Frame& f, Tag& tag) {
    const std::string& id = f.id;
    if      (id == "TIT2" || id == "TT2") tag.title        = decode_text_body(f.body);
    else if (id == "TPE1" || id == "TP1") tag.artist       = decode_text_body(f.body);
    else if (id == "TALB" || id == "TAL") tag.album        = decode_text_body(f.body);
    else if (id == "TPE2" || id == "TP2") tag.album_artist = decode_text_body(f.body);
    else if (id == "TDRC" || id == "TYER" || id == "TYE")
        tag.date = decode_text_body(f.body);
    else if (id == "TCON" || id == "TCO") tag.genre        = decode_text_body(f.body);
    else if (id == "TRCK" || id == "TRK") tag.track_number = decode_text_body(f.body);
    else if (id == "TPOS" || id == "TPA") tag.disc_number  = decode_text_body(f.body);
    else if (id == "TCOM" || id == "TCM") tag.composer     = decode_text_body(f.body);
    else if (!id.empty() && id[0] == 'T') {
        tag.extras.push_back({id, decode_text_body(f.body)});
    }
}

void handle_comm(const Frame& f, Tag& tag) {
    if (f.body.size() < 5) return;
    const u8 enc = f.body[0];
    const bool utf16 = (enc == 1 || enc == 2);
    std::span<const u8> d = std::span<const u8>(f.body).subspan(4);
    std::size_t i = 0;
    if (utf16) {
        while (i + 1 < d.size() &&
               !(d[i] == 0 && d[i + 1] == 0)) {
            i += 2;
        }
        i = std::min(i + 2, d.size());
    } else {
        while (i < d.size() && d[i] != 0) ++i;
        i = std::min(i + 1, d.size());
    }
    std::vector<u8> with_enc = {enc};
    with_enc.insert(with_enc.end(),
                    d.begin() + static_cast<std::ptrdiff_t>(i),
                    d.end());
    tag.comment = decode_text_body(with_enc);
}

void handle_apic(const Frame& f, Tag& tag) {
    if (f.body.size() < 4) return;
    const u8 enc = f.body[0];
    const bool utf16 = (enc == 1 || enc == 2);
    const bool v22 = (f.id == "PIC");
    std::size_t pos = 1;
    std::string mime;
    if (v22) {
        if (pos + 3 > f.body.size()) return;
        std::string ext(reinterpret_cast<const char*>(
                            f.body.data() + pos), 3);
        mime = (ext == "JPG") ? "image/jpeg"
             : (ext == "PNG") ? "image/png"
             : "image/" + ext;
        pos += 3;
    } else {
        std::size_t start = pos;
        while (pos < f.body.size() && f.body[pos] != 0) ++pos;
        mime.assign(reinterpret_cast<const char*>(f.body.data() + start),
                    pos - start);
        pos = std::min(pos + 1, f.body.size());
    }
    if (pos >= f.body.size()) return;
    ++pos;  // skip picture type
    if (utf16) {
        while (pos + 1 < f.body.size() &&
               !(f.body[pos] == 0 && f.body[pos + 1] == 0)) {
            pos += 2;
        }
        pos = std::min(pos + 2, f.body.size());
    } else {
        while (pos < f.body.size() && f.body[pos] != 0) ++pos;
        pos = std::min(pos + 1, f.body.size());
    }
    if (pos >= f.body.size()) return;
    tag.picture_mime = mime;
    tag.picture_data.assign(f.body.begin() + static_cast<std::ptrdiff_t>(pos),
                             f.body.end());
}

} // namespace

std::vector<TagEntry> Tag::to_entries() const {
    std::vector<TagEntry> out;
    auto add = [&](const char* k, const std::string& v) {
        if (!v.empty()) out.push_back({k, v});
    };
    add("TITLE",        title);
    add("ARTIST",       artist);
    add("ALBUM",        album);
    add("ALBUMARTIST",  album_artist);
    add("DATE",         date);
    add("GENRE",        genre);
    add("TRACKNUMBER",  track_number);
    add("DISCNUMBER",   disc_number);
    add("COMPOSER",     composer);
    add("COMMENT",      comment);
    for (const auto& e : extras) out.push_back(e);
    return out;
}

std::optional<Tag> parse(std::span<const u8> data) {
    if (data.size() < 10) return std::nullopt;
    if (data[0] != 'I' || data[1] != 'D' || data[2] != '3') return std::nullopt;
    const u8 major = data[3];
    const u8 flags = data[5];
    if (major < 2 || major > 4) return std::nullopt;
    if ((data[6] | data[7] | data[8] | data[9]) & 0x80u) return std::nullopt;
    const u32 tag_size = (u32(data[6]) << 21)
                       | (u32(data[7]) << 14)
                       | (u32(data[8]) << 7)
                       |  u32(data[9]);
    if (10u + tag_size > data.size()) return std::nullopt;

    std::size_t pos = 10;
    const std::size_t end = 10 + tag_size;

    // Extended header.
    if (flags & 0x40u) {
        if (major == 4) {
            if (pos + 4 > end) return std::nullopt;
            const u32 ext = (u32(data[pos]) << 21) | (u32(data[pos + 1]) << 14)
                          | (u32(data[pos + 2]) << 7) | u32(data[pos + 3]);
            pos += ext;
        } else if (major == 3) {
            if (pos + 4 > end) return std::nullopt;
            const u32 ext = (u32(data[pos]) << 24) | (u32(data[pos + 1]) << 16)
                          | (u32(data[pos + 2]) << 8) | u32(data[pos + 3]);
            pos += 4 + ext;
        }
        if (pos > end) return std::nullopt;
    }

    // Global unsynchronisation (v2.2/2.3 only).
    std::vector<u8> deunsync;
    std::span<const u8> body;
    if ((flags & 0x80u) && major < 4) {
        deunsync.reserve(end - pos);
        for (std::size_t i = pos; i < end; ++i) {
            deunsync.push_back(data[i]);
            if (data[i] == 0xFF && i + 1 < end && data[i + 1] == 0x00) ++i;
        }
        body = std::span<const u8>(deunsync.data(), deunsync.size());
    } else {
        body = data.subspan(pos, end - pos);
    }

    Tag tag;
    std::size_t bpos = 0;
    while (bpos < body.size()) {
        Frame f;
        bool ok = false;
        if (major == 2)      ok = next_frame_v22(body, bpos, f);
        else if (major == 3) ok = next_frame_v23(body, bpos, f);
        else                 ok = next_frame_v24(body, bpos, f);
        if (!ok) break;
        // --- ID3v2.4 frame flags (spec 4.1.1) -------------------------
// byte1: 0x40 grouping, 0x08 compression, 0x04 encryption,
//        0x02 unsynchronisation, 0x01 data length indicator.
// v2.3 byte1: 0x80 compression, 0x40 encryption, 0x20 grouping.
if (f.unsync) {
    auto clean = strip_unsync(f.body);
    f.body = std::move(clean);
}
const bool v24 = (major == 4);
const bool compressed = v24 ? (f.flags & 0x0008u)
                            : (f.flags & 0x0080u);
const bool encrypted  = v24 ? (f.flags & 0x0004u)
                            : (f.flags & 0x0040u);
const bool grouped    = v24 ? (f.flags & 0x0040u)
                            : (f.flags & 0x0020u);
const bool dli        = v24 && (f.flags & 0x0001u);
// Encrypted frames cannot be interpreted; compressed frames need
// zlib, which the metadata module deliberately does not depend on.
// Skip both rather than mis-parse their payload as text.
if (encrypted || compressed) continue;
if (grouped && !f.body.empty())
    f.body.erase(f.body.begin());
if (dli && f.body.size() >= 4)
    f.body.erase(f.body.begin(), f.body.begin() + 4);
if (f.id == "COMM" || f.id == "COM") handle_comm(f, tag);
        else if (f.id == "APIC" || f.id == "PIC") handle_apic(f, tag);
        else handle_text_frame(f, tag);
    }
    return tag;
}

} // namespace flakepp::metadata::id3v2