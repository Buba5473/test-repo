// ============================================================================
//  mp3packercpp — Batch directory processor
//  ---------------------------------------------------------------------------
//  This header defines the machinery for processing *directories* of MP3
//  files in parallel — one of the missing features in the original C++ port
//  of mp3packer. It is used by the CLI when the input path is a directory
//  rather than a single file:
//
//      mp3packer /music/library/                    # process whole tree
//      mp3packer /music/library/ -o /optimized/     # mirror to another tree
//      mp3packer /music/library/ --recursive        # include subdirs
//
//  Responsibilities
//  ----------------
//    1. Enumerate all *.mp3 files under a root directory (recursively or not).
//    2. Filter files by configurable predicates (size, name pattern, etc.).
//    3. Process each file through `Mp3Optimizer` in parallel.
//    4. Report per-file and aggregate progress via a callback.
//    5. Aggregate per-file results into a `BatchResult`.
//    6. Handle partial failures — one bad file must not abort the batch.
//    7. Support cancellation at file and directory granularity.
//
//  Parallelism model
//  -----------------
//  Ручной пул потоков (std::thread) с динамическим разбором работ:
//  общий атомарный курсор + массив claim-флагов. Это устраняет
//  хвостовой дисбаланс статических диапазонов и делает отмену
//  гонко-свободной. Каждый воркер обрабатывает один файл за раз,
//  поэтому память ограничена threads * (input_size + output_size).
//
//
//  Thread safety
//  -------------
//  * `DirProcessor` is not thread-safe for concurrent calls to `process()`.
//    Each thread that wants to run a batch must use its own instance.
//  * The progress callback is invoked from worker threads, possibly
//    concurrently. It must be thread-safe. To serialize the callback, set
//    `serialize_progress` to true.
//  * `cancel_flag` is read atomically from all workers.
//
//  Error model
//  -----------
//  Per-file errors are recorded in `FileResult::error_message` and do not abort
//  the batch. A batch is only aborted if:
//    * `cancel_flag` is set.
//    * A fatal I/O error occurs (e.g., cannot read the root directory).
//    * An internal invariant is violated.
//
//  The caller decides how to interpret partial failures by inspecting
//  `BatchResult::files`.
//
//  References
//  ----------
//    - "mp3packer" by Reed Wilson — original batch processing behavior
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CLI_DIR_PROCESSOR_HPP
#define MP3PACKER_CLI_DIR_PROCESSOR_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/optimizer.hpp"
#include "core/types.hpp"

namespace mp3packer::cli {

namespace fs = std::filesystem;

// Типы из mp3packer::core, используемые в конфигурации и реализации
// DirProcessor. В C++ неквалифицированный поиск имени не поднимается
// в соседние пространства имён (`mp3packer::cli` и `mp3packer::core`
// — братья, а не предок-потомок), поэтому вводим их явно.
using mp3packer::core::Mp3Optimizer;
using mp3packer::core::OptimizeError;
using mp3packer::core::OptimizerConfig;

// ============================================================================
//  Constants
// ============================================================================

/// Default file extension filter. Only files ending in `.mp3` (case-
/// insensitive) are processed unless the caller overrides.
inline constexpr std::string_view kDefaultExtension = ".mp3";

/// Suffix appended to the output filename when no output directory is
/// configured. Matches `mp3packer`'s single-file default.
inline constexpr std::string_view kDefaultOutputSuffix = ".optimized.mp3";

/// Default thread count: `std::thread::hardware_concurrency()`, capped at 8
/// to avoid overwhelming slow disks with random I/O.
inline constexpr u32 kDefaultMaxThreads = 8;

// ============================================================================
//  Error type
// ============================================================================

enum class BatchError : u8 {
    Ok = 0,
    RootNotFound,
    RootNotAccessible,
    RootNotDirectory,
    OutputDirCreationFailed,
    Cancelled,
    NoFilesFound,
    TooManyFiles,
    InternalError,
};

[[nodiscard]] constexpr std::string_view
to_string(BatchError e) noexcept
{
    switch (e) {
        case BatchError::Ok:                     return "ok";
        case BatchError::RootNotFound:           return "root directory not found";
        case BatchError::RootNotAccessible:      return "root directory not accessible";
        case BatchError::RootNotDirectory:       return "root path is not a directory";
        case BatchError::OutputDirCreationFailed:return "cannot create output directory";
        case BatchError::Cancelled:              return "cancelled";
        case BatchError::NoFilesFound:           return "no MP3 files found";
        case BatchError::TooManyFiles:           return "too many files to process";
        case BatchError::InternalError:          return "internal error";
    }
    return "unknown";
}

// ============================================================================
//  Per-file status
// ============================================================================

enum class FileStatus : u8 {
    Pending = 0,
    Skipped,
    Success,
    OptimizeFailed,
IoError,
OutputCollision,
Cancelled,
};

[[nodiscard]] constexpr std::string_view
to_string(FileStatus s) noexcept
{
    switch (s) {
        case FileStatus::Pending:         return "pending";
        case FileStatus::Skipped:         return "skipped";
        case FileStatus::Success:         return "success";
        case FileStatus::OptimizeFailed:  return "optimize-failed";
        case FileStatus::IoError:        return "io-error";
case FileStatus::OutputCollision: return "output-collision";
        case FileStatus::Cancelled:       return "cancelled";
    }
    return "?";
}

// ============================================================================
//  Per-file result
// ============================================================================

struct FileResult {
    /// Absolute or relative path to the input file.
    fs::path input_path;

