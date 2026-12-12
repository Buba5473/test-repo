// Flake++ — signal.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/signal.hpp"

#include <atomic>
#include <csignal>

namespace flakepp::signal {

namespace {
std::atomic<bool> g_cancelled{false};
std::atomic<bool> g_installed{false};

extern "C" void handler(int) {
    g_cancelled.store(true, std::memory_order_release);
}
} // namespace

void install() {
    if (g_installed.exchange(true)) return;
    std::signal(SIGINT, handler);
#ifdef SIGTERM
    std::signal(SIGTERM, handler);
#endif
}

void reset() noexcept {
    g_cancelled.store(false, std::memory_order_release);
}

void cancel() noexcept {
    g_cancelled.store(true, std::memory_order_release);
}

bool is_cancelled() noexcept {
    return g_cancelled.load(std::memory_order_acquire);
}

void check_cancelled() {
    if (is_cancelled()) throw CancelledError{};
}

} // namespace flakepp::signal