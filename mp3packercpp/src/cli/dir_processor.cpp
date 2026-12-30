// ============================================================================
//  mp3packercpp — Batch directory processor implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the DirProcessor class and the free
//  functions declared in `dir_processor.hpp`.
//
//  Structure
//  ---------
//    1. Anonymous-namespace helpers:
//         - extension comparison (case-insensitive)
//         - path normalization / relative computation
//         - file read/write with rich error reporting
//         - thread count resolution
//         - range splitting for worker chunks
//
//    2. filters:: namespace — filter factories.
//
//    3. DirProcessor methods:
//         - construction / configuration
//         - validate_paths / accept_file
//         - enumerate / count_files
//         - compute_output_path
//         - should_cancel / emit_progress
//         - process_one (worker for a single file)
//         - run_parallel_workers (common core loop)
//         - process / process_files (public entry points)
//
//    4. Free functions:
//         - count_mp3_files
//         - total_mp3_bytes
//
//    5. detail:: formatters (used by CLI output)
//
//  Parallelism model
//  -----------------
//  We use a manual thread pool rather than `std::execution::par_unseq`
//  because file I/O is the bottleneck and par_unseq gives no guarantee
//  about thread binding or scheduling. The model:
//
//    * One shared atomic cursor hands out file indices on demand
//      (dynamic work-stealing), so heterogeneous file sizes do not
//      leave a long tail on one worker.
//    * A claim array makes cancellation race-free.
//    * Progress and cancellation use atomic counters.
//
//  Each worker holds at most one input + one output buffer.
//
//  License: MIT
// ============================================================================

#include "core/file_io.hpp"
#include "core/parallel.hpp"
#include "core/range_split.hpp"
#include "cli/dir_processor.hpp"
#include "platform/unicode_path.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <new>
#include <print>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// On POSIX we include <cerrno> for errno in fopen/fread error messages.
#ifndef _WIN32
#  include <cerrno>
#endif

