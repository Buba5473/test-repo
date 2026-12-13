// Flake++ — glob.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/glob.hpp"

namespace flakepp::glob {

namespace {

bool match_rec(std::string_view p, std::string_view s,
               std::size_t pi, std::size_t si) {
    while (pi < p.size() && si < s.size()) {
        if (p[pi] == '*') {
            if (pi + 1 < p.size() && p[pi + 1] == '*') {
                pi += 2;
                while (pi < p.size() && p[pi] == '/') ++pi;
                if (pi == p.size()) return true;
                for (std::size_t i = si; i <= s.size(); ++i) {
                    if (match_rec(p, s, pi, i)) return true;
                }
                return false;
            }
            ++pi;
            for (std::size_t i = si; i <= s.size(); ++i) {
                if (match_rec(p, s, pi, i)) return true;
                if (i < s.size() && s[i] == '/') break;
            }
            return false;
        }
        if (p[pi] == '?') { ++pi; ++si; continue; }
        if (p[pi] != s[si]) return false;
        ++pi; ++si;
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size() && si == s.size();
}

} // namespace

bool matches(std::string_view pattern, std::string_view path) {
    if (match_rec(pattern, path, 0, 0)) return true;
    const auto slash = path.find_last_of('/');
    if (slash != std::string_view::npos) {
        return match_rec(pattern, path.substr(slash + 1), 0, 0);
    }
    return false;
}

} // namespace flakepp::glob