    /// Output path (empty if the file was skipped or processing failed
    /// before the output path was chosen).
    fs::path output_path;

    /// Final status of this file.
    FileStatus status{FileStatus::Pending};

    /// Human-readable error message (empty on success).
    std::string error_message;

    /// Input size in bytes.
    u64 input_bytes{0};

    /// Output size in bytes (0 on failure).
    u64 output_bytes{0};

    /// Bytes saved (positive = smaller output). Computed from
    /// `input_bytes - output_bytes`.
    isize bytes_saved{0};

    /// Compression ratio (output / input). 1.0 on failure.
    /// API extension: per-file diagnostic; the batch summary aggregates
    /// bytes, not per-file ratios.
    MP3PACKER_API_EXTENSION f64 compression_ratio{1.0};

    /// Wall-clock time spent on this file.
    std::chrono::microseconds duration{0};

    /// Frame count in the input. API extension: per-file diagnostic.
    MP3PACKER_API_EXTENSION usize frame_count{0};

    [[nodiscard]] constexpr bool succeeded() const noexcept {
        return status == FileStatus::Success;
    }
    [[nodiscard]] constexpr bool failed() const noexcept {
        return status == FileStatus::OptimizeFailed
            || status == FileStatus::IoError;
    }
    [[nodiscard]] MP3PACKER_API_EXTENSION constexpr bool skipped() const noexcept {
        return status == FileStatus::Skipped;
    }
};

// ============================================================================
//  Filtering
// ============================================================================

/// Predicate deciding whether a file should be processed. The callback
/// receives the file's path and size, and returns true to include it.
///
/// Returning false causes the file to be marked `FileStatus::Skipped`
/// with an empty error message.
// std::move_only_function avoids the heap allocation and virtual
// dispatch that std::function imposes on every call. `const` on
// the call operator makes the filter invocable from const contexts
// (e.g. DirProcessor::accept_file).
//
// Trade-off: DirProcessorConfig is now move-only — callers must
// construct it with an rvalue, or move an lvalue:
//     DirProcessor proc{std::move(cfg)};
//
#if defined(__cpp_lib_move_only_function)
using FileFilter = std::move_only_function<
bool(const fs::path&, u64) const>;
#else
// libc++ toolchains without std::move_only_function (feature-test macro
// absent): fall back to std::function. Its operator() is const, so
// const-context invocation (DirProcessor::accept_file) still works;
// the cost is one heap allocation + virtual dispatch per call.
using FileFilter = std::function<bool(const fs::path&, u64)>;
#endif

/// Built-in filter factories.
namespace filters {

/// Include only files whose extension matches `ext` (case-insensitive).
/// Example: `filters::by_extension(".mp3")`.
[[nodiscard]] FileFilter
by_extension(std::string_view ext);

/// Include only files whose size is at least `min_bytes`.
[[nodiscard]] MP3PACKER_API_EXTENSION FileFilter
by_min_size(u64 min_bytes);

/// Include only files whose size is at most `max_bytes`.
[[nodiscard]] MP3PACKER_API_EXTENSION FileFilter
by_max_size(u64 max_bytes);

/// Include only files whose name contains `substr` (case-sensitive).
[[nodiscard]] MP3PACKER_API_EXTENSION FileFilter
by_name_contains(std::string_view substr);

/// Combine two filters with logical AND. Both must accept.
[[nodiscard]] FileFilter
combine_and(FileFilter a, FileFilter b);

/// Combine two filters with logical OR. At least one must accept.
[[nodiscard]] MP3PACKER_API_EXTENSION FileFilter
combine_or(FileFilter a, FileFilter b);

/// Always accept.
[[nodiscard]] MP3PACKER_API_EXTENSION FileFilter
accept_all();
/// Exclude files whose name ends with `suffix`
/// (ASCII case-insensitive). The default filter uses this to skip
/// the batch's own outputs.
[[nodiscard]] FileFilter exclude_suffix(std::string_view suffix);


} // namespace filters

// ============================================================================
//  Configuration
// ============================================================================

struct DirProcessorConfig {
    // -------------------------------------------------------------------
    //  Directory traversal
    // -------------------------------------------------------------------
    /// If true, recurse into subdirectories. If false, only the immediate
    /// children of the root are considered.
    bool recursive{true};

