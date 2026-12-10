// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// aften_undef.h — снятие function-like макросов libaften.
//
// pcm/pcm.h транзитивно включает common.h, который определяет
// MAX/MIN/CLIP/ABS. Они конфликтуют со std::min/std::max и с именами
// из C++-заголовков. Подключайте этот файл ПОСЛЕ всех C-заголовков
// libaften и ДО первого использования стандартной библиотеки —
// либо подключите стандартные заголовки ДО libaften (так сделано
// в encode.cpp и selftest.cpp): результат одинаков.
//

// ---------------------------------------------------------------------------
#ifndef AC3SYNCER_AFTEN_UNDEF_H
#define AC3SYNCER_AFTEN_UNDEF_H

#ifdef MAX
#  undef MAX
#endif
#ifdef MIN
#  undef MIN
#endif
#ifdef CLIP
#  undef CLIP
#endif
#ifdef ABS
#  undef ABS
#endif

#endif /* AC3SYNCER_AFTEN_UNDEF_H */