// Flake++ — glob.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/glob.hpp"

#include <vector>
namespace flakepp::glob {

namespace {
// Recursive matcher with a failure memo. Without it, patterns like
// "*a*a*a*b" against a long path explore exponentially many splits —
// --exclude takes user input, so that is a CPU-DoS surface.
bool match_rec(std::string_view p, std::string_view s,
               std::size_t pi, std::size_t si,
               std::vector<unsigned char>& memo) {
    const std::size_t stride = s.size() + 1;
    const std::size_t slot = pi * stride + si;
    if (slot < memo.size() && memo[slot]) return false;
    bool ok = false;
    std::size_t lp = pi, ls = si;
    while (lp < p.size() && ls < s.size()) {
        if (p[lp] == '*') {
            if (lp + 1 < p.size() && p[lp + 1] == '*') {
                lp += 2;
                while (lp < p.size() && p[lp] == '/') ++lp;
                if (lp == p.size()) { ok = true; break; }
                for (std::size_t i = ls; i <= s.size(); ++i) {
                    if (match_rec(p, s, lp, i, memo)) { ok = true; break; }
                }
            } else {
                ++lp;
                for (std::size_t i = ls; i <= s.size(); ++i) {
                    if (match_rec(p, s, lp, i, memo)) { ok = true; break; }
                    if (i < s.size() && s[i] == '/') break;
                }
            }
            break;
        }
        if (p[lp] == '?') {
            if (s[ls] == '/') break;
            ++lp; ++ls; continue;
        }
        if (p[lp] != s[ls]) break;
        ++lp; ++ls;
    }
    if (!ok && ls == s.size()) {
        while (lp < p.size() && p[lp] == '*') ++lp;
        ok = (lp == p.size());
    }
    if (!ok && slot < memo.size()) memo[slot] = 1;
    return ok;
}

bool match_with_memo(std::string_view p, std::string_view s) {
    const std::size_t cells = (p.size() + 1) * (s.size() + 1);
    if (cells > (1u << 22)) return false;   // pathological input: refuse
    std::vector<unsigned char> memo(cells, 0);
    return match_rec(p, s, 0, 0, memo);
}
} // namespace

bool matches(std::string_view pattern, std::string_view path) {
    if (match_with_memo(pattern, path)) return true;
    const auto slash = path.find_last_of('/');
    if (slash != std::string_view::npos) {
    return match_with_memo(pattern, path.substr(slash + 1));
    }
    return false;
}

} // namespace flakepp::glob