    /// If true, follow symbolic links (directories are traversed and
    /// file symlinks are processed). If false, ALL symlinks are
    /// skipped (prevents infinite loops and foreign-data ingestion).
    bool follow_symlinks{false};

    /// If true, process hidden files (names starting with '.').
    bool include_hidden{false};

    /// Maximum number of files to enumerate. 0 = unlimited.
    /// Exceeding this limit aborts with `TooManyFiles`.
    usize max_files{0};

    // -------------------------------------------------------------------
    //  Output layout
    // -------------------------------------------------------------------
    /// Output directory. If empty, outputs are written alongside their
    /// inputs with `kDefaultOutputSuffix` appended.
    fs::path output_dir;

    /// If true, create `output_dir` (and parents) if missing.
    bool create_output_dir{true};

    /// If true, preserve the input's relative path under the root when
    /// writing to `output_dir`. Example: if root = `/in` and
    /// output_dir = `/out`, then `/in/a/b/song.mp3` → `/out/a/b/song.mp3`.
    bool preserve_subdirs{true};

    /// If true, overwrite existing output files. Takes precedence
    /// over `skip_existing` when both are set.
    bool overwrite{false};

    /// If true, skip files whose output already exists. Only
    /// effective when `overwrite` is false — if both flags are set,
    /// existing outputs are replaced instead of skipped. Useful for
    /// resuming interrupted batches (leave `overwrite` unset).
    bool skip_existing{false};

    /// If true, delete the input file after successful processing.
    /// Use with caution — there is no undo.
    bool delete_input_on_success{false};
    /// If true, run the full per-file pipeline but never write output
    /// and never delete input. FileResult::output_bytes then reports
    /// the size the file WOULD have. Wired to the CLI --dry-run.
    bool dry_run{false};

    // -------------------------------------------------------------------
    //  Parallelism
    // -------------------------------------------------------------------
    /// Number of worker threads. 0 = auto (min(hardware_concurrency,
    /// kDefaultMaxThreads)).
    u32 threads{0};

    /// If true, sort files by size before processing (largest first).
    /// This improves parallelism efficiency by starting the biggest jobs
    /// early, reducing the tail-latency problem.
    bool sort_by_size_desc{true};

    /// If true, the progress callback is invoked from a single thread
    /// (protected by a mutex). If false, callbacks may run concurrently
    /// from multiple workers, and the callback must be thread-safe.
    bool serialize_progress{true};

    // -------------------------------------------------------------------
    //  Filtering
    // -------------------------------------------------------------------
    /// Custom filter. If empty, `filters::by_extension(".mp3")` is used.
    FileFilter filter;

    // -------------------------------------------------------------------
    //  Optimizer configuration
    // -------------------------------------------------------------------
    /// Configuration forwarded to each `Mp3Optimizer` instance.
    /// Fields in this config override the corresponding fields in
    /// `optimizer`. Typically the caller sets a sensible `optimizer`
    /// and adjusts `optimizer.parse`, `optimizer.huffman`, etc.
    OptimizerConfig optimizer{};

    // -------------------------------------------------------------------
    //  Cancellation
    // -------------------------------------------------------------------
    /// If non-null, workers poll this flag at file boundaries and inside
    /// long-running optimizations.
    std::atomic<bool>* cancel_flag{nullptr};

    // -------------------------------------------------------------------
    //  Safety limits
    // -------------------------------------------------------------------
    /// If a single file fails, continue processing the rest of the batch.
    /// If false, the first failure aborts the batch.
    bool continue_on_error{true};

