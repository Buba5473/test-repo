// mp3packercpp — file_io regression: --force semantics must be honoured.
#include <gtest/gtest.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <cstdint>
#if defined(_WIN32)
#include <process.h>   // getpid
#else
#include <unistd.h>    // getpid
#endif
#include "core/file_io.hpp"
using namespace mp3packer;
namespace fs = std::filesystem;
namespace {
struct TempDir {
    fs::path p;
    TempDir() {
        p = fs::temp_directory_path()
          / ("mp3packer_io_" + std::to_string(::getpid()) + "_"
             + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(p);
    }
    ~TempDir() { std::error_code ec; fs::remove_all(p, ec); }
};
std::string slurp(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}
}  // namespace
TEST(FileIo, NoClobberPreservesExistingOutput) {
    TempDir t;
    const auto dst = t.p / "out.bin";
    { std::ofstream o(dst, std::ios::binary); o << "ORIGINAL"; }
    const std::string payload = "NEW";
    const auto rc = core::file_io::write_file_bytes(
        dst, ByteView{reinterpret_cast<const u8*>(payload.data()), payload.size()},
        /*overwrite=*/false);
    EXPECT_FALSE(rc.ok);
    EXPECT_EQ(slurp(dst), "ORIGINAL");
}
TEST(FileIo, OverwriteReplacesOutput) {
    TempDir t;
    const auto dst = t.p / "out.bin";
    { std::ofstream o(dst, std::ios::binary); o << "ORIGINAL"; }
    const std::string payload = "NEW";
    const auto rc = core::file_io::write_file_bytes(
        dst, ByteView{reinterpret_cast<const u8*>(payload.data()), payload.size()},
        /*overwrite=*/true);
    ASSERT_TRUE(rc.ok) << rc.error;
    EXPECT_EQ(slurp(dst), "NEW");
}
TEST(FileIo, EmptyPayloadIsWritten) {
    TempDir t;
    const auto dst = t.p / "empty.bin";
    const auto rc = core::file_io::write_file_bytes(dst, ByteView{}, true);
    ASSERT_TRUE(rc.ok) << rc.error;
    EXPECT_EQ(fs::file_size(dst), 0u);
}