namespace mp3packer::cli {
// display_path / display_basename объявлены в mp3packer::cli::detail
// (dir_processor.hpp + нижняя секция этого TU). Неквалифицированные
// вызовы внутри методов требуют using-деклараций: поиск имён из
// mp3packer::cli не спускается во вложенный namespace detail.
using mp3packer::cli::detail::display_path;
using mp3packer::cli::detail::display_basename;

// ============================================================================
//  Anonymous namespace: internal helpers
// ============================================================================

namespace {

using Clock = std::chrono::steady_clock;
using Ms    = std::chrono::milliseconds;
using Us    = std::chrono::microseconds;

// ---------------------------------------------------------------------------
//  Extension matching (delegates to platform/unicode_path.hpp)
// ---------------------------------------------------------------------------

using mp3packer::platform::upath::has_extension;

// ---------------------------------------------------------------------------
//  Path helpers
// ---------------------------------------------------------------------------

using mp3packer::platform::upath::relative_safe;
[[nodiscard]] inline fs::path
safe_relative(const fs::path& p, const fs::path& b) noexcept
{ return relative_safe(p, b); }

[[nodiscard]] bool
ensure_directory(const fs::path& dir, bool create_parents) noexcept
{
    std::error_code ec;
    if (fs::exists(dir, ec)) {
        return fs::is_directory(dir, ec) && !ec;
    }
    if (!create_parents) return false;

    std::error_code create_ec;
    fs::create_directories(dir, create_ec);
    return !create_ec;
}

// ---------------------------------------------------------------------------
//  File I/O with rich error reporting
// ---------------------------------------------------------------------------

// File I/O adapters: dir_processor and file_io share identical
// result shapes. Aliases keep call sites unchanged while
// eliminating the duplicated struct definitions.
using mp3packer::core::file_io::ReadResult;
using mp3packer::core::file_io::read_file_bytes;
using mp3packer::core::file_io::WriteResult;
using mp3packer::core::file_io::write_file_bytes;

// ---------------------------------------------------------------------------
//  Thread count resolution
// ---------------------------------------------------------------------------

[[nodiscard]] u32
resolve_thread_count(u32 requested) noexcept
{
    // Shared helper: same cap semantics as the inner Huffman
    // recompression (max 8 auto, max 256 explicit).
    return mp3packer::core::resolve_thread_count(
        requested, kDefaultMaxThreads, 256u);
}

// ---------------------------------------------------------------------------
//  Range splitting
// ---------------------------------------------------------------------------
//
//  Range splitting lives in core/range_split.hpp, shared with the
//  optimizer's parallel Huffman recompression. The batch loop itself
//  uses run_parallel_indexed() for dynamic work-stealing.
// ---------------------------------------------------------------------------
//  ONE directory traversal shared by enumerate() and the extension-only
//  counters. Handles recursion, symlink policy and cycle detection; the
//  caller supplies the per-file policy. visit_entry(entry) returns false to
//  stop the walk early; keep_going() is polled for cancellation.
// ---------------------------------------------------------------------------
[[nodiscard]] bool
path_is_under(const fs::path& child, const fs::path& parent) noexcept
{
    const fs::path c =
        mp3packer::platform::upath::normalize_for_comparison(child);
    auto pi = parent.begin();
    for (auto ci = c.begin(); ci != c.end(); ++ci, ++pi) {
        if (pi == parent.end()) return true;
        if (*ci != *pi) return false;
    }
    return pi == parent.end();
}

template <typename VisitEntry, typename KeepGoing>
std::expected<void, BatchError>
walk_tree(const fs::path& root, bool recursive, bool follow_symlinks,
          VisitEntry&& visit_entry, KeepGoing&& keep_going) noexcept
{
    std::error_code ec;
    const auto opts = follow_symlinks
        ? fs::directory_options::follow_directory_symlink
        : fs::directory_options::none;
    try {
        if (!recursive) {
            fs::directory_iterator it{root, opts, ec};
            if (ec) return std::unexpected(BatchError::RootNotAccessible);
            for (const fs::directory_iterator end; it != end; it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                if (!keep_going()) return {};
                if (!visit_entry(*it)) return {};
            }
            return {};
        }
        std::vector<fs::path> pending;
        std::unordered_set<fs::path> visited;
        pending.push_back(root);
        bool first = true;
        while (!pending.empty()) {
            if (!keep_going()) return {};
            const fs::path dir = std::move(pending.back());
            pending.pop_back();
            if (follow_symlinks) {
                std::error_code cec;
                const fs::path canon = fs::canonical(dir, cec);
                if (cec) continue;
                if (!visited.insert(canon).second) continue;
            }
            fs::directory_iterator it{dir, opts, ec};
            if (ec) {
                if (first) return std::unexpected(BatchError::RootNotAccessible);
                ec.clear();
                continue;
            }
            first = false;
            for (const fs::directory_iterator end; it != end; it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                const auto& entry = *it;
                if (!keep_going()) return {};
                std::error_code dec;
                if (entry.is_directory(dec) && !dec) {
                    if (!follow_symlinks) {
                        std::error_code lec;
                        if (entry.is_symlink(lec) && !lec) continue;
                    }
                    pending.push_back(entry.path());
                } else if (!visit_entry(entry)) {
                    return {};
                }
            }
        }
    } catch (...) {
        return std::unexpected(BatchError::InternalError);
    }
    return {};
}

} // anonymous namespace

// ============================================================================
//  filters:: namespace
// ============================================================================

namespace filters {

FileFilter
by_extension(std::string_view ext)
{
    const std::string ext_str{ext};
    return [ext_str](const fs::path& p, u64 /*size*/) -> bool {
        return has_extension(p, ext_str);
    };
}

FileFilter
by_min_size(u64 min_bytes)
{
    return [min_bytes](const fs::path& /*p*/, u64 size) -> bool {
        return size >= min_bytes;
    };
}

FileFilter
by_max_size(u64 max_bytes)
{
    return [max_bytes](const fs::path& /*p*/, u64 size) -> bool {
        return size <= max_bytes;
    };
}

FileFilter
by_name_contains(std::string_view substr)
{
    const std::string needle{substr};
    return [needle](const fs::path& p, u64 /*size*/) -> bool {
        return mp3packer::platform::upath::to_utf8_string(
p.filename()).find(needle) != std::string::npos;
    };
}

FileFilter
combine_and(FileFilter a, FileFilter b)
{
    return [a = std::move(a), b = std::move(b)]
           (const fs::path& p, u64 size) -> bool {
        return a(p, size) && b(p, size);
    };
}

FileFilter
combine_or(FileFilter a, FileFilter b)
{
    return [a = std::move(a), b = std::move(b)]
           (const fs::path& p, u64 size) -> bool {
        return a(p, size) || b(p, size);
    };
}

FileFilter
accept_all()
{
    return [](const fs::path&, u64) -> bool { return true; };
}

FileFilter
exclude_suffix(std::string_view suffix)
{
    const std::string sfx{suffix};
    return [sfx](const fs::path& p, u64) -> bool {
        const std::string name =
            mp3packer::platform::upath::to_utf8_string(p.filename());
        return !mp3packer::platform::upath::ascii_iends_with(name, sfx);
    };
}

} // namespace filters

namespace {
/// ONE default-filter installation for the constructor and set_config().
/// On allocation failure the caller latches filter_install_failed_ and the
/// batch accepts nothing (fail-closed) instead of terminating.
[[nodiscard]] bool
install_default_filter(DirProcessorConfig& cfg) noexcept
{
    if (cfg.filter) return true;
    try {
        cfg.filter = filters::combine_and(
            filters::by_extension(kDefaultExtension),
            filters::exclude_suffix(kDefaultOutputSuffix));
        return true;
    } catch (...) {
        return false;
    }
}
} // anonymous namespace

// ============================================================================
//  DirProcessor: construction / configuration
// ============================================================================

DirProcessor::DirProcessor(DirProcessorConfig cfg) noexcept
    : cfg_(std::move(cfg))
{
    filter_install_failed_ = !install_default_filter(cfg_);
    // Resolve thread count once, at construction.
    cfg_.threads = resolve_thread_count(cfg_.threads);
}

void
DirProcessor::set_config(DirProcessorConfig cfg) noexcept
{
    filter_install_failed_ = !install_default_filter(cfg);
    cfg.threads = resolve_thread_count(cfg.threads);
    // Sizes were recorded for the previous configuration/root; keeping
    // them would let the sort pass use stale volumes.
    size_cache_.clear();
    cfg_ = std::move(cfg);
}

// ============================================================================
//  DirProcessor: validate_paths
// ============================================================================

std::expected<void, BatchError>
DirProcessor::validate_paths(const fs::path& root,
                             bool            create_dirs) const noexcept
{
    std::error_code ec;

    // ---- Root must exist --------------------------------------------------
    if (!fs::exists(root, ec)) {
        return std::unexpected(BatchError::RootNotFound);
    }
    if (ec) {
        return std::unexpected(BatchError::RootNotAccessible);
    }

    // ---- Root must be a directory ----------------------------------------
    if (!fs::is_directory(root, ec)) {
        return std::unexpected(BatchError::RootNotDirectory);
    }
    if (ec) {
        return std::unexpected(BatchError::RootNotAccessible);
    }

    // ---- Create output_dir only when explicitly requested -----------------
    //  `enumerate()` и `count_files()` не должны иметь побочных эффектов,
    //  поэтому создание каталога выполняется только когда `create_dirs`
    //  выставлен (вызывается из `process()`).
    if (create_dirs && !cfg_.output_dir.empty()) {
        if (!ensure_directory(cfg_.output_dir, cfg_.create_output_dir)) {
            return std::unexpected(BatchError::OutputDirCreationFailed);
        }
    }

    return {};
}

// ============================================================================
//  DirProcessor: accept_file
// ============================================================================

std::optional<u64>
DirProcessor::accept_file(const fs::path& path,
                          std::optional<u64> known_size) const noexcept
{
    // Fail closed when the default filter could not be installed (OOM).
    if (filter_install_failed_) return std::nullopt;

    // ---- Must be a regular file (not dir, symlink target, etc.) ----------
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return std::nullopt;
    }
    if (ec) return std::nullopt;

