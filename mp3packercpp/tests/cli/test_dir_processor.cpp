// ============================================================================
//  Unit tests for the batch directory processor.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "cli/dir_processor.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

using namespace mp3packer::cli;
namespace fs = std::filesystem;

namespace {

/// RAII temporary directory. Uniquifies the path with a monotonically
/// increasing counter + steady_clock timestamp, creates it in the
/// constructor, and removes it recursively in the destructor (even on
/// exception, thanks to noexcept + std::error_code). Removes the
/// flakiness of the previous hard-coded "mp3packer_test_empty" name,
/// which could collide across parallel test runs or survive an
/// interrupted run.
class TempDir {
public:
    TempDir()
        : path_{make_unique_path()}
    {
        std::error_code ec;
        fs::create_directories(path_, ec);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);   // ignore errors
    }

    TempDir(const TempDir&)            = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] const fs::path& path() const noexcept { return path_; }

private:
    [[nodiscard]] static fs::path make_unique_path() {
        static std::atomic<std::uint64_t> counter{0};
        const auto ts = std::chrono::steady_clock::now()
                            .time_since_epoch().count();
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        return fs::temp_directory_path()
             / ("mp3packer_test_" + std::to_string(ts)
                + "_" + std::to_string(id));
    }

    fs::path path_;
};

} // anonymous namespace

TEST(DirProcessor, EnumerateMissingDirFails) {
    DirProcessorConfig cfg;
    DirProcessor proc{std::move(cfg)};
    auto result = proc.enumerate("/nonexistent/path/xyz123_mp3packer");
    ASSERT_FALSE(result.has_value());
}

TEST(DirProcessor, EnumerateEmptyDirNoFiles) {
    const TempDir tmp;
    DirProcessorConfig cfg;
    DirProcessor proc{std::move(cfg)};
    auto result = proc.enumerate(tmp.path());
    // No MP3 files → NoFilesFound
    ASSERT_FALSE(result.has_value());
    // TempDir cleans up in its destructor.
}

TEST(DirProcessor, ComputeOutputPathAddsSuffix) {
    DirProcessorConfig cfg;
    cfg.output_dir.clear();
    DirProcessor proc{std::move(cfg)};
    auto out = proc.compute_output_path("music.mp3", "");
    EXPECT_EQ(out.filename().string(), "music.optimized.mp3");
}

TEST(DirProcessor, ComputeOutputPathPreservesSubdirs) {
    DirProcessorConfig cfg;
    cfg.output_dir       = "/out";
    cfg.preserve_subdirs = true;
    DirProcessor proc{std::move(cfg)};
    auto out = proc.compute_output_path("/in/a/b/song.mp3", "/in");
    EXPECT_EQ(out, fs::path{"/out/a/b/song.mp3"});
}

TEST(DirProcessor, ComputeOutputPathFlatten) {
    DirProcessorConfig cfg;
    cfg.output_dir       = "/out";
    cfg.preserve_subdirs = false;
    DirProcessor proc{std::move(cfg)};
    auto out = proc.compute_output_path("/in/a/b/song.mp3", "/in");
    EXPECT_EQ(out, fs::path{"/out/song.mp3"});
}

TEST(DirProcessor, CountFilesMissingDirFails) {
    DirProcessorConfig cfg;
    DirProcessor proc{std::move(cfg)};
    auto result = proc.count_files("/nonexistent/xyz_mp3packer");
    ASSERT_FALSE(result.has_value());
}

TEST(DirFilters, ByExtensionMp3) {
    auto f = filters::by_extension(".mp3");
    EXPECT_TRUE (f("a.mp3", 100));
    EXPECT_TRUE (f("A.MP3", 100));
    EXPECT_FALSE(f("a.wav", 100));
    EXPECT_FALSE(f("a.mp3.bak", 100));
}

