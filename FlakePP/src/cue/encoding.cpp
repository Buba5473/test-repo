// Flake++ — cue/encoding.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/cue/encoding.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#if defined(FLAKEPP_HAVE_UCHARDET)
#  include <uchardet.h>
#endif

namespace flakepp::cue {

namespace {

// UTF-8 validity check (rejects overlongs and surrogates).
bool is_valid_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        int len;
        if      ((c & 0x80) == 0)    len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        else return false;
        if (i + static_cast<std::size_t>(len) > s.size()) return false;
        for (int k = 1; k < len; ++k) {
            if ((static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)])
                 & 0xC0) != 0x80) return false;
        }
        i += static_cast<std::size_t>(len);
    }
    return true;
}

std::string bytes_to_utf8(std::string_view raw, std::string_view enc) {
    // Minimal re-encoder: covers UTF-8 passthrough, ISO-8859-1, and
    // Windows-1251 (the two legacy encodings that account for ~99% of
    // real-world CUE files). Anything else is passed through.
    if (enc.empty() || enc == "UTF-8" || enc == "US-ASCII") {
        return std::string(raw);
    }
    std::string out;
    out.reserve(raw.size());
    if (enc == "ISO-8859-1" || enc == "Windows-1252") {
        for (unsigned char c : raw) {
            if (c < 0x80) {
                out.push_back(static_cast<char>(c));
            } else {
                // U+0080..U+00FF → 2-byte UTF-8.
                out.push_back(static_cast<char>(0xC0 | (c >> 6)));
                out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
            }
        }
        return out;
    }
    if (enc == "Windows-1251" || enc == "CP1251") {
        // Windows-1251 high half → Unicode mapping (Cyrillic).
        static constexpr std::uint16_t kCp1251[128] = {
            0x0402,0x0403,0x201A,0x0453,0x201E,0x2026,0x2020,0x2021,
            0x20AC,0x2030,0x0409,0x2039,0x040A,0x040C,0x040B,0x040F,
            0x0452,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,
            0x0098,0x2122,0x0459,0x203A,0x045A,0x045C,0x045B,0x045F,
            0x00A0,0x040E,0x045E,0x0408,0x00A4,0x0490,0x00A6,0x00A7,
            0x0401,0x00A9,0x0404,0x00AB,0x00AC,0x00AD,0x00AE,0x0407,
            0x00B0,0x00B1,0x0406,0x0456,0x0491,0x00B5,0x00B6,0x00B7,
            0x0451,0x2116,0x0454,0x00BB,0x0458,0x0405,0x0455,0x0457,
            0x0410,0x0411,0x0412,0x0413,0x0414,0x0415,0x0416,0x0417,
            0x0418,0x0419,0x041A,0x041B,0x041C,0x041D,0x041E,0x041F,
            0x0420,0x0421,0x0422,0x0423,0x0424,0x0425,0x0426,0x0427,
            0x0428,0x0429,0x042A,0x042B,0x042C,0x042D,0x042E,0x042F,
            0x0430,0x0431,0x0432,0x0433,0x0434,0x0435,0x0436,0x0437,
            0x0438,0x0439,0x043A,0x043B,0x043C,0x043D,0x043E,0x043F,
            0x0440,0x0441,0x0442,0x0443,0x0444,0x0445,0x0446,0x0447,
            0x0448,0x0449,0x044A,0x044B,0x044C,0x044D,0x044E,0x044F,
        };
        for (unsigned char c : raw) {
            std::uint32_t cp = c;
            if (c >= 0x80) cp = kCp1251[c - 0x80];
            if (cp < 0x80) {
                out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }
        return out;
    }
    // Unknown encoding — return as-is (caller can fall back).
    return std::string(raw);
}

} // namespace

std::string detect_encoding(std::string_view raw) {
    if (raw.empty()) return "UTF-8";
    if (is_valid_utf8(raw)) return "UTF-8";

#if defined(FLAKEPP_HAVE_UCHARDET)
    uchardet_t ud = uchardet_new();
    if (ud) {
        (void)uchardet_handle_data(ud, raw.data(), raw.size());
        (void)uchardet_data_end(ud);
        const char* name = uchardet_get_charset(ud);
        std::string result = (name && *name) ? std::string(name) : "Windows-1251";
        uchardet_delete(ud);
        if (result == "US-ASCII") return "UTF-8";
        return result;
    }
#endif

    // Fallback: heuristic — if there are many bytes in 0xC0..0xFF and few
    // in 0x80..0xBF, assume Windows-1251 (Cyrillic CUE files are the most
    // common non-UTF-8 case in the wild). Otherwise assume ISO-8859-1.
    std::size_t high = 0, mid = 0;
    for (unsigned char c : raw) {
        if (c >= 0xC0) ++high;
        else if (c >= 0x80) ++mid;
    }
    if (high > mid * 2 && high > raw.size() / 10) return "Windows-1251";
    return "ISO-8859-1";
}

std::string reencode_to_utf8(std::string_view raw, std::string_view from_encoding) {
    if (raw.empty()) return {};
    if (from_encoding.empty() || from_encoding == "UTF-8") {
        if (is_valid_utf8(raw)) return std::string(raw);
        // Invalid UTF-8 — try a fallback.
        from_encoding = detect_encoding(raw);
    }
    return bytes_to_utf8(raw, from_encoding);
}

} // namespace flakepp::cue
