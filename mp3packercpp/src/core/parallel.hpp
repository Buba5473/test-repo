// ============================================================================
//  mp3packercpp — Generic contiguous-range parallel loop
//  ---------------------------------------------------------------------------
//  Extracted from two identical copies in:
//    * optimizer.cpp::run_huffman_recompression
//    * dir_processor.cpp::run_parallel_workers
//
//  Both had ~40 lines of: split_ranges → spawn N-1 threads → run range 0
//  on the current thread → join → propagate exceptions. This header keeps
//  one implementation.
//
//  Semantics:
//    * work(range, worker_idx) is called once per split range.
//    * Range 0 runs on the calling thread (avoids spawning-then-waiting).
//    * All spawned threads are joined before returning.
//    * If any worker throws, the function returns false. Any surviving
//      threads still complete their work (no early termination).
//    * No allocation is performed if `threads <= 1` or `n == 0`.
//    * Thread-safety: `work` may be called concurrently from different
//      threads. The caller is responsible for any internal synchronisation.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_PARALLEL_HPP
#define MP3PACKER_CORE_PARALLEL_HPP

#include <atomic>
#include <thread>
#include <utility>
#include <vector>

#include "core/range_split.hpp"
#include "core/thread_pool.hpp"
#include "core/types.hpp"

namespace mp3packer::core {
namespace detail {
/// Reserve capacity for `n` workers. Returns false on OOM so the caller
/// can degrade instead of letting an exception cross a noexcept boundary.
[[nodiscard]] inline bool
reserve_workers(std::vector<std::thread>& workers, std::size_t n) noexcept
{
    try { workers.reserve(n); } catch (...) { return false; }
    return true;
}
/// Join every joinable worker. Shared by both parallel loops.
inline void join_all(std::vector<std::thread>& workers) noexcept
{
    for (auto& t : workers) if (t.joinable()) t.join();
}
} // namespace detail
template <typename WorkFn>
bool run_parallel_ranges(usize n, u32 threads, WorkFn&& work) noexcept
{
    if (n == 0) return true;
    if (threads == 0) threads = 1;
    // Never spawn more workers than there are items: empty ranges only
    // cost thread creation and join overhead.
    if (static_cast<usize>(threads) > n) threads = static_cast<u32>(n);

    // Reusable per-thread pool: amortises worker creation across the many
    // short parallel sections (one per chunk / per file). Falls back to the
    // spawn-per-call path below when pooling is unavailable, disabled, or
    // when we are already inside a pool worker (nesting guard).
    if (threads > 1) {
        if (auto* pool = detail::acquire_pool(threads - 1)) {
            auto pooled = split_ranges(n, threads);
            if (!pooled.empty()) {
                return pool->run(pooled.size(),
                                 [&](std::size_t i) { work(pooled[i], i); });
            }
        }
    }

    auto ranges = split_ranges(n, threads);
    if (ranges.empty()) {
        // noexcept: guard the allocation (split_ranges returns {} on OOM).
        try { ranges.push_back(Range{0, n}); }
        catch (...) { return false; }
    }

    if (ranges.size() == 1) {
        try { work(ranges[0], usize{0}); return true; }
        catch (...) { return false; }
    }

    std::atomic<bool> failed{false};
    std::vector<std::thread> workers;

    if (!detail::reserve_workers(workers, ranges.size() - 1)) return false;

    for (usize i = 1; i < ranges.size(); ++i) {
        try {
            workers.emplace_back([&, i]() {
                try { work(ranges[i], i); }
                catch (...) { failed.store(true, std::memory_order_relaxed); }
            });
        } catch (...) {
            // Cannot spawn further threads: run the rest on this thread
            // (degrade gracefully rather than abort mid-flight).
            for (usize j = i; j < ranges.size(); ++j) {
                try { work(ranges[j], j); }
                catch (...) { failed.store(true, std::memory_order_relaxed); }
            }
            detail::join_all(workers);
            return !failed.load();
        }
    }

    try { work(ranges[0], usize{0}); }
    catch (...) { failed.store(true, std::memory_order_relaxed); }

    detail::join_all(workers);
    return !failed.load();
}

// Dynamic work-stealing: shared atomic cursor. work(i, worker_idx)
// is invoked concurrently; completion order is not guaranteed.
template <typename WorkFn>
bool run_parallel_indexed(usize n, u32 threads, WorkFn&& work) noexcept
{
    if (n == 0) return true;
    if (threads == 0) threads = 1;
    if (static_cast<usize>(threads) > n) threads = static_cast<u32>(n);
    std::atomic<usize> cursor{0};
    std::atomic<bool> failed{false};
    auto runner = [&](usize widx) {
        for (;;) {
            // Stop handing out work once any worker failed: the caller
            // already has an error, the remaining items are pure waste.
            if (failed.load(std::memory_order_relaxed)) return;
            const usize i = cursor.fetch_add(1, std::memory_order_relaxed);
            if (i >= n) return;
            try { work(i, widx); }
            catch (...) { failed.store(true, std::memory_order_relaxed); }
        }
    };
    if (threads == 1) { runner(0); return !failed.load(); }
    std::vector<std::thread> workers;
    if (!detail::reserve_workers(workers, threads - 1)) return false;
    for (u32 w = 1; w < threads; ++w) {
        try { workers.emplace_back([&runner, w]() { runner(w); }); }
        catch (...) { break; }
    }
    runner(0);
    detail::join_all(workers);
    return !failed.load();
}

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_PARALLEL_HPP