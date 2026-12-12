// Flake++ — journal.hpp
// Undo journal: records created / modified / deleted files so a failed
// batch operation can be rolled back. The destructor rolls back
// automatically if commit() was never called.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>
#include <vector>

namespace flakepp::journal {

class Journal {
public:
    explicit Journal(std::filesystem::path path);
    ~Journal();

    Journal(const Journal&)            = delete;
    Journal& operator=(const Journal&) = delete;

    void record_created(const std::filesystem::path& path);
    void record_modified(const std::filesystem::path& path);
    void record_deleted(const std::filesystem::path& path);

    void commit();
    void rollback();

private:
    enum class Op { Created, Modified, Deleted };
    struct Entry {
        Op op;
        std::filesystem::path path;
        std::filesystem::path backup;
    };
    std::filesystem::path journal_path_;
    std::vector<Entry> entries_;
    bool committed_ = false;

    void backup_file(const std::filesystem::path& path,
                     std::filesystem::path& backup_out);
    void append(const char* op, const std::filesystem::path& path);
};

} // namespace flakepp::journal