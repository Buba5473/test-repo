// Flake++ — allocator.cpp
// Инициализация и интроспекция глобального аллокатора.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Если проект собран с -DFLAKEPP_USE_MIMALLOC=ON и mimalloc доступен,
// этот файл связывает Flake++ с mimalloc-override. Иначе — no-op.

#include "flakepp/core.hpp"

#if defined(FLAKEPP_USE_MIMALLOC)
#  include <mimalloc.h>
#endif

namespace flakepp {

void init_allocator() noexcept {
#if defined(FLAKEPP_USE_MIMALLOC)
    // mi_version() — крошечная inline-функция, но её вызов заставляет
    // линкер сохранить mimalloc-override. На Windows с /OPT:REF без
    // такого «касания» override может быть выброшен как неиспользуемый.
    (void)mi_version();
#endif
}

const char* allocator_name() noexcept {
#if defined(FLAKEPP_USE_MIMALLOC)
    return "mimalloc";
#else
    return "system";
#endif
}

int allocator_version() noexcept {
#if defined(FLAKEPP_USE_MIMALLOC)
    // MI_MALLOC_VERSION = major*100 + minor*10 + patch.
    return mi_version();
#else
    return 0;
#endif
}

} // namespace flakepp