// Flake++ — unicode.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/unicode.hpp"

#include <cstdint>
#include <cstddef>

namespace flakepp::unicode {

namespace {

// Decode one UTF-8 code point starting at byte index i. Returns the
// number of bytes consumed. On malformed input returns 1 and sets cp
// to the raw byte value (lossless pass-through).
int utf8_decode(std::string_view s, std::size_t i, std::uint32_t& cp) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (c0 < 0x80) { cp = c0; return 1; }

    auto cont = [&](std::size_t k) -> bool {
        return i + k < s.size() &&
               (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
    };

    if ((c0 & 0xE0) == 0xC0 && cont(1)) {
        cp = (static_cast<std::uint32_t>(c0 & 0x1F) << 6) |
             (static_cast<unsigned char>(s[i + 1]) & 0x3F);
        return 2;
    }
    if ((c0 & 0xF0) == 0xE0 && cont(1) && cont(2)) {
        cp = (static_cast<std::uint32_t>(c0 & 0x0F) << 12) |
             (static_cast<std::uint32_t>(
                static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
             (static_cast<unsigned char>(s[i + 2]) & 0x3F);
        return 3;
    }
    if ((c0 & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3)) {
        cp = (static_cast<std::uint32_t>(c0 & 0x07) << 18) |
             (static_cast<std::uint32_t>(
                static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
             (static_cast<std::uint32_t>(
                static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
             (static_cast<unsigned char>(s[i + 3]) & 0x3F);
        return 4;
    }
    cp = c0;
    return 1;
}

void utf8_encode(std::uint32_t cp, std::string& out) {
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

// Composition table: (base, combining mark) -> composed. Restricted to
// the cases that appear in real-world metadata.
struct ComposeEntry { std::uint32_t base, mark, composed; };

constexpr ComposeEntry kCompose[] = {
    // Latin-1 Supplement
    {0x0041, 0x0300, 0x00C0}, // A + grave
    {0x0041, 0x0301, 0x00C1}, // A + acute
    {0x0041, 0x0302, 0x00C2}, // A + circumflex
    {0x0041, 0x0303, 0x00C3}, // A + tilde
    {0x0041, 0x0308, 0x00C4}, // A + diaeresis
    {0x0041, 0x030A, 0x00C5}, // A + ring
    {0x0045, 0x0300, 0x00C8},
    {0x0045, 0x0301, 0x00C9},
    {0x0045, 0x0302, 0x00CA},
    {0x0045, 0x0308, 0x00CB},
    {0x0049, 0x0300, 0x00CC},
    {0x0049, 0x0301, 0x00CD},
    {0x0049, 0x0302, 0x00CE},
    {0x0049, 0x0308, 0x00CF},
    {0x004F, 0x0300, 0x00D2},
    {0x004F, 0x0301, 0x00D3},
    {0x004F, 0x0302, 0x00D4},
    {0x004F, 0x0303, 0x00D5},
    {0x004F, 0x0308, 0x00D6},
    {0x0055, 0x0300, 0x00D9},
    {0x0055, 0x0301, 0x00DA},
    {0x0055, 0x0302, 0x00DB},
    {0x0055, 0x0308, 0x00DC},
    {0x0059, 0x0301, 0x00DD},
    {0x0061, 0x0300, 0x00E0},
    {0x0061, 0x0301, 0x00E1},
    {0x0061, 0x0302, 0x00E2},
    {0x0061, 0x0303, 0x00E3},
    {0x0061, 0x0308, 0x00E4},
    {0x0061, 0x030A, 0x00E5},
    {0x0065, 0x0300, 0x00E8},
    {0x0065, 0x0301, 0x00E9},
    {0x0065, 0x0302, 0x00EA},
    {0x0065, 0x0308, 0x00EB},
    {0x0069, 0x0300, 0x00EC},
    {0x0069, 0x0301, 0x00ED},
    {0x0069, 0x0302, 0x00EE},
    {0x0069, 0x0308, 0x00EF},
    {0x006F, 0x0300, 0x00F2},
    {0x006F, 0x0301, 0x00F3},
    {0x006F, 0x0302, 0x00F4},
    {0x006F, 0x0303, 0x00F5},
    {0x006F, 0x0308, 0x00F6},
    {0x0075, 0x0300, 0x00F9},
    {0x0075, 0x0301, 0x00FA},
    {0x0075, 0x0302, 0x00FB},
    {0x0075, 0x0308, 0x00FC},
    {0x0079, 0x0301, 0x00FD},
    {0x0079, 0x0308, 0x00FF},
    // Latin Extended-A (common subset)
    {0x0043, 0x0301, 0x0106},
    {0x0063, 0x0301, 0x0107},
    {0x004E, 0x0303, 0x00D1},
    {0x006E, 0x0303, 0x00F1},
    {0x0053, 0x0301, 0x015A},
    {0x0073, 0x0301, 0x015B},
    {0x005A, 0x0301, 0x0179},
    {0x007A, 0x0301, 0x017A},
};

std::uint32_t try_compose(std::uint32_t base, std::uint32_t mark) {
    for (const auto& e : kCompose) {
        if (e.base == base && e.mark == mark) return e.composed;
    }
    return 0;
}

} // namespace

std::string normalize_nfc(std::string_view in) {
    std::string out;
    out.reserve(in.size());

    std::size_t i = 0;
    std::uint32_t pending = 0;
    bool has_pending = false;
    std::string pending_bytes;

    while (i < in.size()) {
        std::uint32_t cp = 0;
        const int adv = utf8_decode(in, i, cp);
        const std::size_t start = i;
        i += static_cast<std::size_t>(adv);

        // If cp is a combining mark (U+0300..U+036F) and we have a
        // pending base, try to compose.
        if (has_pending && cp >= 0x0300 && cp <= 0x036F) {
            const std::uint32_t composed = try_compose(pending, cp);
            if (composed != 0) {
                pending = composed;
                pending_bytes.clear();
                utf8_encode(pending, pending_bytes);
                continue;
            }
        }

        // Flush pending, then start a new one.
        if (has_pending) out.append(pending_bytes);
        pending_bytes.clear();
        pending = cp;
        has_pending = true;
        utf8_encode(pending, pending_bytes);
        (void)start;
    }
    if (has_pending) out.append(pending_bytes);
    return out;
}

} // namespace flakepp::unicode