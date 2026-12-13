// Flake++ — config.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/config.hpp"
#include "flakepp/core.hpp"

#include <fstream>
#include <sstream>

namespace flakepp::config {

void Document::load(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) {
        throw IoError("config::load: cannot open " + path.string());
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    load_from_string(ss.str());
}

void Document::load_from_string(std::string_view text) {
    std::string current_section;
    std::size_t pos = 0;
    while (pos < text.size()) {
        auto eol = text.find('\n', pos);
        if (eol == std::string_view::npos) eol = text.size();
        auto line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' ||
                                 line.back() == ' ' ||
                                 line.back() == '\t')) {
            line.remove_suffix(1);
        }
        while (!line.empty() && (line.front() == ' ' ||
                                 line.front() == '\t')) {
            line.remove_prefix(1);
        }
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            current_section = std::string(
                line.substr(1, line.size() - 2));
            continue;
        }
        auto eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        std::string key(line.substr(0, eq));
        std::string value(line.substr(eq + 1));
        while (!key.empty() &&
               (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        while (!value.empty() &&
               (value.front() == ' ' || value.front() == '\t'))
            value.erase(value.begin());
        if (value.size() >= 2 &&
            value.front() == '"' && value.back() == '"') {
            value = value.substr(1, value.size() - 2);
        }
        sections_[current_section][key] = value;
    }
}

std::optional<std::string> Document::get(std::string_view section,
                                          std::string_view key) const {
    auto sit = sections_.find(std::string(section));
    if (sit == sections_.end()) return std::nullopt;
    auto kit = sit->second.find(std::string(key));
    if (kit == sit->second.end()) return std::nullopt;
    return kit->second;
}

int Document::get_int(std::string_view section, std::string_view key,
                      int default_value) const {
    auto v = get(section, key);
    if (!v) return default_value;
    try { return std::stoi(*v); } catch (...) { return default_value; }
}

bool Document::get_bool(std::string_view section, std::string_view key,
                        bool default_value) const {
    auto v = get(section, key);
    if (!v) return default_value;
    return *v == "true" || *v == "1" || *v == "yes";
}

std::string Document::get_string(std::string_view section,
                                  std::string_view key,
                                  std::string_view default_value) const {
    auto v = get(section, key);
    return v ? *v : std::string(default_value);
}

} // namespace flakepp::config