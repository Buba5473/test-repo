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
 * SSE3 MDCT post-rotation.
 *
 * haddps/hsubps сворачивают два произведения каждого бина одной парой
 * инструкций. Порядок арифметики совпадает с mdct_post_reference(),
 * поэтому при отключённой FP-контракции результат бит-в-бит идентичен;
 * кернел устанавливается только после mdct_post_matches_reference().
 */
#include "common.h"
#if defined(HAVE_SSE3) && !defined(CONFIG_DOUBLE)
#include "a52.h"
#include "mdct.h"
#include <pmmintrin.h>
#include <string.h>

void
sse3_mdct_post(FLOAT *out, const FLOAT *w, const FLOAT *trig,
               int n4, int n2, FLOAT scale)
{
    const __m128 vscale = _mm_set1_ps(scale);
    int i;
    for (i = 0; i + 1 < n4; i += 2) {
        const __m128 vw   = _mm_loadu_ps(w    + 2 * i);  /* a0 b0 a1 b1 */
        const __m128 vt   = _mm_loadu_ps(trig + 2 * i);  /* t00 t01 t10 t11 */
        const __m128 vtsw = AFT_SWAP_PAIRS(vt);              /* t01 t00 t11 t10 */
        const __m128 p    = _mm_mul_ps(vw, vt);
        const __m128 q    = _mm_mul_ps(vw, vtsw);
        const __m128 s    = _mm_mul_ps(_mm_hadd_ps(p, p), vscale);
        const __m128 d    = _mm_mul_ps(_mm_hsub_ps(q, q), vscale);
        FLOAT ts[4], td[4];
        _mm_storeu_ps(ts, s);
        _mm_storeu_ps(td, d);
        out[i]          = ts[0];
        out[i + 1]      = ts[1];
        out[n2 - 1 - i] = td[0];
        out[n2 - 2 - i] = td[1];
    }
    /* The remainder is exactly the reference kernel with the
     * frame offset folded into every argument. */
    mdct_post_reference(out + i, w + 2 * i, trig + 2 * i,
                        n4 - i, n2 - 2 * i, scale);
}

void
sse3_mdct_init(struct A52Context *ctx)
{
#ifdef HAVE_SSE
    sse_mdct_init(ctx);
#else
    mdct_init(ctx);
#endif
    if (mdct_post_matches_reference(sse3_mdct_post)) {
        ctx->mdct_ctx_512.post = sse3_mdct_post;
        ctx->mdct_ctx_256.post = sse3_mdct_post;
    }
}

void
sse3_mdct_thread_init(struct A52ThreadContext *tctx)
{
#ifdef HAVE_SSE
    sse_mdct_thread_init(tctx);
#else
    mdct_thread_init(tctx);
#endif
}
#endif /* HAVE_SSE3 && !CONFIG_DOUBLE */