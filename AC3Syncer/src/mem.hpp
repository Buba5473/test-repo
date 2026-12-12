// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// mem.hpp — выравненный malloc (64 байта, cache line).
//
// Задействован:
//   * silence.cpp   — нулевые сэмплы для libaften (SIMD-пути MDCT);
//   * converter.cpp — буферы фрейма и probe-заголовка.
// Реализация портативна между MSVC, MinGW и POSIX.
//
// aligned_malloc() / aligned_free() / AlignedArray<T> — публичный
// API модуля. Пригоден для любых SIMD-буферов (MDCT, window, FFT)
// при подключении дополнительных кодеков. Контракты:
//   * aligned_malloc(0) может вернуть nullptr или уникальный указатель;
//   * aligned_free(nullptr) безопасен;
//   * AlignedArray<T>(0) — валидный пустой массив (ok() == true);
//   * AlignedArray<T>(N) при ошибке аллокации — ok() == false;
//   * resize() при ошибке оставляет объект в прежнем состоянии.
// ---------------------------------------------------------------------------

#pragma once

#include <cstddef>
#include <cstdint>
#include <cassert>
#include <cstdlib>
#include <type_traits>

#if defined(_MSC_VER) || defined(__MINGW32__)
#  include <malloc.h>
#endif

namespace ac3syncer {

// 64-byte (cache-line) alignment: every in-tree SIMD kernel uses
// unaligned loads (loadu/storeu), so 16 was sufficient; 64 also
// covers future AVX-512 buffers and avoids false sharing.
inline constexpr std::size_t kAlignedMallocAlignment = 64;
// aligned_malloc() accepts any power-of-two alignment. Every in-tree
// caller uses the 64-byte default (cache line; all SIMD kernels use
// unaligned loads). Other power-of-two alignments are supported and
// exercised by --selftest.

static_assert(
    kAlignedMallocAlignment != 0
        && (kAlignedMallocAlignment
            & (kAlignedMallocAlignment - 1)) == 0,
    "kAlignedMallocAlignment must be a non-zero power of two");

[[nodiscard]] inline void*
aligned_malloc(std::size_t size,
               std::size_t alignment = kAlignedMallocAlignment) noexcept
{
    assert(alignment != 0 && (alignment & (alignment - 1)) == 0
           && "alignment must be a non-zero power of two");
#if defined(_MSC_VER)
    return _aligned_malloc(size, alignment);
#elif defined(__MINGW32__)
    return __mingw_aligned_malloc(size, alignment);
#else
    // posix_memalign требует alignment, кратного sizeof(void*) и
// являющегося степенью двойки. Поднимаем маленькие значения, чтобы
// контракт «любая степень двойки» выполнялся и на POSIX.
std::size_t a = alignment;
if (a < sizeof(void*)) a = sizeof(void*);
void* p = nullptr;
if (::posix_memalign(&p, a, size) != 0)
return nullptr;
return p;
#endif
}

inline void
aligned_free(void* p) noexcept
{
#if defined(_MSC_VER)
    _aligned_free(p);
#elif defined(__MINGW32__)
    __mingw_aligned_free(p);
#else
    std::free(p);
#endif
}

// RAII-обёртка над aligned_malloc для массивов выровненных
// тривиально-уничтожимых элементов. Контракты — см. шапку модуля.
template <class T>
class AlignedArray {
    static_assert(std::is_trivially_destructible_v<T>,
        "AlignedArray<T> requires trivially destructible T: aligned_free() does not run element destructors");
public:
    AlignedArray() noexcept = default;

    explicit AlignedArray(std::size_t count) noexcept
    {
        if (count != 0)
            allocate_zeroed(count);
    }

    ~AlignedArray() noexcept { aligned_free(ptr_); }

    AlignedArray(const AlignedArray&)            = delete;
    AlignedArray& operator=(const AlignedArray&) = delete;

    AlignedArray(AlignedArray&& other) noexcept
        : ptr_(other.ptr_), size_(other.size_), ok_(other.ok_)
    {
        other.ptr_  = nullptr;
        other.size_ = 0;
        other.ok_   = true;
    }

    AlignedArray& operator=(AlignedArray&& other) noexcept
    {
        if (this != &other) {
            aligned_free(ptr_);
            ptr_  = other.ptr_;
            size_ = other.size_;
            ok_   = other.ok_;
            other.ptr_  = nullptr;
            other.size_ = 0;
            other.ok_   = true;
        }
        return *this;
    }

    [[nodiscard]] T*          data()       noexcept { return ptr_; }
    [[nodiscard]] const T*    data() const noexcept { return ptr_; }
    [[nodiscard]] std::size_t size()  const noexcept { return size_; }
    [[nodiscard]] bool        empty() const noexcept { return size_ == 0; }
    [[nodiscard]] bool        ok()    const noexcept {
        return ok_ && (size_ == 0 || ptr_ != nullptr);
    }

    [[nodiscard]] T&       operator[](std::size_t i)       noexcept { assert(ok_); assert(i < size_); return ptr_[i]; }
    [[nodiscard]] const T& operator[](std::size_t i) const noexcept { assert(ok_); assert(i < size_); return ptr_[i]; }

    [[nodiscard]] T*       begin()       noexcept { return ptr_; }
    [[nodiscard]] T*       end()         noexcept { return ptr_ ? ptr_ + size_ : nullptr; }
    [[nodiscard]] const T* begin() const noexcept { return ptr_; }
    [[nodiscard]] const T* end()   const noexcept { return ptr_ ? ptr_ + size_ : nullptr; }

    // Только расширяет буфер: new_size <= size() — успешный no-op.
// Существующие элементы сохраняются, новые обнуляются. При ошибке
// возвращает false и оставляет объект без изменений.
    [[nodiscard]] bool resize(std::size_t new_size) noexcept
    {
        if (new_size <= size_)
            return true;
        if (new_size > SIZE_MAX / sizeof(T))
return false;
T* p = static_cast<T*>(aligned_malloc(new_size * sizeof(T)));
        if (!p)
            return false;
        for (std::size_t i = 0; i < size_; ++i)
            p[i] = ptr_[i];
        for (std::size_t i = size_; i < new_size; ++i)
            p[i] = T{};
        aligned_free(ptr_);
        ptr_  = p;
        size_ = new_size;
        ok_   = true;
        return true;
    }

private:
    void allocate_zeroed(std::size_t count) noexcept
    {
        if (count > SIZE_MAX / sizeof(T)) {
ok_   = false;
size_ = 0;
return;
}
ptr_ = static_cast<T*>(aligned_malloc(count * sizeof(T)));
        if (!ptr_) {
            ok_   = false;
            size_ = 0;
            return;
        }
        ok_   = true;
        size_ = count;
        for (std::size_t i = 0; i < count; ++i)
            ptr_[i] = T{};
    }

    T*          ptr_  = nullptr;
    std::size_t size_ = 0;
    bool        ok_   = true;
};

}  // namespace ac3syncer