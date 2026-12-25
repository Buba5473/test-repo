// mp3packercpp — batch regression: output-path collisions are a
// configuration error, not a processing failure.
#include <gtest/gtest.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include "cli/dir_processor.hpp"
using namespace mp3packer;
using namespace mp3packer::cli;
namespace fs = std::filesystem;
namespace {
struct TempTree {
    fs::path root;
    explicit TempTree(const char* tag) {
        root = fs::temp_directory_path()
             / (std::string("mp3packer_batch_") + tag + "_"
                + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(root / "a");
        fs::create_directories(root / "b");
        std::ofstream(root / "a" / "same.mp3") << "x";
        std::ofstream(root / "b" / "same.mp3") << "y";
    }
    ~TempTree() { std::error_code ec; fs::remove_all(root, ec); }
};
}  // namespace
TEST(BatchProgress, CompletedCountsEveryTerminalState) {
    BatchProgress p{};
    p.files_succeeded = 3; p.files_failed = 1;
    p.files_skipped = 2;   p.files_collision = 4;
    EXPECT_EQ(p.completed(), 10u);
}
TEST(FileStatus, CollisionIsNotAFailure) {
    FileResult fr{};
    fr.status = FileStatus::OutputCollision;
    EXPECT_FALSE(fr.failed());
    EXPECT_FALSE(fr.succeeded());
    EXPECT_EQ(to_string(FileStatus::OutputCollision), "output-collision");
}
TEST(BatchResult, CollisionsBlockAllSucceeded) {
    BatchResult br{};
    br.files_total = 2; br.files_succeeded = 1; br.files_collision = 1;
    EXPECT_FALSE(br.all_succeeded());
    EXPECT_FALSE(br.has_failures());
}
TEST(DirProcessor, FlattenCollisionIsCountedSeparately) {
    TempTree t("collide");
    DirProcessorConfig cfg{};
    cfg.output_dir        = t.root / "out";
    cfg.preserve_subdirs  = false;   // flatten -> both map to out/same.mp3
    cfg.dry_run           = true;    // never touch the filesystem
    cfg.threads           = 1;
    cfg.recursive         = true;
    DirProcessor proc{std::move(cfg)};
    auto rc = proc.process(t.root);
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(rc->files_total, 2u);
    EXPECT_EQ(rc->files_collision, 1u);
    EXPECT_EQ(rc->files_failed, 0u);
}