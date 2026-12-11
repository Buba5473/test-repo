// ============================================================================
//  mp3packercpp — Contiguous range splitting for worker pools
//  ---------------------------------------------------------------------------
//  Делит `n` элементов на `k` непрерывных диапазонов, отличающихся по
//  размеру не более чем на 1. Используется и в `DirProcessor` (пакетная
//  обработка директорий), и в `Mp3Optimizer` (параллельная Huffman-
//  рекомпрессия). Раньше обе реализации содержали идентичный код.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_RANGE_SPLIT_HPP
#define MP3PACKER_CORE_RANGE_SPLIT_HPP

#include <cstddef>
#include <thread>
#include <vector>

#include "core/types.hpp"

namespace mp3packer::core {

/// Один непрерывный диапазон [begin, end).
struct Range {
    usize begin{0};
    usize end{0};

    [[nodiscard]] constexpr usize size() const noexcept {
        return end - begin;
    }
    [[nodiscard]] constexpr bool empty() const noexcept {
        return begin >= end;
    }
};

/// Разбивает `n` элементов на `k` непрерывных диапазонов.
///
/// Гарантии:
///   * Сумма `end - begin` по всем диапазонам == n.
///   * Диапазоны идут в порядке возрастания begin.
///   * Размеры отличаются не более чем на 1.
///   * Если n == 0 или k == 0 — возвращает пустой вектор.
///
/// Исключения: ловит std::bad_alloc и возвращает пустой вектор
/// (функция используется в noexcept-контексте).
[[nodiscard]] inline std::vector<Range>
split_ranges(usize n, usize k) noexcept
{
    std::vector<Range> out;
    if (k == 0 || n == 0) return out;

    try {
        out.reserve(k);
    } catch (...) {
        return {};
    }

    const usize base = n / k;
    const usize rem  = n % k;
    usize cursor = 0;

    for (usize i = 0; i < k; ++i) {
        const usize sz = base + (i < rem ? 1u : 0u);
        out.push_back({cursor, cursor + sz});
        cursor += sz;
    }
    return out;
}

/// Resolve a requested thread count. 0 = auto (hardware_concurrency,
/// capped at `max_auto`). Explicit requests are clamped to
/// `max_explicit` so a runaway cfg_.threads cannot spawn tens of
/// thousands of OS threads.
[[nodiscard]] inline u32
resolve_thread_count(u32 requested,
                     u32 max_auto = 8u,
                     u32 max_explicit = 256u) noexcept
{
    if (requested != 0) {
        return requested > max_explicit ? max_explicit : requested;
    }
    const u32 hw = std::thread::hardware_concurrency();
    if (hw == 0) return 1;
    return hw > max_auto ? max_auto : hw;
}

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_RANGE_SPLIT_HPP