    /// Maximum number of consecutive failures before aborting. 0 = unlimited.
    /// Useful for catching pathological cases (e.g., corrupt filesystem).
    usize max_consecutive_failures{0};

    /// If true, stop the batch as soon as `cancel_flag` is set.
    /// true: cancellation also interrupts the in-flight file.
    /// false: the current file is finished, then the remaining files
    /// are marked Cancelled and the workers stop.
    bool abort_immediately{true};
};

// ============================================================================
//  Progress reporting
// ============================================================================

/// Progress update delivered to the callback. Unlike `ProgressInfo` from
/// `optimizer.hpp`, this struct describes the *batch*-level state, not
/// individual frames.
struct BatchProgress {
    /// 1-based index in the (possibly size-sorted) SCHEDULING order, NOT
    /// completion order.
    usize file_index{0};

    /// Total number of files in the batch.
    usize file_count{0};

    /// Name of the file just completed (basename only).
    std::string current_file;

    /// Final status of the just-completed file.
    FileStatus status{FileStatus::Pending};

    /// Aggregate counters, atomically updated.
    usize files_succeeded{0};
    usize files_failed{0};
    usize files_skipped{0};
    /// Inputs rejected because their output path was already claimed.
    usize files_collision{0};
    /// Files no longer pending. ONE definition shared by the batch
    /// emitter and the CLI progress callback.
    [[nodiscard]] constexpr usize completed() const noexcept {
        return files_succeeded + files_failed + files_skipped + files_collision;
    }
    /// Cumulative bytes saved across all successful files so far.
    isize bytes_saved{0};

    /// Elapsed wall-clock time since the batch started.
    std::chrono::milliseconds elapsed{0};

    /// Estimated remaining time, or `std::nullopt` if unknown.
    std::optional<std::chrono::milliseconds> eta;

    /// Average throughput in files per second.
    f64 files_per_second{0.0};
};

/// Callback invoked after each file is processed. Return `false` to
/// request cancellation: sets the internal flag AND `cancel_flag`
/// (when provided), interrupting the in-flight optimizer too.
/// CONTRACT: with serialize_progress the callback runs while
/// progress_mutex_ is held. It must not call back into DirProcessor
/// methods that take that mutex (deadlock).
using BatchProgressCallback = std::function<bool(const BatchProgress&)>;

// ============================================================================
//  Batch result
// ============================================================================

struct BatchResult {
    /// Per-file results, indexed by position in the (possibly
    /// size-sorted) input list. Workers write disjoint slots, so the
    /// order matches scheduling order, not completion order. Use
    /// `FileResult::input_path` to identify files.
    std::vector<FileResult> files;

    // ---- Aggregate counters ------------------------------------------------
    usize files_total{0};
    usize files_succeeded{0};
    usize files_failed{0};
    usize files_skipped{0};
/// Inputs mapped to an already-claimed output path (flatten layout).
/// Configuration error, not a processing failure.
usize files_collision{0};
// ---- Byte counters -----------------------------------------------------
    u64 total_input_bytes{0};
    u64 total_output_bytes{0};
    isize total_bytes_saved{0};
    f64   total_compression_ratio{1.0};
    f64   total_percent_saved{0.0};

    // ---- Timing ------------------------------------------------------------
    std::chrono::microseconds total_duration{0};
    std::chrono::microseconds min_file_duration{0};
    std::chrono::microseconds max_file_duration{0};
    f64 files_per_second{0.0};
    f64 mb_per_second{0.0};

    // ---- Outcome -----------------------------------------------------------
    bool was_cancelled{false};
    BatchError fatal_error{BatchError::Ok};

    [[nodiscard]] MP3PACKER_API_EXTENSION constexpr bool all_succeeded() const noexcept {
        return fatal_error == BatchError::Ok
&& files_failed == 0
&& files_collision == 0
&& files_total > 0;
    }

    [[nodiscard]] constexpr bool has_failures() const noexcept {
        return files_failed > 0;
    }
};

// ============================================================================
//  The batch processor
// ============================================================================

class DirProcessor {
public:
    // -------------------------------------------------------------------
    //  Construction
    // -------------------------------------------------------------------
    explicit DirProcessor(DirProcessorConfig cfg = {}) noexcept;

    DirProcessor(const DirProcessor&)            = delete;
    DirProcessor& operator=(const DirProcessor&) = delete;
    DirProcessor(DirProcessor&&) noexcept        = delete;  // mutex/atomics non-movable
    DirProcessor& operator=(DirProcessor&&) noexcept = delete;
    ~DirProcessor() = default;

