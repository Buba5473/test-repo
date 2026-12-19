// Flake++ — thread_pool.cpp
// Простой пул потоков с параллельным for и пробросом исключений.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"

#include <atomic>
#include <cstdio>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>

namespace flakepp {
namespace { thread_local bool t_in_worker = false; }

// ===========================================================================
// Impl
// ===========================================================================

struct ThreadPool::Impl {
    std::vector<std::thread> workers;
    std::queue<std::function<void()>> tasks;
    std::mutex mtx;
    std::condition_variable cv;
    bool stop = false;

    explicit Impl(unsigned n) {
        if (n == 0) {
            n = std::thread::hardware_concurrency();
            if (n == 0) n = 1;
        }
        workers.reserve(n);
        for (unsigned i = 0; i < n; ++i) {
            workers.emplace_back([this] { worker_loop(); });
        }
    }

    ~Impl() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            stop = true;
        }
        cv.notify_all();
        for (auto& t : workers) {
            if (t.joinable()) t.join();
        }
    }

    void worker_loop() {
t_in_worker = true;
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lk(mtx);
                cv.wait(lk, [this] { return stop || !tasks.empty(); });
                if (stop && tasks.empty()) return;
                task = std::move(tasks.front());
                tasks.pop();
            }
            try {
                task();
            } catch (const std::exception& e) {
                // parallel_for wraps every task in its own
                // exception_ptr; reaching here means a task was
                // submitted outside that contract. Log rather
                // than silently swallow — otherwise such bugs
                // disappear without a trace.
                std::fprintf(stderr,
                    "flakepp: ThreadPool worker: "
                    "uncaught exception: %s\n", e.what());
            } catch (...) {
                std::fprintf(stderr,
                    "flakepp: ThreadPool worker: "
                    "uncaught unknown exception\n");
            }
        }
    }

    void submit(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            tasks.push(std::move(task));
        }
        cv.notify_one();
    }

    [[nodiscard]] unsigned worker_count() const noexcept {
        return static_cast<unsigned>(workers.size());
    }
};

// ===========================================================================
// ThreadPool
// ===========================================================================

ThreadPool::ThreadPool(unsigned threads)
    : impl_(std::make_unique<Impl>(threads)) {}

ThreadPool::~ThreadPool() = default;

ThreadPool::ThreadPool(ThreadPool&&) noexcept = default;

ThreadPool& ThreadPool::operator=(ThreadPool&&) noexcept = default;

unsigned ThreadPool::size() const noexcept {
    return impl_ ? impl_->worker_count() : 0u;
}

void ThreadPool::parallel_for(std::size_t n,
                              const std::function<void(std::size_t)>& fn,
                              unsigned max_workers) {
    if (n == 0 || !impl_) return;
// Reentrancy guard: a pool worker calling parallel_for runs inline,
// never submits-and-waits (that would deadlock the shared pool).
if (t_in_worker) {
for (std::size_t i = 0; i < n; ++i) fn(i);
return;
}

    // Если задача всего одна или пул пуст — выполняем в вызывающем потоке.
    const unsigned workers = impl_->worker_count();
    if (workers == 0 || n == 1) {
        for (std::size_t i = 0; i < n; ++i) fn(i);
        return;
    }

    // Bound concurrency at max_workers (0 = no bound). The pool
    // itself stays sized as before; submitting fewer worker
    // functions simply means at most that many pool threads pick
    // up this batch, which is what 'cfg.threads = N' means from
    // the caller's point of view.
    const unsigned effective_workers = (max_workers == 0)
        ? workers
        : std::min(workers, max_workers);
    const std::size_t num_tasks = std::min<std::size_t>(n, effective_workers);

    // Single cache-line-aligned batch state: one allocation instead of
            // six, and no false sharing between the hot counters.
            struct alignas(64) BatchState {
                std::atomic<std::size_t> next{0};
                std::atomic<bool> stop_flag{false};
                std::atomic<std::size_t> done_count{0};
                std::exception_ptr exc;
                std::mutex exc_mtx;
                std::mutex done_mtx;
                std::condition_variable done_cv;
            };
            auto state = std::make_shared<BatchState>();
            auto wrapped = [state, n, num_tasks, &fn]() {
                for (;;) {
                    if (state->stop_flag.load(std::memory_order_relaxed)) break;
                    const std::size_t i =
                        state->next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= n) break;
                    try {
                        fn(i);
                    } catch (...) {
                        {
                            std::lock_guard<std::mutex> lk(state->exc_mtx);
                            if (!state->exc) state->exc = std::current_exception();
                        }
                        state->stop_flag.store(true, std::memory_order_relaxed);
                        break;
                    }
                }
                if (state->done_count.fetch_add(1, std::memory_order_acq_rel) + 1 ==
                    num_tasks) {
                    std::lock_guard<std::mutex> lk(state->done_mtx);
                    state->done_cv.notify_all();
                }
            };

    for (std::size_t t = 0; t < num_tasks; ++t) {
        impl_->submit(wrapped);
    }

    {
                std::unique_lock<std::mutex> lk(state->done_mtx);
                state->done_cv.wait(lk, [&] {
                    return state->done_count.load(std::memory_order_acquire) ==
                           num_tasks;
                });
            }
            if (state->exc) {
                std::rethrow_exception(state->exc);
            }
}

// ---------------------------------------------------------------------------
// Global thread pool (lazy singleton)
// ---------------------------------------------------------------------------

namespace {
std::atomic<unsigned> g_threads_override{0};
std::mutex g_pool_mtx;
std::unique_ptr<ThreadPool> g_pool;
} // namespace

ThreadPool& global_pool() {
    std::lock_guard<std::mutex> lk(g_pool_mtx);
    if (!g_pool) {
        const unsigned n = g_threads_override.load(std::memory_order_acquire);
        g_pool = std::make_unique<ThreadPool>(n);
    }
    return *g_pool;
}

// Пересоздаёт глобальный пул, если он уже был создан с другим
// числом воркеров. Вызывающий обязан гарантировать, что никакой
// другой поток не удерживает ссылку на результат global_pool() в
// момент вызова. Обычно set_global_threads() вызывается из
// однопоточного CLI до старта кодирования.
void set_global_threads(unsigned n) {
    std::lock_guard<std::mutex> lk(g_pool_mtx);
    g_threads_override.store(n, std::memory_order_release);
    if (g_pool && g_pool->size() != n) {
        g_pool.reset();
    }
}

unsigned global_threads() {
    std::lock_guard<std::mutex> lk(g_pool_mtx);
    if (g_pool) return g_pool->size();
    const unsigned ov = g_threads_override.load(std::memory_order_acquire);
    if (ov > 0) return ov;
    const unsigned hw = std::thread::hardware_concurrency();
    return hw ? hw : 1u;
}

} // namespace flakepp