    // ---- Symlinks ------------------------------------------------------
    //  follow_symlinks == false means "do not follow symlinks at all":
    //  directory symlinks are not traversed by the iterator, and file
    //  symlinks are rejected here so a link pointing outside the root
    //  can never pull foreign data into the batch.
    if (!cfg_.follow_symlinks) {
        std::error_code link_ec;
        if (fs::is_symlink(path, link_ec)) return std::nullopt;
    }

    // ---- Hidden files ----------------------------------------------------
    if (!cfg_.include_hidden) {
        const std::u8string name =
            mp3packer::platform::upath::basename_utf8(path);
        if (!name.empty() && name[0] == u8'.') {
            return std::nullopt;
        }
    }

    #if MP3PACKER_PLATFORM_WINDOWS
        // Windows paths are UTF-16: an unpaired surrogate can neither be
        // converted nor displayed, so reject it here.
        if (!mp3packer::platform::upath::is_valid_utf8_path(path)) {
            return std::nullopt;
        }
    #else
        // POSIX paths are byte strings. Rejecting non-UTF-8 names here would
        // silently DROP valid files; the output name is sanitized downstream
        // (validate_for_creation -> sanitize_path) and display is escaped.
    #endif
    // ---- Size ------------------------------------------------------------
    const auto size = known_size.has_value() ? *known_size
                                             : fs::file_size(path, ec);
    if (ec) return std::nullopt;
    // Best-effort cache: allocation must not escape noexcept.
    try { size_cache_[path] = size; } catch (...) {}

    // ---- Custom filter ---------------------------------------------------
    if (cfg_.filter && !cfg_.filter(path, size)) {
        return std::nullopt;
    }

    return size;
}

// ============================================================================
//  DirProcessor: enumerate
// ============================================================================

std::expected<std::vector<fs::path>, BatchError>
DirProcessor::enumerate(const fs::path& root) const noexcept
{
    auto vrc = validate_paths(root, /*create_dirs=*/false);
    if (!vrc.has_value()) return std::unexpected(vrc.error());

    std::vector<fs::path> files;
    bool hit_max_files = false;
    bool cancelled = false;
    size_cache_.clear();

    // Never re-ingest our own output tree (mp3packer /music -o /music/opt).
    const fs::path out_norm = cfg_.output_dir.empty()
        ? fs::path{}
        : mp3packer::platform::upath::normalize_for_comparison(cfg_.output_dir);

    const auto keep_going = [&]() noexcept {
        if (should_cancel()) { cancelled = true; return false; }
        return true;
    };
    const auto visit = [&](const fs::directory_entry& entry) -> bool {
        const fs::path p = entry.path();
        if (!out_norm.empty() && path_is_under(p, out_norm)) return true;
        std::error_code sec;
        const auto sz = entry.file_size(sec);   // reuse the iterator's stat
        const std::optional<u64> known = sec
            ? std::optional<u64>{}
            : std::optional<u64>{static_cast<u64>(sz)};
        if (accept_file(p, known).has_value()) {
            files.push_back(p);
            if (cfg_.max_files != 0 && files.size() >= cfg_.max_files) {
                hit_max_files = true;
                return false;
            }
        }
        return true;
    };

    auto wrc = walk_tree(root, cfg_.recursive, cfg_.follow_symlinks,
                         visit, keep_going);
    if (cancelled)        return std::unexpected(BatchError::Cancelled);
    if (!wrc.has_value()) return std::unexpected(wrc.error());
    if (hit_max_files)    return std::unexpected(BatchError::TooManyFiles);
    if (files.empty())    return std::unexpected(BatchError::NoFilesFound);
    return files;
}

// ============================================================================
//  DirProcessor: count_files
// ============================================================================
//
//  Counts files via the shared extension-only walker. Ignores
//  cfg_.filter (see the NOTE in dir_processor.hpp).
//

std::expected<usize, BatchError>
DirProcessor::count_files(const fs::path& root) const noexcept
{
    // Delegate to the free function that shares the same
    // recursive-iterator + extension-match logic.
    return count_mp3_files(root, cfg_.recursive,
                           cfg_.include_hidden, cfg_.follow_symlinks);
}

// ============================================================================
//  DirProcessor: compute_output_path
// ============================================================================

fs::path
DirProcessor::compute_output_path(const fs::path& input,
                                  const fs::path& root) const noexcept
{
    try {
    // ---- No output_dir: append suffix to input ---------------------------
    if (cfg_.output_dir.empty()) {
        return mp3packer::platform::upath::replace_extension(
input, kDefaultOutputSuffix);
    }

    // ---- Output_dir with subdirectory preservation -----------------------
    if (cfg_.preserve_subdirs && !root.empty()) {
        const fs::path rel = safe_relative(input, root);
        // relative_safe() yields an empty path on allocation failure; use the
        // flat layout instead of joining an empty component.
        if (rel.empty()) return cfg_.output_dir / input.filename();
        // join_safe() rejects traversal / absolute components.
        if (auto joined_rel = mp3packer::platform::upath::join_safe(
                cfg_.output_dir, rel); joined_rel.has_value()) {
            return *joined_rel;
        }
        return cfg_.output_dir / input.filename();
    }

    // ---- Output_dir, flatten ---------------------------------------------
    if (auto joined_flat = mp3packer::platform::upath::join_safe(
            cfg_.output_dir, input.filename()); joined_flat.has_value()) {
        return *joined_flat;
    }
    return cfg_.output_dir / input.filename();
    } catch (...) {  // mp3packer-patch:dirproc-compute-output-path-guard
        // noexcept boundary: path concatenation allocates. An empty result
        // lets process_one() report a per-file IoError instead of terminating.
        return {};
    }
}

// ============================================================================
//  DirProcessor: should_cancel
// ============================================================================

bool
DirProcessor::should_cancel() const noexcept
{
    if (cfg_.cancel_flag
        && cfg_.cancel_flag->load(std::memory_order_relaxed))
    {
        return true;
    }
    return atomic_cancelled_.load(std::memory_order_relaxed);
}

