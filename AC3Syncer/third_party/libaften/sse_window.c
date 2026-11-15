/**
 * Aften: A/52 audio encoder
 *
 * Real SSE implementation of apply_a52_window(): element-wise multiply
 * of 512 floats by the KBD window table. Straightforward _mm_mul_ps
 * over 4 floats per iteration; aligns naturally with the ALIGN16
 * a52_window[] array defined in window.c.
 */
#include "common.h"

#if defined(HAVE_SSE) && !defined(CONFIG_DOUBLE)

#include "a52.h"
#include "window.h"
#include <xmmintrin.h>

void
sse_apply_a52_window(FLOAT *samples)
{
    int i;
    for (i = 0; i < 512; i += 4) {
        __m128 s = _mm_loadu_ps(samples + i);
        __m128 w = _mm_loadu_ps(a52_window + i);
        _mm_storeu_ps(samples + i, _mm_mul_ps(s, w));
    }
}

#endif /* HAVE_SSE && !CONFIG_DOUBLE */
