// Flake++ — signal.hpp
// Cooperative cancellation on SIGINT/SIGTERM. Long-running loops in
// encode / recompress / split call check_cancelled() periodically;
// on signal they abort cleanly, releasing locks and rolling back
// journals through their RAII destructors.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

namespace flakepp::signal {

class CancelledError : public FlakeError {
public:
    CancelledError() : FlakeError("operation cancelled", ErrorCode::Io) {}
};

// Install SIGINT/SIGTERM handlers. Idempotent.
void install();

void reset() noexcept;
void cancel() noexcept;
[[nodiscard]] bool is_cancelled() noexcept;

// Throws CancelledError if cancelled.
void check_cancelled();

} // namespace flakepp::signal