// ============================================================================
//  DirProcessor: emit_progress
// ============================================================================

void
DirProcessor::emit_progress(const BatchProgress& info) noexcept
{
    if (!progress_cb_) return;

    // Returning false from the callback is documented as "equivalent to
    // setting cancel_flag": honour that for the in-flight optimizer and
    // for every other worker, not just at the next file boundary.
    auto request_cancel = [this]() noexcept {
        atomic_cancelled_.store(true, std::memory_order_relaxed);
        if (cfg_.cancel_flag) {
            cfg_.cancel_flag->store(true, std::memory_order_relaxed);
            external_cancel_latched_.store(true, std::memory_order_relaxed);
        }
    };

    // ONE call site: the mutex is taken only when serialization is requested.
        std::unique_lock lock{progress_mutex_, std::defer_lock};
        if (cfg_.serialize_progress) lock.lock();
        try {
            if (!progress_cb_(info)) request_cancel();
        } catch (...) {
            // A throwing callback must not terminate a noexcept boundary.
            request_cancel();
        }
}

// ============================================================================
//  DirProcessor: process_one
// ============================================================================
//
//  Process a single file end-to-end. Returns a fully populated `FileResult`.
//  Never throws.
//
//  The `root` parameter is used only for computing relative paths when
//  `preserve_subdirs` is enabled. Callers that don't need subdir preservation
//  can pass an empty root.
//

FileResult
DirProcessor::process_one(const fs::path& input,
                          const fs::path& root,
                          u32 inner_threads) noexcept
{
    FileResult result;
    try {
    result.input_path = input;

    const auto t_start = Clock::now();

    auto finish = [&](FileStatus status, std::string error = {}) {
        result.status = status;
        result.error_message = std::move(error);
        result.duration = std::chrono::duration_cast<Us>(
            Clock::now() - t_start);
        return result;
    };

    // ---- Compute output path early ---------------------------------------
    //  Needed to check `skip_existing` before reading the input file.
    result.output_path = compute_output_path(input, root);
    if (result.output_path.empty()) {
        return finish(FileStatus::IoError,
            mp3packer::core::file_io::detail::safe_string(
                "cannot compute output path (out of memory)"));
    }
    // normalize_for_storage(): platform-preferred separators.
    if (auto norm = mp3packer::platform::upath::normalize_for_storage(
            result.output_path); norm.has_value()) {
        result.output_path = *norm;
    }

    // Validate/sanitize the path against the current platform
    // (Windows reserved names, invalid UTF-8, overlong components).
    if (auto vrc = mp3packer::platform::upath::validate_for_creation(
            result.output_path);
        !vrc.has_value())
    {
        auto san = mp3packer::platform::upath::sanitize_path(
            result.output_path);
        if (san.has_value()) {
            result.output_path = *san;
        } else {
            return finish(FileStatus::IoError,
                mp3packer::core::file_io::detail::safe_format(
                                    "invalid output path", "invalid output path: {}",
                                    mp3packer::platform::upath::to_string(vrc.error())));
        }
    }

    // ---- Skip if output exists and skip_existing is set ------------------
    if (cfg_.skip_existing && !cfg_.overwrite) {
        std::error_code ec;
        if (fs::exists(result.output_path, ec) && !ec) {
            return finish(FileStatus::Skipped);
        }
    }

    // ---- Read input -------------------------------------------------------
    auto mapped = mp3packer::core::file_io::MappedFile::open(input);
    mp3packer::core::file_io::ReadResult read_rc;
    ByteView input_bytes;
    if (mapped.valid()) {
        input_bytes = mapped.view();
    } else {
        read_rc = read_file_bytes(input);
        if (!read_rc.ok) {
            return finish(FileStatus::IoError, std::move(read_rc.error));
        }
        input_bytes = ByteView{read_rc.data.data(), read_rc.data.size()};
    }
    result.input_bytes = mapped.valid() ? mapped.size() : input_bytes.size();

    // ---- Run optimizer ----------------------------------------------------
    //  The batch's own atomic_cancelled_ is polled at file
    //  boundaries via should_cancel(); external cancellation is
    //  forwarded to the per-file optimizer via cancel_flag.
    auto opt_cfg = cfg_.optimizer;
    opt_cfg.threads = inner_threads;
    // abort_immediately=false => finish the current file first.
    if (cfg_.abort_immediately) {
        opt_cfg.cancel_flag = cfg_.cancel_flag ? cfg_.cancel_flag
                                               : &atomic_cancelled_;
    } else {
        opt_cfg.cancel_flag = nullptr;
    }
    opt_cfg.parse.cancel_flag = opt_cfg.cancel_flag;

    Mp3Optimizer opt{opt_cfg};

    auto opt_rc = opt.optimize(input_bytes);
    if (!opt_rc.has_value()) {
        const auto err = opt_rc.error();
        if (err == OptimizeError::Cancelled) {
            return finish(FileStatus::Cancelled);
        }
        if (err == OptimizeError::ReservoirSolveFailed) {
            const auto& fi = opt.last_reservoir_failure();
            if (fi.valid) {
                return finish(FileStatus::OptimizeFailed,
                    mp3packer::core::file_io::detail::safe_format(
                    "reservoir solve failed",
                    "{} (frame {} @ 0x{:X}: need {} slot {} "
                    "pool {} borrow {} bits)",
                    to_string(err), fi.frame_index, fi.source_offset,
                    fi.need_bits, fi.slot_bits,
                    fi.pool_bits, fi.borrow_bits));
            }
        }
        return finish(FileStatus::OptimizeFailed,
        mp3packer::core::file_io::detail::safe_string(to_string(err)));
    }

    auto& opt_result = *opt_rc;
    result.frame_count = opt_result.stats.input_frames;
    // ---- Dry-run: report the would-be output, touch nothing ----
    if (cfg_.dry_run) {
        result.output_bytes = opt_result.output.size();
        result.bytes_saved  = static_cast<isize>(result.input_bytes)
                            - static_cast<isize>(result.output_bytes);
        result.compression_ratio = result.input_bytes > 0
            ? static_cast<f64>(result.output_bytes)
              / static_cast<f64>(result.input_bytes)
            : 1.0;
        return finish(FileStatus::Success);
    }

    // ---- Write output -----------------------------------------------------
    auto write_rc = write_file_bytes(
        result.output_path,
        ByteView{opt_result.output},
        cfg_.overwrite,
        /*sync_data=*/cfg_.delete_input_on_success);
    if (!write_rc.ok) {
        return finish(FileStatus::IoError, std::move(write_rc.error));
    }

    // ---- Delete input if requested ---------------------------------------
    if (cfg_.delete_input_on_success
        && mp3packer::core::file_io::is_input_safe_to_delete(
               input, result.output_path))
    {
        mapped.close();   // Windows: an open mapping blocks DeleteFile.
        std::error_code del_ec;
        fs::remove(input, del_ec);
        // Deletion failure is non-fatal: the output was written.
    }

    // ---- Populate final result --------------------------------------------
    result.status             = FileStatus::Success;
    result.output_bytes       = opt_result.output.size();
    result.bytes_saved        = static_cast<isize>(result.input_bytes)
                              - static_cast<isize>(result.output_bytes);
    result.compression_ratio  = result.input_bytes > 0
        ? static_cast<f64>(result.output_bytes)
              / static_cast<f64>(result.input_bytes)
        : 1.0;
    result.duration = std::chrono::duration_cast<Us>(Clock::now() - t_start);
    return result;
    } catch (...) {  // mp3packer-patch:dirproc-process-one-guard
        result.status = FileStatus::IoError;
        result.error_message =
            mp3packer::core::file_io::detail::safe_string(
                "out of memory while processing file");
        return result;
    }
}

