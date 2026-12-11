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
#include "cli_tables.h"

namespace ac3syncer {

struct RawFormatEntry {
    std::string_view name;
    int              format;      // PcmSampleFormat
    bool             big_endian;
};

inline constexpr RawFormatEntry kRawFormats[] = {
#define AC3SYNCER_RAW_ENTRY(n, c, be) { n, c, (be) != 0 },
    AC3SYNCER_RAW_FORMAT_LIST(AC3SYNCER_RAW_ENTRY)
#undef AC3SYNCER_RAW_ENTRY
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