// Flake++ — journal.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/journal.hpp"

#include <atomic>
#include <fstream>
#include <string>
#include <system_error>

namespace flakepp::journal {

Journal::Journal(std::filesystem::path path)
    : journal_path_(std::move(path)) {}

Journal::~Journal() {
    if (!committed_) {
        try { rollback(); } catch (...) {}
    }
}

void Journal::backup_file(const std::filesystem::path& path,
                          std::filesystem::path& backup_out) {
    // Unique suffix: repeated modifications of the same file
    // within one journal must not overwrite the first backup.
    static std::atomic<unsigned> seq{0};
    auto bak = path;
    bak += ".flakepp.bak." + std::to_string(seq.fetch_add(1));
    std::error_code ec;
    std::filesystem::copy_file(path, bak,
        std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        throw IoError("journal::backup_file: " + ec.message());
    }
    backup_out = bak;
}

void Journal::append(const char* op, const std::filesystem::path& path) {
    std::ofstream out(journal_path_, std::ios::app);
    if (!out) {
        throw IoError("journal: cannot append to " +
                      journal_path_.string());
    }
    out << op << '\t' << path.string() << '\n';
}

void Journal::record_created(const std::filesystem::path& path) {
    entries_.push_back({Op::Created, path, {}});
    append("created", path);
}

void Journal::record_modified(const std::filesystem::path& path) {
    Entry e{Op::Modified, path, {}};
    backup_file(path, e.backup);
    entries_.push_back(e);
    append("modified", path);
}

void Journal::record_deleted(const std::filesystem::path& path) {
    Entry e{Op::Deleted, path, {}};
    backup_file(path, e.backup);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    entries_.push_back(e);
    append("deleted", path);
}

void Journal::commit() {
    committed_ = true;
    std::error_code ec;
    std::filesystem::remove(journal_path_, ec);
    for (const auto& e : entries_) {
        if (!e.backup.empty()) {
            std::filesystem::remove(e.backup, ec);
        }
    }
}

void Journal::rollback() {
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        std::error_code ec;
        switch (it->op) {
            case Op::Created:
                std::filesystem::remove(it->path, ec);
                break;
            case Op::Modified:
            case Op::Deleted:
                if (!it->backup.empty() &&
                    std::filesystem::exists(it->backup)) {
                    std::filesystem::rename(it->backup, it->path, ec);
                }
                break;
        }
    }
    committed_ = true;
    std::error_code ec;
    std::filesystem::remove(journal_path_, ec);
}

} // namespace flakepp::journal