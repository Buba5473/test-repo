// Flake++ — cue.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/cue.hpp"
#include "flakepp/cue/encoding.hpp"

#include <fstream>
#include <limits>
#include <iterator>
#include <sstream>

namespace flakepp::cue {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

// MM:SS:FF at 75 frames/s → samples at sample_rate.
u64 parse_msf(std::string_view s, int sample_rate) {
    if (sample_rate <= 0) {
        throw FormatError("cue: sample_rate must be positive");
    }
    int parts[3] = {0, 0, 0};
    int part = 0;
    int cur = 0;
    for (char c : s) {
        if (c == ':') {
            if (part < 3) parts[part] = cur;
            cur = 0;
            ++part;
        } else if (c >= '0' && c <= '9') {
            if (cur > (std::numeric_limits<int>::max() - (c - '0')) / 10) {
                throw FormatError("cue: timestamp component too large");
            }
            cur = cur * 10 + (c - '0');
        } else {
            break;
        }
    }
    if (part < 3) parts[part] = cur;
    const std::uint64_t mm = static_cast<std::uint64_t>(parts[0]);
    const std::uint64_t ss = static_cast<std::uint64_t>(parts[1]);
    const std::uint64_t ff = static_cast<std::uint64_t>(parts[2]);
    const std::uint64_t sr = static_cast<std::uint64_t>(sample_rate);
    const std::uint64_t min_sec = mm * 60 + ss;
    if (min_sec > UINT64_MAX / sr) {
        throw FormatError("cue: timestamp out of range");
    }
    const std::uint64_t whole = min_sec * sr;
    if (ff > UINT64_MAX / sr) {
        throw FormatError("cue: timestamp out of range");
    }
    const std::uint64_t frac = (ff * sr) / 75;
    if (whole > UINT64_MAX - frac) {
        throw FormatError("cue: timestamp out of range");
    }
    return whole + frac;
}

std::string unquote(std::string_view s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        return std::string(s.substr(1, s.size() - 2));
    }
    return std::string(s);
}

} // namespace

Album parse_text(std::string_view text, int sample_rate) {
    Album album;
    album.sample_rate = sample_rate;
    Track* current = nullptr;

    std::istringstream stream{std::string(text)};
    std::string line;
    while (std::getline(stream, line)) {
        std::string_view sv = trim(line);
        if (sv.empty()) continue;
        if (sv.size() >= 3 && sv.substr(0, 3) == "REM") {
// Standard CUE stores GENRE/DATE inside REM comments.
const auto rest = trim(sv.substr(3));
const auto sp2 = rest.find(' ');
const auto key = sp2 == std::string_view::npos ? rest : rest.substr(0, sp2);
const auto val = sp2 == std::string_view::npos
? std::string_view{} : trim(rest.substr(sp2 + 1));
if (key == "GENRE") album.genre = unquote(val);
else if (key == "DATE") album.date = unquote(val);
continue;
}
        // FILE line: increment counter, image path itself is
        // ignored (we use --input-flac to select the source).
        if (sv.size() >= 4 && sv.substr(0, 4) == "FILE") {
            ++album.file_count;
            continue;
        }

        const auto sp = sv.find(' ');
        if (sp == std::string_view::npos) continue;
        const auto cmd = sv.substr(0, sp);
        const auto arg = trim(sv.substr(sp + 1));

        if (cmd == "TRACK") {
            const auto type_pos = arg.find(' ');
            const auto num_sv =
                type_pos == std::string_view::npos ? arg
                                                   : arg.substr(0, type_pos);
            Track t;
            try { t.number = std::stoi(std::string(num_sv)); }
            catch (...) { continue; }
            album.tracks.push_back(std::move(t));
            current = &album.tracks.back();
            continue;
        }

        if (cmd == "INDEX") {
            if (!current) continue;
            const auto idx_sp = arg.find(' ');
            if (idx_sp == std::string_view::npos) continue;
            Index idx;
            try {
                idx.number = std::stoi(std::string(arg.substr(0, idx_sp)));
            } catch (...) { continue; }
            idx.samples = parse_msf(trim(arg.substr(idx_sp + 1)),
                                     sample_rate);
            current->indices.push_back(idx);
            if (idx.number == 0) {
                current->has_pregap = true;
                current->pregap_start_sample = idx.samples;
            }
            continue;
        }

        const std::string value = unquote(arg);
        if (cmd == "PERFORMER") {
            if (current) current->performer = value;
            else album.performer = value;
        } else if (cmd == "TITLE") {
            if (current) current->title = value;
            else album.title = value;
        } else if (cmd == "SONGWRITER") {
            if (current) current->songwriter = value;
        } else if (cmd == "PREGAP") {
    // PREGAP directive: gap is NOT stored in the audio
    // file (left-out style). Track-level attribute is
    // tracked in Album::has_pregap_directive for style
    // classification; positions are unaffected.
    album.has_pregap_directive = true;
} else if (cmd == "GENRE") {
            album.genre = value;
        } else if (cmd == "DATE") {
            album.date = value;
        }
    }
    return album;
}

Style detect_style(const Album& album) {
    if (album.tracks.empty()) return Style::Unknown;
    if (album.file_count > 1) return Style::FilePerTrack;
    if (album.has_pregap_directive) return Style::GapsLeftOut;

    bool any_pregap = false;
    for (const auto& t : album.tracks) {
        if (t.has_pregap) { any_pregap = true; break; }
    }
    if (!any_pregap) return Style::GapsLeftOut;

    // Heuristic: HTOA-like start (pregap of track 0 at
    // sample 0) is the EAC/LAME single-file convention where
    // gaps trail each track (appended). Any other layout is
    // treated as prepended. Full precision would require
    // decoding the audio to measure gap lengths; that is
    // intentionally out of scope for a structural classifier.
    if (album.tracks[0].has_pregap
        && album.tracks[0].pregap_start_sample == 0) {
        return Style::GapsAppended;
    }
    return Style::GapsPrepended;
}

const char* style_name(Style s) noexcept {
    switch (s) {
        case Style::SingleFileWithCUE:        return "single-file";
        case Style::SingleFileWithEmbeddedCUE:return "single-file-embedded";
        case Style::FilePerTrack:             return "file-per-track";
        case Style::GapsAppended:             return "appended";
        case Style::GapsPrepended:            return "prepended";
        case Style::GapsLeftOut:              return "left-out";
        case Style::Unknown:                  return "unknown";
    }
    return "unknown";
}

Album parse_file(const std::filesystem::path& path,
                 int sample_rate) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw IoError("cue::parse_file: cannot open " + path.string());
    }
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    // Auto-detect encoding and re-encode to UTF-8.
    const std::string encoding = detect_encoding(text);
    const std::string utf8 = reencode_to_utf8(text, encoding);
    return parse_text(utf8, sample_rate);
}

} // namespace flakepp::cue