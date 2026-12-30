// ============================================================================
//  mp3packercpp — reusable worker pool for short parallel sections
//  ---------------------------------------------------------------------------
//  parallel.hpp spawned N-1 threads on EVERY call. That is amortised for a
//  single big pass, but chunked streaming calls run_parallel_ranges() once
//  per chunk (hundreds of times per file), paying thread creation each time.
//
//  Design
//  ------
//    * One pool per CALLING thread (thread_local), created lazily and reused.
//    * The calling thread participates in the work, so a pool of N-1 workers
//      plus the caller gives exactly N participants — same parallelism as
//      the spawn-per-call path.
//    * Nesting guard: a pool worker never acquires a pool of its own. The
//      batch driver runs files on pool workers and each file's optimizer
//      calls run_parallel_ranges(); without the guard that would either
//      deadlock or multiply threads.
//    * Exceptions inside the work function are caught and turned into
//      `false`, preserving run_parallel_ranges()'s contract.
//    * Kill switch: MP3PACKER_NO_THREAD_POOL=1 restores spawn-per-call.
//
//  License: MIT
// ============================================================================
#ifndef MP3PACKER_CORE_THREAD_POOL_HPP
#define MP3PACKER_CORE_THREAD_POOL_HPP

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace mp3packer::core::detail {

/// True on threads that belong to a WorkerPool. Read by acquire_pool() to
/// refuse nesting (see the header comment).
inline thread_local bool t_pool_worker = false;

class WorkerPool {
public:
    explicit WorkerPool(unsigned workers) {
        threads_.reserve(workers);
        try {
            for (unsigned i = 0; i < workers; ++i) {
                threads_.emplace_back([this] { loop(); });
            }
        } catch (...) {
            // Partial construction: ~WorkerPool() will NOT run, so the
            // threads already started must be stopped and joined here.
            // Destroying a joinable std::thread calls std::terminate().
            {
                std::lock_guard<std::mutex> lk(m_);
                stop_ = true;
                ++gen_;
            }
            cv_work_.notify_all();
            for (auto& t : threads_) if (t.joinable()) t.join();
            throw;
        }
    }
    WorkerPool(const WorkerPool&)            = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    ~WorkerPool() {
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = true;
            ++gen_;
        }
        cv_work_.notify_all();
        for (auto& t : threads_) if (t.joinable()) t.join();
    }

    /// Execute fn(i) for i in [0, n). The calling thread helps. Returns
    /// false if any invocation threw. `fn` is taken BY VALUE so the caller
    /// may pass a temporary lambda; it outlives every worker's use of it.
    template <class F>
    bool run(std::size_t n, F fn) noexcept {
        if (n == 0) return true;
        std::atomic<bool>        failed{false};
        std::atomic<std::size_t> cursor{0};
        std::atomic<std::size_t> left{n};
        Ctx<F> ctx{&fn, &failed};
        Job    job{&trampoline<F>, &ctx, n, &cursor, &left};
        {
            std::lock_guard<std::mutex> lk(m_);
            job_ = job;
            ++gen_;
        }
        cv_work_.notify_all();
        drain(job);
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_done_.wait(lk, [&job, this] {
                return job.left->load(std::memory_order_acquire) == 0
                    && active_ == 0;
            });
        }
        return !failed.load(std::memory_order_relaxed);
    }

private:
    template <class F>
    struct Ctx { F* fn; std::atomic<bool>* failed; };

    struct Job {
        void (*call)(void*, std::size_t) noexcept = nullptr;
        void*                     ctx    = nullptr;
        std::size_t               n      = 0;
        std::atomic<std::size_t>* cursor = nullptr;
        std::atomic<std::size_t>* left   = nullptr;
    };

    template <class F>
    static void trampoline(void* p, std::size_t i) noexcept {
        auto& c = *static_cast<Ctx<F>*>(p);
        try { (*c.fn)(i); }
        catch (...) { c.failed->store(true, std::memory_order_relaxed); }
    }

    /// Take work until the cursor is exhausted. The job's atomics live on
    /// the CALLER'S STACK: run() waits for left==0 AND active_==0, so no
    /// worker can dereference them after run() returns.
    static void drain(Job j) noexcept {
        for (;;) {
            const std::size_t i =
                j.cursor->fetch_add(1, std::memory_order_relaxed);
            if (i >= j.n) return;
            j.call(j.ctx, i);
            if (j.left->fetch_sub(1, std::memory_order_acq_rel) == 1) return;
        }
    }

    void loop() noexcept {
        t_pool_worker = true;
        std::size_t seen = 0;
        for (;;) {
            Job j;
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_work_.wait(lk, [&] { return stop_ || gen_ != seen; });
                if (stop_) return;
                seen = gen_;
                j    = job_;
                ++active_;
            }
            drain(j);
            {
                std::lock_guard<std::mutex> lk(m_);
                --active_;
                cv_done_.notify_all();
            }
        }
    }

    std::mutex              m_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    std::vector<std::thread> threads_;
    Job                     job_{};
    std::size_t             gen_  = 0;
    std::size_t             active_ = 0;   // workers draining a job
    bool                    stop_ = false;
};

/// Lazily create / resize the calling thread's pool. Returns nullptr when
/// pooling is unavailable, disabled, or we are inside a pool worker; the
/// caller then falls back to the spawn-per-call path.
[[nodiscard]] inline WorkerPool* acquire_pool(unsigned workers) noexcept {
    if (workers == 0 || t_pool_worker) return nullptr;
    static const bool disabled =
        std::getenv("MP3PACKER_NO_THREAD_POOL") != nullptr;
    if (disabled) return nullptr;
    try {
        thread_local std::unique_ptr<WorkerPool> pool;
        thread_local unsigned pool_n = 0;
        if (!pool || pool_n != workers) {
            pool   = std::make_unique<WorkerPool>(workers);
            pool_n = workers;
        }
        return pool.get();
    } catch (...) {
        return nullptr;   // OOM / thread creation failure: degrade, do not throw
    }
}

} // namespace mp3packer::core::detail
#endif // MP3PACKER_CORE_THREAD_POOL_HPP