// ============================================================================
//  DirProcessor: run_parallel_workers
// ============================================================================
//
//  The common core loop shared by `process()` and `process_files()`.
//  Splits `files` into `cfg_.threads` chunks and runs each in its own
//  thread. Failures are recorded per-file; the batch continues unless
//  cancellation is requested or the consecutive-failure limit is hit.
//
//  If `root` is non-empty, it is passed to `process_one()` for
//  `preserve_subdirs` path computation. Otherwise an empty root is used,
//  which makes `compute_output_path` fall back to filename-only (documented
//  behavior of `process_files`).
//

std::expected<BatchResult, BatchError>
DirProcessor::run_parallel_workers(std::vector<fs::path> files,
                                   const fs::path&       root) noexcept
{
    if (files.empty()) {
        return std::unexpected(BatchError::NoFilesFound);
    }

    const auto t_start = Clock::now();
    batch_start_time_  = t_start;

    // ---- Reset atomic counters -------------------------------------------
    atomic_files_succeeded_.store(0, std::memory_order_relaxed);
    atomic_files_failed_.store(0, std::memory_order_relaxed);
    atomic_files_skipped_.store(0, std::memory_order_relaxed);
atomic_files_collision_.store(0, std::memory_order_relaxed);
    atomic_bytes_saved_.store(0, std::memory_order_relaxed);
    atomic_consecutive_failures_.store(0, std::memory_order_relaxed);
    atomic_cancelled_.store(false, std::memory_order_relaxed);
    // A previous batch's progress callback may have latched the caller's
    // flag. Reset only what WE set, so this batch is not born cancelled.
    if (external_cancel_latched_.load(std::memory_order_relaxed)
        && cfg_.cancel_flag) {
        cfg_.cancel_flag->store(false, std::memory_order_relaxed);
    }
    external_cancel_latched_.store(false, std::memory_order_relaxed);

    // ---- Sort by size descending if requested ----------------------------
    //  This improves tail-latency: large files start first, so by the time
    //  we're near the end, all remaining files are small.
    //
    // One stat pass, reused by the size sort and the byte-weighted ETA.
    std::vector<u64> file_sizes;
    try { file_sizes.assign(files.size(), 0); }
    catch (...) { return std::unexpected(BatchError::InternalError); }
    u64 total_bytes = 0;
    for (usize i = 0; i < files.size(); ++i) {
        u64 sz = 0;
        const auto cached = size_cache_.find(files[i]);
        if (cached != size_cache_.end()) sz = cached->second;
        else {
            std::error_code sec;
            const auto fs_sz = fs::file_size(files[i], sec);
            sz = sec ? 0 : static_cast<u64>(fs_sz);
        }
        file_sizes[i] = sz;
        total_bytes += sz;
    }
    atomic_bytes_processed_.store(0, std::memory_order_relaxed);
    if (cfg_.sort_by_size_desc) {
        std::vector<std::pair<u64, usize>> sizes;
        try {
            sizes.reserve(files.size());
        } catch (...) {
            return std::unexpected(BatchError::InternalError);
        }

        for (usize i = 0; i < files.size(); ++i)
            sizes.emplace_back(file_sizes[i], i);

        std::sort(sizes.begin(), sizes.end(),
                  [](const auto& a, const auto& b) {
                      return a.first > b.first;
                  });

        std::vector<fs::path> sorted;
        try {
            sorted.reserve(files.size());
        } catch (...) {
            return std::unexpected(BatchError::InternalError);
        }
        std::vector<u64> sorted_sizes;
        try { sorted_sizes.reserve(files.size()); }
        catch (...) { return std::unexpected(BatchError::InternalError); }
        for (const auto& [sz, idx] : sizes) {
            sorted.push_back(std::move(files[idx]));
            sorted_sizes.push_back(sz);
        }
        files = std::move(sorted);
        file_sizes = std::move(sorted_sizes);
    }

    // ---- Prepare result storage ------------------------------------------
    const usize n = files.size();
    std::vector<FileResult> results;
    try {
        results.resize(n);
    } catch (...) {
        return std::unexpected(BatchError::InternalError);
    }

    // ---- Flatten collision guard ------------------------------------
//  compute_output_path() can map distinct inputs to the same target
//  (flatten layout, identical basenames). Without this guard the last
//  writer silently overwrites the earlier result. Pre-mark duplicates
//  as IoError; the worker loop skips them.
{
std::unordered_map<fs::path, usize> first_owner;
try {
for (usize i = 0; i < n; ++i) {
fs::path key = mp3packer::platform::upath::normalize_for_comparison(
compute_output_path(files[i], root));
const auto [it, inserted] = first_owner.emplace(std::move(key), i);
if (!inserted) {
results[i].input_path = files[i];
results[i].status = FileStatus::OutputCollision;
results[i].error_message =
mp3packer::core::file_io::detail::safe_format(
"output path collision",
"output path collision with {}",
detail::display_path(files[it->second]));
}
}
} catch (...) {
return std::unexpected(BatchError::InternalError);
}
}

    // ---- Split into per-thread ranges ------------------------------------
    const u32 thread_count = cfg_.threads != 0 ? cfg_.threads : 1;
    
    // If there are fewer files than CPU cores, file-level parallelism
    // leaves cores idle. Hand the spare capacity to the per-file
    // optimizer so large files use frame-level threading. The guard
    // restores the original setting on every exit path.
    // Inner thread budget is a LOCAL value passed to process_one();
    // cfg_ is never mutated during a run, so config() stays stable.
    u32 inner_threads = cfg_.optimizer.threads;
    if (n > 0) {
        const u32 hw = std::thread::hardware_concurrency();
        const u32 active_file_threads =
            (thread_count < static_cast<u32>(n))
                ? thread_count : static_cast<u32>(n);
        if (thread_count > 1 && hw > active_file_threads && active_file_threads > 0) {
            u32 per_file = hw / active_file_threads;
            if (per_file > 32u) per_file = 32u;
            if (per_file > inner_threads) inner_threads = per_file;
        }
    }


    // ---- Worker function --------------------------------------------------
    //  Each worker processes its range sequentially. Progress is reported
    //  after each file, with atomic counters read to build the snapshot.
    //
    // ONE progress emitter shared by the normal and collision paths.
    auto emit_for = [&](usize i) {
        BatchProgress p{};
        p.file_index = i + 1; p.file_count = n;
        p.current_file = detail::display_basename(files[i].filename(), 60);
        p.status = results[i].status;
        p.files_succeeded = atomic_files_succeeded_.load(std::memory_order_relaxed);
        p.files_failed    = atomic_files_failed_.load(std::memory_order_relaxed);
        p.files_skipped   = atomic_files_skipped_.load(std::memory_order_relaxed);
p.files_collision = atomic_files_collision_.load(std::memory_order_relaxed);
        p.bytes_saved     = static_cast<isize>(std::clamp<i64>(
            atomic_bytes_saved_.load(std::memory_order_relaxed),
            std::numeric_limits<isize>::min(),
            std::numeric_limits<isize>::max()));
        p.elapsed = std::chrono::duration_cast<Ms>(Clock::now() - batch_start_time_);
        // ONE denominator for ETA and throughput: every terminal state
        // (success / failure / skip / collision) consumes wall time.
        const usize done = p.completed();
        const auto elapsed_ms = p.elapsed.count();
        if (done > 0 && elapsed_ms > 0) {
            const u64 done_bytes =
                atomic_bytes_processed_.load(std::memory_order_relaxed);
            if (total_bytes > 0 && done_bytes > 0 && done_bytes < total_bytes) {
                const f64 per_byte =
                    static_cast<f64>(elapsed_ms) / static_cast<f64>(done_bytes);
                p.eta = Ms{static_cast<i64>(
                    per_byte * static_cast<f64>(total_bytes - done_bytes))};
            } else {
                const auto per_file = elapsed_ms / static_cast<i64>(done);
                p.eta = Ms{static_cast<i64>(n > done ? n - done : 0) * per_file};
            }
        }
        const f64 seconds = static_cast<f64>(elapsed_ms) / 1000.0;
        if (seconds > 0.0)
            p.files_per_second = static_cast<f64>(done) / seconds;
        emit_progress(p);
    };

    // Dynamic work-stealing: shared cursor + claim array makes
    // cancellation race-free and removes the static-range tail imbalance.
    // std::atomic is neither copyable nor movable: a vector of them
    // cannot be resize()d. Use a plain array via unique_ptr.
    std::unique_ptr<std::atomic<bool>[]> claimed;
    try {
        claimed = std::make_unique<std::atomic<bool>[]>(n);
    } catch (...) {
        return std::unexpected(BatchError::InternalError);
    }
    for (usize i = 0; i < n; ++i)
        claimed[i].store(false, std::memory_order_relaxed);

    std::atomic<bool> drain_done{false};
    auto drain = [&]() {
        bool expected = false;
        if (!drain_done.compare_exchange_strong(expected, true)) return;
        for (usize j = 0; j < n; ++j) {
            // Collision slots stay for the workers: counted separately, not failures.
            if (results[j].status == FileStatus::OutputCollision) continue;
            bool e = false;
            if (claimed[j].compare_exchange_strong(e, true)) {
                results[j].input_path = files[j];
                results[j].status = FileStatus::Cancelled;
            }
        }
    };
    auto note_failure = [&]() {
        const usize failures = atomic_consecutive_failures_.fetch_add(
            1, std::memory_order_relaxed) + 1;
        atomic_files_failed_.fetch_add(1, std::memory_order_relaxed);
        if (cfg_.max_consecutive_failures != 0
            && failures >= cfg_.max_consecutive_failures)
            atomic_cancelled_.store(true, std::memory_order_relaxed);
        if (!cfg_.continue_on_error)
            atomic_cancelled_.store(true, std::memory_order_relaxed);
    };

    auto worker = [&](usize i, usize) {
        bool e = false;
        if (!claimed[i].compare_exchange_strong(e, true)) return;
        if (results[i].status == FileStatus::OutputCollision) {
// Configuration error, not a processing failure: count separately,
// do not trip the consecutive-failure breaker.
atomic_files_collision_.fetch_add(1, std::memory_order_relaxed);
atomic_bytes_processed_.fetch_add(file_sizes[i], std::memory_order_relaxed);
emit_for(i);
if (should_cancel()) drain();
return;
}
        if (should_cancel()) {
            results[i].input_path = files[i];
            results[i].status = FileStatus::Cancelled;
            drain();
            return;
        }
        FileResult r = process_one(files[i], root, inner_threads);
        r.input_path = files[i];
        switch (r.status) {
        case FileStatus::Success:
            atomic_files_succeeded_.fetch_add(1, std::memory_order_relaxed);
            atomic_bytes_saved_.fetch_add(r.bytes_saved, std::memory_order_relaxed);
            atomic_consecutive_failures_.store(0, std::memory_order_relaxed);
            break;
        case FileStatus::Skipped:
            atomic_files_skipped_.fetch_add(1, std::memory_order_relaxed);
            // A skip is not an error: it breaks the failure streak.
            atomic_consecutive_failures_.store(0, std::memory_order_relaxed);
            break;
        case FileStatus::OptimizeFailed:
        case FileStatus::IoError:
            note_failure();
            break;
        default:
            break;
        }
        results[i] = std::move(r);
        atomic_bytes_processed_.fetch_add(file_sizes[i], std::memory_order_relaxed);
        emit_for(i);
        if (should_cancel()) drain();
    };

    const bool ok = mp3packer::core::run_parallel_indexed(n, thread_count, worker);
    if (!ok) {
        return std::unexpected(BatchError::InternalError);
    }

    // ---- Assemble result --------------------------------------------------
    BatchResult batch;
    const auto t_end = Clock::now();

    batch.files_total    = n;
    batch.was_cancelled  = atomic_cancelled_.load(std::memory_order_relaxed)
        || (cfg_.cancel_flag
            && cfg_.cancel_flag->load(std::memory_order_relaxed));

    // Move per-file results.
    try {
        batch.files = std::move(results);
    } catch (...) {
        return std::unexpected(BatchError::InternalError);
    }

    // ---- Aggregate counters ----------------------------------------------
    batch.files_succeeded =
        atomic_files_succeeded_.load(std::memory_order_relaxed);
    batch.files_failed =
        atomic_files_failed_.load(std::memory_order_relaxed);
    batch.files_skipped =
atomic_files_skipped_.load(std::memory_order_relaxed);
batch.files_collision =
atomic_files_collision_.load(std::memory_order_relaxed);

    // ---- Aggregate bytes / timings ---------------------------------------
    // Savings are aggregated over *successful* files only: failed,
    // skipped, and cancelled files have input_bytes > 0 and
    // output_bytes == 0, and treating their input as "saved" would
    // inflate total_bytes_saved. total_input_bytes / total_output_bytes
    // still cover every file so that batch reports stay honest about
    // raw throughput.
    Us min_dur = Us::max();
    Us max_dur = Us::min();

    i64 successful_bytes_saved = 0;
    u64 successful_input_bytes = 0;
    u64 successful_output_bytes = 0;

    for (const auto& fr : batch.files) {
        batch.total_input_bytes  += fr.input_bytes;
        batch.total_output_bytes += fr.output_bytes;

        if (fr.succeeded()) {
            successful_bytes_saved  += fr.bytes_saved;
            successful_input_bytes  += fr.input_bytes;
            successful_output_bytes += fr.output_bytes;
            if (fr.duration < min_dur) min_dur = fr.duration;
            if (fr.duration > max_dur) max_dur = fr.duration;
        }
    }

    if (min_dur == Us::max()) min_dur = Us{0};
    if (max_dur == Us::min()) max_dur = Us{0};
    batch.min_file_duration = min_dur;
    batch.max_file_duration = max_dur;

    batch.total_bytes_saved = static_cast<isize>(std::clamp<i64>(
            successful_bytes_saved,
            std::numeric_limits<isize>::min(),
            std::numeric_limits<isize>::max()));

    // Compression ratio and percent saved are computed against the
    // same population as total_bytes_saved: successful files only.
    batch.total_compression_ratio = successful_input_bytes > 0
        ? static_cast<f64>(successful_output_bytes)
              / static_cast<f64>(successful_input_bytes)
        : 1.0;
    batch.total_percent_saved = successful_input_bytes > 0
        ? 100.0 * static_cast<f64>(successful_bytes_saved)
              / static_cast<f64>(successful_input_bytes)
        : 0.0;

    // ---- Overall duration / throughput -----------------------------------
    batch.total_duration =
        std::chrono::duration_cast<Us>(t_end - t_start);

    const f64 seconds = static_cast<f64>(batch.total_duration.count())
                      / 1'000'000.0;
    if (seconds > 0.0) {
        batch.files_per_second =
            static_cast<f64>(batch.files_succeeded) / seconds;
        const f64 mb = static_cast<f64>(batch.total_input_bytes)
                     / (1024.0 * 1024.0);
        batch.mb_per_second = mb / seconds;
    }

    // ---- Propagate cancellation as a fatal error -------------------------
    if (batch.was_cancelled) {
        batch.fatal_error = BatchError::Cancelled;
    }

    return batch;
}

