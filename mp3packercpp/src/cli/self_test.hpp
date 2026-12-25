// ============================================================================
//  mp3packercpp — built-in regression self-test (public interface)
//  ---------------------------------------------------------------------------
//  Dependency-free regression layer compiled into the CLI. It complements —
//  never replaces — scripts/test_{matrix,regression,random}.sh, which cover
//  real-encoder corpora and cross-decoder verification that cannot be embedded.
//
//  The engine is localization-free: it returns a structured Report and the
//  CLI renders it through cli/i18n.hpp. This keeps the engine unit-testable.
//
//  License: MIT
// ============================================================================
#ifndef MP3PACKER_CLI_SELF_TEST_HPP
#define MP3PACKER_CLI_SELF_TEST_HPP

#include "core/types.hpp"
#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

namespace mp3packer::cli::selftest {

enum class Depth : mp3packer::u8 { Quick = 0, Full = 1 };

/// ONE default seed value; Config::seed and the CLI default are
/// pinned equal by a static_assert in self_test.cpp.
inline constexpr mp3packer::u64 kDefaultSeed = 42;

struct Config {
    Depth depth{Depth::Quick};
    /// Default corpus seed. Pinned against cli::args::kDefaultSelfTestSeed
    /// by a static_assert in self_test.cpp (this header stays
    /// dependency-light and does not include args.hpp).
    mp3packer::u64 seed{kDefaultSeed};
    mp3packer::usize fuzz_iterations{0};
    /// Empty = synthetic corpus only. Non-empty = also run the battery over
    /// real .mp3 files found under this directory.
    std::filesystem::path corpus_dir;
    std::atomic<bool>* cancel_flag{nullptr};
};

struct Check {
    enum class Status { Ok, Failed, Skipped };
    std::string name;
    Status status{Status::Ok};
    std::string detail;
};

struct Report {
    std::vector<Check> invariants;
    mp3packer::usize cases_total{0};
    mp3packer::usize cases_passed{0};
    mp3packer::usize cases_failed{0};
    mp3packer::usize cases_skipped{0};
    std::vector<std::string> failures;
    std::string corpus_dir;
    mp3packer::usize corpus_files{0};
    bool pcm_ran{false};
    std::string pcm_skip_reason;
    mp3packer::usize pcm_checked{0};
    mp3packer::usize pcm_failed{0};
    mp3packer::usize fuzz_iterations{0};
    mp3packer::usize fuzz_failures{0};
    bool cancelled{false};

    [[nodiscard]] bool ok() const noexcept {
        if (cancelled || cases_failed != 0 || pcm_failed != 0
            || fuzz_failures != 0 || !failures.empty()) {
            return false;
        }
        for (const auto& c : invariants) {
            if (c.status == Check::Status::Failed) return false;
        }
        return cases_passed != 0;
    }
};

/// Run the full battery. Never throws; internal failures become report rows.
[[nodiscard]] Report run(const Config& cfg);

} // namespace mp3packer::cli::selftest
#endif // MP3PACKER_CLI_SELF_TEST_HPP