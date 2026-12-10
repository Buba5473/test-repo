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
 * SSE2 MDCT back-end.
 *
 * The butterfly/bit-reverse stages stay in the portable transform; the
 * final post-rotation (the per-bin 2x2 multiply/rotate producing the
 * output coefficients) is vectorised here, two bins per iteration.
 *
 * Bit-exactness: arithmetic is issued as separate mul/add/sub in the same
 * order as the scalar reference, so with FP contraction disabled results
 * are identical bit for bit. sse_mdct_init() verifies this at runtime on a
 * deterministic buffer and keeps the portable kernel if it ever fails.
 */
#include "common.h"
#if defined(HAVE_SSE) && !defined(CONFIG_DOUBLE)

#include "a52.h"
#include "mdct.h"

#ifdef HAVE_SSE2
#include <emmintrin.h>
#include <string.h>

void
sse2_mdct_post(FLOAT *out, const FLOAT *w, const FLOAT *trig,
               int n4, int n2, FLOAT scale)
{
    const __m128 vscale = _mm_set1_ps(scale);
    int i;

    for (i = 0; i + 1 < n4; i += 2) {
        const __m128 vw   = _mm_loadu_ps(w    + 2 * i);  /* a0 b0 a1 b1 */
        const __m128 vt   = _mm_loadu_ps(trig + 2 * i);  /* t00 t01 t10 t11 */
        const __m128 vtsw = AFT_SWAP_PAIRS(vt);              /* t01 t00 t11 t10 */

        const __m128 p = _mm_mul_ps(vw, vt);
        const __m128 s = _mm_mul_ps(_mm_add_ps(p, AFT_SWAP_PAIRS(p)), vscale);

        const __m128 q = _mm_mul_ps(vw, vtsw);
        const __m128 d = _mm_mul_ps(_mm_sub_ps(q, AFT_SWAP_PAIRS(q)), vscale);

        FLOAT ts[4], td[4];
        _mm_storeu_ps(ts, s);
        _mm_storeu_ps(td, d);

        out[i]          = ts[0];
        out[i + 1]      = ts[2];
        out[n2 - 1 - i] = td[0];
        out[n2 - 2 - i] = td[2];
    }
    /* The remainder is exactly the reference kernel with the
     * frame offset folded into every argument. */
    mdct_post_reference(out + i, w + 2 * i, trig + 2 * i,
                        n4 - i, n2 - 2 * i, scale);
}


#endif /* HAVE_SSE2 */

void
sse_mdct_init(struct A52Context *ctx)
{
    mdct_init(ctx);
#ifdef HAVE_SSE2
    if (mdct_post_matches_reference(sse2_mdct_post)) {
        ctx->mdct_ctx_512.post = sse2_mdct_post;
        ctx->mdct_ctx_256.post = sse2_mdct_post;
    }
#endif
}

void
sse_mdct_thread_init(struct A52ThreadContext *tctx)
{
    mdct_thread_init(tctx);
}

#endif /* HAVE_SSE && !CONFIG_DOUBLE */