// ============================================================================
//  DirProcessor: process_files
// ============================================================================
//
//  Public entry point for an explicit file list. Uses an empty root for
//  `preserve_subdirs` computation (documented behavior: caller is responsible
//  for a flat layout or for using `process()` on a root directory).
//

std::expected<BatchResult, BatchError>
DirProcessor::process_files(std::vector<fs::path> files) noexcept
{
    for (const auto& p : files) (void)accept_file(p);   // fill size_cache_
    return run_parallel_workers(std::move(files), fs::path{});
}

// ============================================================================
//  DirProcessor: process
// ============================================================================
//
//  Full pipeline: validate → enumerate → sort → parallel process.
//

std::expected<BatchResult, BatchError>
DirProcessor::process_enumerated(const fs::path& root,
                                 std::vector<fs::path> files) noexcept
{
    auto vrc = validate_paths(root, /*create_dirs=*/true);
    if (!vrc.has_value()) return std::unexpected(vrc.error());
    return run_parallel_workers(std::move(files), root);
}

u64
DirProcessor::enumerated_total_bytes() const noexcept
{
    u64 total = 0;
    for (const auto& kv : size_cache_) total += kv.second;
    return total;
}

std::expected<BatchResult, BatchError>
DirProcessor::process(const fs::path& root) noexcept
{
    // ---- Eager validation + создание output_dir ---------------------------
    //  `enumerate()` is read-only, поэтому `process()` создаёт
    //  каталог явным вызовом.
    auto vrc = validate_paths(root, /*create_dirs=*/true);
    if (!vrc.has_value()) {
        return std::unexpected(vrc.error());
    }

    // ---- Enumerate --------------------------------------------------------
    auto enum_rc = enumerate(root);
    if (!enum_rc.has_value()) {
        return std::unexpected(enum_rc.error());
    }

    auto files = std::move(*enum_rc);

    // ---- Run parallel workers with the actual root -----------------------
    return run_parallel_workers(std::move(files), root);
}

