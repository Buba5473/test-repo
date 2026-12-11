/**
 * Aften: A/52 audio encoder — AC3Syncer fork
 * Copyright (c) 2024 AC3Syncer contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 * Full text: third_party/libaften/COPYING
 */
/**
 * Aften: A/52 audio encoder
 *
 * AVX implementation of apply_a52_window(): element-wise multiply of
 * 512 floats by the KBD window, 8 floats per iteration.
 */
#include "common.h"

#if defined(HAVE_AVX) && !defined(CONFIG_DOUBLE)

#include "a52.h"
#include "window.h"
#include <immintrin.h>

void
avx_apply_a52_window(FLOAT *samples)
{
    int i;
    for (i = 0; i < 512; i += 8) {
        __m256 s = _mm256_loadu_ps(samples + i);
        __m256 w = _mm256_loadu_ps(a52_window + i);
        _mm256_storeu_ps(samples + i, _mm256_mul_ps(s, w));
    }
}

#endif /* HAVE_AVX && !CONFIG_DOUBLE */