    // -------------------------------------------------------------------
    //  Main entry point
    // -------------------------------------------------------------------
    //
    //  Enumerates all MP3 files under `root`, filters them, and processes
    //  each in parallel. Returns a `BatchResult` containing per-file
    //  outcomes and aggregate statistics.
    //
    //  A return value of `std::unexpected<BatchError>` indicates a *fatal*
    //  error (root not found, out of memory, cancelled). Per-file errors
    //  are reported inside the `BatchResult`.
    //
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<BatchResult, BatchError>
        process(const fs::path& root) noexcept;

    // -------------------------------------------------------------------
    //  Two-phase API
    // -------------------------------------------------------------------

    /// Phase 1: enumerate and filter files. Useful for showing the user
    /// what will be processed before committing to the batch.
    [[nodiscard]] std::expected<std::vector<fs::path>, BatchError>
    enumerate(const fs::path& root) const noexcept;

    /// Phase 2: process an explicit list of files.
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<BatchResult, BatchError>
        process_files(std::vector<fs::path> files) noexcept;
/// Phase 2 with an explicit root (preserve_subdirs works).
[[nodiscard]] std::expected<BatchResult, BatchError>
process_enumerated(const fs::path& root,
                   std::vector<fs::path> files) noexcept;
/// Total size of the files from the last enumerate() (size cache).
[[nodiscard]] u64 enumerated_total_bytes() const noexcept;


    // -------------------------------------------------------------------
    //  Callbacks
    // -------------------------------------------------------------------
    void set_progress_callback(BatchProgressCallback cb) noexcept {
        progress_cb_ = std::move(cb);
    }

    // -------------------------------------------------------------------
    //  Configuration
    // -------------------------------------------------------------------
    [[nodiscard]] const DirProcessorConfig& config() const noexcept {
        return cfg_;
    }
    /// API extension (external use only): reconfigure between batches.
    void set_config(DirProcessorConfig cfg) noexcept;

    // -------------------------------------------------------------------
    //  Utilities
    // -------------------------------------------------------------------

    /// Compute the output path for a given input file and root directory,
    /// honoring `cfg_.output_dir` and `cfg_.preserve_subdirs`.
    [[nodiscard]] fs::path
    compute_output_path(const fs::path& input,
                        const fs::path& root) const noexcept;

    /// Count .mp3 files under `root` (recursively or not).
    ///
    /// NOTE: this function matches only the default extension
    /// (kDefaultExtension) and ignores `cfg_.filter`. It is
    /// therefore NOT an estimate of `enumerate().size()` when a
    /// custom filter is configured — it is a fast extension-only
    /// count, useful for pre-flight messages before the user has
    /// set up filtering. Callers that need exact counts should
    /// call `enumerate()` and check `.size()`.
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<usize, BatchError>
        count_files(const fs::path& root) const noexcept;

private:
    // -------------------------------------------------------------------
    //  Internal helpers
    // -------------------------------------------------------------------

    /// Validate the root path. Создаёт `output_dir` только при
    /// `create_dirs == true` (вызывается из `process()`).
    /// `enumerate()` / `count_files()` передают `false`, чтобы не иметь
    /// побочных эффектов в read-only операциях.
    [[nodiscard]] std::expected<void, BatchError>
    validate_paths(const fs::path& root,
                   bool            create_dirs = true) const noexcept;

    /// Decide whether a given file passes `cfg_.filter` and other checks.
    /// Returns `std::nullopt` if rejected, or the file size on acceptance.
    [[nodiscard]] std::optional<u64>
    accept_file(const fs::path& path,
                std::optional<u64> known_size = std::nullopt) const noexcept;

    /// Process a single file. Called from worker threads.
    [[nodiscard]] FileResult
    process_one(const fs::path& input, const fs::path& root,
                u32 inner_threads) noexcept;

    /// Общий параллельный цикл (динамический разбор работ через
    /// run_parallel_indexed), используемый `process()` и
    /// `process_files()`. `root` нужен для относительных путей
    /// при `preserve_subdirs`. Пустой root означает плоскую
    /// раскладку.
    [[nodiscard]] std::expected<BatchResult, BatchError>
    run_parallel_workers(std::vector<fs::path> files,
                         const fs::path&       root) noexcept;

    /// Emit a progress update. Thread-safe when `serialize_progress` is set.
    void emit_progress(const BatchProgress& info) noexcept;