TEST(DirFilters, ByMinSize) {
    auto f = filters::by_min_size(1000);
    EXPECT_TRUE (f("a.mp3", 1000));
    EXPECT_TRUE (f("a.mp3", 2000));
    EXPECT_FALSE(f("a.mp3",  999));
}

TEST(DirFilters, ByMaxSize) {
    auto f = filters::by_max_size(1000);
    EXPECT_TRUE (f("a.mp3",  500));
    EXPECT_TRUE (f("a.mp3", 1000));
    EXPECT_FALSE(f("a.mp3", 1001));
}

TEST(DirFilters, CombineAnd) {
    auto f = filters::combine_and(
        filters::by_extension(".mp3"),
        filters::by_min_size(1000));
    EXPECT_TRUE (f("a.mp3", 2000));
    EXPECT_FALSE(f("a.mp3",  500));
    EXPECT_FALSE(f("a.wav", 2000));
}

TEST(DirFilters, CombineOr) {
    auto f = filters::combine_or(
        filters::by_extension(".mp3"),
        filters::by_extension(".wav"));
    EXPECT_TRUE (f("a.mp3", 100));
    EXPECT_TRUE (f("a.wav", 100));
    EXPECT_FALSE(f("a.ogg", 100));
}

TEST(DirFilters, AcceptAll) {
    auto f = filters::accept_all();
    EXPECT_TRUE(f("anything", 0));
    EXPECT_TRUE(f("anything", 1'000'000'000));
}

// ---------------------------------------------------------------------------
//  Regression: the flatten collision guard must pre-mark duplicate output
//  basenames as IoError instead of letting the last writer silently win.
// ---------------------------------------------------------------------------
TEST(DirProcessor, FlattenCollisionGuardMarksDuplicates) {
    const TempDir tmp;
    const fs::path root = tmp.path() / "in";
    const fs::path out  = tmp.path() / "out";
    std::error_code ec;
    fs::create_directories(root / "a", ec);
    fs::create_directories(root / "b", ec);
    { std::ofstream{root / "a" / "song.mp3"} << "x"; }
    { std::ofstream{root / "b" / "song.mp3"} << "x"; }

    DirProcessorConfig cfg;
    cfg.output_dir       = out;
    cfg.preserve_subdirs = false;   // flatten: both map to out/song.mp3
    cfg.dry_run          = true;
    cfg.threads          = 1;
    DirProcessor proc{std::move(cfg)};

    auto rc = proc.process(root);
    ASSERT_TRUE(rc.has_value());
    ASSERT_EQ(rc->files.size(), 2u);

    std::size_t collisions = 0;
    for (const auto& fr : rc->files) {
        if (fr.error_message.find("collision") != std::string::npos) {
            EXPECT_EQ(fr.status, FileStatus::IoError);
            ++collisions;
        }
    }
    EXPECT_EQ(collisions, 1u)
        << "exactly one of the two duplicates must be pre-marked";
}

#ifndef _WIN32
TEST(DirProcessor, FileSymlinksSkippedWhenNotFollowing) {
    const TempDir tmp;
    const fs::path root = tmp.path() / "in";
    std::error_code ec;
    fs::create_directories(root, ec);
    const fs::path real = tmp.path() / "real.mp3";
    { std::ofstream{real} << "x"; }
    const fs::path link = root / "link.mp3";
    fs::create_symlink(real, link, ec);
    if (ec) GTEST_SKIP() << "symlink creation unsupported";

    DirProcessorConfig cfg;
    cfg.follow_symlinks = false;
    cfg.threads = 1;
    DirProcessor proc{std::move(cfg)};
    auto files = proc.enumerate(root);
    EXPECT_FALSE(files.has_value());   // NoFilesFound: the only entry is a symlink

    DirProcessorConfig cfg2;
    cfg2.follow_symlinks = true;
    cfg2.threads = 1;
    DirProcessor proc2{std::move(cfg2)};
    auto files2 = proc2.enumerate(root);
    ASSERT_TRUE(files2.has_value());
    EXPECT_EQ(files2->size(), 1u);
}
#endif