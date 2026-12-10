// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// pcm_format.hpp — единая таблица имён сырых PCM-форматов.
//
// Единственный источник истины для CLI (валидация --raw-format) и encode.cpp
// (преобразование в PcmSampleFormat / PcmByteOrder). Числовые коды совпадают
// с enum PcmSampleFormat; encode.cpp сверяет это static_assert'ами.
// Заголовок намеренно не тянет C-заголовки libaften, чтобы cli.cpp оставался
// свободным от макросов common.h.
// ---------------------------------------------------------------------------
#pragma once

#include <cstddef>
#include <string_view>

namespace ac3syncer {

struct RawFormatEntry {
    std::string_view name;
    int              format;      // PcmSampleFormat
    bool             big_endian;
};

inline constexpr RawFormatEntry kRawFormats[] = {
    { "u8",    0, false },
    { "s16le", 1, false }, { "s16be", 1, true },
    { "s20le", 2, false }, { "s20be", 2, true },
    { "s24le", 3, false }, { "s24be", 3, true },
    { "s32le", 4, false }, { "s32be", 4, true },
    { "f32le", 5, false }, { "f32be", 5, true },
    { "f64le", 6, false }, { "f64be", 6, true },
};

inline constexpr std::string_view kDefaultRawFormat = "s16le";

[[nodiscard]] constexpr const RawFormatEntry*
find_raw_format(std::string_view name) noexcept
{
    for (const auto& e : kRawFormats)
        if (e.name == name)
            return &e;
    return nullptr;
}

}  // namespace ac3syncer