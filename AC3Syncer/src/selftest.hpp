// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// selftest.hpp — встроенный регрессионный набор (--selftest).
//
// Покрывает формат-agnostic ремап каналов, seek/position API PCM-ридера,
// полосовые фильтры, VBR-окадрирование и многопоточный конвейер со сливом.
// ---------------------------------------------------------------------------
#pragma once

#include <string_view>

namespace ac3syncer {

// Прогоняет все проверки. Печатает по строке на проверку в stderr при
// verbose == true или при провале. Возвращает true, если прошли все.
[[nodiscard]] bool run_selftest(bool verbose = false, std::string_view filter = {});

}  // namespace ac3syncer