    /// Check whether cancellation has been requested (via flag or callback).
    [[nodiscard]] bool should_cancel() const noexcept;

    // -------------------------------------------------------------------
    //  Data members
    // -------------------------------------------------------------------
    DirProcessorConfig       cfg_;
    BatchProgressCallback    progress_cb_;

    // Thread-safe state shared between workers during a batch run.
    mutable std::mutex       progress_mutex_;
    alignas(64) std::atomic<usize> atomic_files_succeeded_{0};
    alignas(64) std::atomic<usize> atomic_files_failed_{0};
    alignas(64) std::atomic<usize> atomic_files_skipped_{0};
    alignas(64) std::atomic<usize> atomic_files_collision_{0};
    alignas(64) std::atomic<i64>   atomic_bytes_saved_{0};
    alignas(64) std::atomic<u64>   atomic_bytes_processed_{0};
    alignas(64) std::atomic<usize> atomic_consecutive_failures_{0};
    std::atomic<bool>        atomic_cancelled_{false};
    // True when WE latched the caller's cancel_flag from a progress
    // callback. Cleared (and the flag reset) at the next batch start so a
    // reused DirProcessor is not born cancelled.
    std::atomic<bool> external_cancel_latched_{false};
    std::chrono::steady_clock::time_point batch_start_time_{};
    // sizes recorded by accept_file(), reused by the sort pass.
    mutable std::unordered_map<fs::path, u64> size_cache_{};
    /// Set when the default filter could not be allocated (OOM): the
    /// processor then accepts NOTHING instead of processing every file.
    bool filter_install_failed_{false};
};

// ============================================================================
//  Free functions
// ============================================================================

/// One-shot convenience: build a processor with `cfg` and run it on `root`.
///
/// Public API (external use only): not called by the in-tree CLI (which sets a
/// progress callback and cancellation flag on the instance).
/// Exposed for external tools that want a fire-and-forget entry
/// point.
[[nodiscard]] MP3PACKER_API_EXTENSION inline std::expected<BatchResult, BatchError>
process_directory(const fs::path&     root,
                  DirProcessorConfig  cfg = {}) noexcept
{
    DirProcessor proc{std::move(cfg)};
    return proc.process(root);
}

/// Recursively count `.mp3` files under `root` using the shared
/// directory walker (extension-only filter). Useful for pre-flight checks.
/// Used by DirProcessor::count_files(); also public API for
/// external batch tools that want a fast extension-only count.
[[nodiscard]] std::expected<usize, BatchError>
count_mp3_files(const fs::path& root,
                bool            recursive = true,
                bool            include_hidden = false,
                bool            follow_symlinks = false) noexcept;

/// Compute the total size of all `.mp3` files under `root`.
/// Slower than `count_mp3_files` because it stats each file.
/// Used by the CLI batch driver for the pre-flight volume report;
/// also public API for external disk-usage estimates.
[[nodiscard]] MP3PACKER_API_EXTENSION std::expected<u64, BatchError>
total_mp3_bytes(const fs::path& root,
                bool            recursive = true,
                bool            include_hidden = false,
                bool            follow_symlinks = false) noexcept;

// ============================================================================
//  Formatting helpers (for CLI output)
// ============================================================================

namespace detail {
/// Escape a path for terminal-safe display (control bytes -> \xNN).
/// Shared by the batch progress emitter and every single-file CLI
/// message, so a crafted filename cannot inject terminal escapes.
[[nodiscard]] std::string display_path(const fs::path& p);
/// Terminal-safe basename abbreviated to `max_bytes`. Shares the escaping
/// and u8->string conversion with display_path().
[[nodiscard]] std::string display_basename(const fs::path& p,
                                           std::size_t max_bytes = 60);
/// Format a byte count in a human-readable way. Exposed here so that
/// `dir_processor.cpp` and `main.cpp` share the same formatter.
[[nodiscard]] std::string
format_bytes_human(u64 bytes);

/// Format a byte delta with an explicit sign.
[[nodiscard]] std::string
format_bytes_delta(isize bytes);

/// Format a duration in a compact form (e.g., "1m23s" or "45ms").
[[nodiscard]] std::string
format_duration(std::chrono::milliseconds d);

} // namespace detail

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kDefaultMaxThreads >= 1 && kDefaultMaxThreads <= 64,
    "Default thread cap must be a reasonable value");

} // namespace mp3packer::cli

#endif // MP3PACKER_CLI_DIR_PROCESSOR_HPP