// ============================================================================
//  Free functions
// ============================================================================


// ---------------------------------------------------------------------------
//  Shared directory walker
// ---------------------------------------------------------------------------
//  Single directory walker shared by count_mp3_files() and
//  total_mp3_bytes(). Extension match + regular-file check + size
//  lookup live here exactly once.
template <typename Fn>
std::expected<void, BatchError>
for_each_mp3_file(const fs::path& root, bool recursive,
                  bool include_hidden, bool follow_symlinks,
                  Fn&& fn) noexcept
{
    try {
    std::error_code ec;
    if (!fs::exists(root, ec)) return std::unexpected(BatchError::RootNotFound);
    if (ec) return std::unexpected(BatchError::RootNotAccessible);
    if (!fs::is_directory(root, ec)) return std::unexpected(BatchError::RootNotDirectory);
    if (ec) return std::unexpected(BatchError::RootNotAccessible);

    const auto visit = [&](const fs::directory_entry& entry) -> bool {
        const fs::path p = entry.path();
        std::error_code fec;
        if (!fs::is_regular_file(p, fec) || fec) return true;
        if (!follow_symlinks) {
            std::error_code lec;
            if (fs::is_symlink(p, lec) && !lec) return true;
        }
        if (!include_hidden) {
            const std::u8string name =
                mp3packer::platform::upath::basename_utf8(p);
            if (!name.empty() && name[0] == u8'.') return true;
        }
        if (!has_extension(p, kDefaultExtension)) return true;
        const auto sz = entry.file_size(fec);
        if (fec) return true;
        fn(p, static_cast<u64>(sz));
        return true;
    };
    // Same traversal as enumerate(): symlink policy and cycle detection
    // can no longer diverge between the counters and the file list.
    return walk_tree(root, recursive, follow_symlinks, visit,
                     []() noexcept { return true; });
    } catch (...) {  // mp3packer-patch:dirproc-foreach-mp3-guard
        return std::unexpected(BatchError::InternalError);
    }
}

std::expected<usize, BatchError>
count_mp3_files(const fs::path& root, bool recursive,
                bool include_hidden, bool follow_symlinks) noexcept
{
    usize count = 0;
    auto rc = for_each_mp3_file(root, recursive, include_hidden,
                                follow_symlinks,
                                [&](const fs::path&, u64) { ++count; });
    if (!rc.has_value()) return std::unexpected(rc.error());
    return count;
}

std::expected<u64, BatchError>
total_mp3_bytes(const fs::path& root, bool recursive,
                bool include_hidden, bool follow_symlinks) noexcept
{
    u64 total = 0;
    auto rc = for_each_mp3_file(root, recursive, include_hidden,
                                follow_symlinks,
                                [&](const fs::path&, u64 sz) { total += sz; });
    if (!rc.has_value()) return std::unexpected(rc.error());
    return total;
}

// ============================================================================
//  detail:: formatting helpers
// ============================================================================

namespace detail {
namespace {
/// ONE u8->string conversion for every terminal-safe display helper.
[[nodiscard]] std::string u8_to_string(std::u8string_view s)
{
    return std::string{reinterpret_cast<const char*>(s.data()), s.size()};
}
} // anonymous namespace
std::string
display_path(const fs::path& p)
{
    return u8_to_string(mp3packer::platform::upath::escape_for_display(p));
}
std::string
display_basename(const fs::path& p, std::size_t max_bytes)
{
    const auto short_name =
        mp3packer::platform::upath::abbreviate_for_display(p, max_bytes);
    return u8_to_string(mp3packer::platform::upath::escape_for_display(
        mp3packer::platform::upath::from_utf8(short_name)));
}
namespace {
inline constexpr std::array<const char*, 5> kByteUnits = {
    "B", "KiB", "MiB", "GiB", "TiB"
};

struct NormalizedBytes {
    f64   value;
    usize unit_idx;
};

[[nodiscard]] inline NormalizedBytes
normalize_bytes(u64 v) noexcept
{
    f64 value = static_cast<f64>(v);
    usize idx = 0;
    while (value >= 1024.0 && idx + 1 < kByteUnits.size()) {
        value /= 1024.0;
        ++idx;
    }
    return {value, idx};
}

} // anonymous namespace

std::string
format_bytes_human(u64 bytes)
{
    const auto n = normalize_bytes(bytes);
    return std::format("{:.2f} {}", n.value, kByteUnits[n.unit_idx]);
}

std::string
format_bytes_delta(isize bytes)
{
    const bool negative = bytes < 0;
    const u64 abs_bytes = negative
        ? (~static_cast<u64>(bytes) + 1ull)   // two's complement negate
        :  static_cast<u64>(bytes);

    const auto n = normalize_bytes(abs_bytes);
    return std::format("{}{:.2f} {}",
        negative ? "-" : "+",
        n.value,
        kByteUnits[n.unit_idx]);
}

std::string
format_duration(std::chrono::milliseconds d)
{
    const auto ms = d.count();

    if (ms < 1000) {
        return std::format("{}ms", ms);
    }
    if (ms < 60'000) {
        return std::format("{:.1f}s",
            static_cast<double>(ms) / 1000.0);
    }

    const auto total_sec = ms / 1000;
    const auto minutes = total_sec / 60;
    const auto seconds = total_sec % 60;
    return std::format("{}m{}s", minutes, seconds);
}

} // namespace detail

} // namespace mp3packer::cli