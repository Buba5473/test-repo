/**
 * Aften: A/52 audio encoder
 *
 * This file is derived from libvorbis
 * Copyright (c) 2002, Xiph.org Foundation
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * - Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 *
 * - Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * - Neither the name of the Xiph.org Foundation nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION
 * OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/**
 * @file mdct.h
 * MDCT header
 */

#ifndef MDCT_H
#define MDCT_H

#include "common.h"

#define AFT_PI3_8 FCONST(0.38268343236508977175)
#define AFT_PI2_8 FCONST(0.70710678118654752441)
#define AFT_PI1_8 FCONST(0.92387953251128675613)

/* Pairwise lane swap for the SSE post-rotation kernels:
 * [a,b,c,d] -> [b,a,d,c].  Shared by sse_mdct.c and sse3_mdct.c,
 * which used to define this macro verbatim in both files.
 * Usable once <emmintrin.h> / <pmmintrin.h> has been included. */
#define AFT_SWAP_PAIRS(v) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(2, 3, 0, 1))

struct A52Context;
struct A52ThreadContext;

typedef struct {
    void (*mdct)(struct A52ThreadContext *ctx, FLOAT *out, FLOAT *in);
    void (*mdct_close)(struct A52Context *ctx);
    FLOAT *trig;
    /* Final post-rotation of the transform. mdct_init() installs the
 * portable kernel; sse_mdct_init()/sse3_mdct_init() may replace it
 * with a vectorised one after mdct_post_matches_reference() succeeds.
     * INVARIANT: mdct() must pass trig == mdct->trig + n/2 and
     * w == tmdct->buffer; aften_mdct_selftest() enforces this. */
    void (*post)(FLOAT *out, const FLOAT *w, const FLOAT *trig,
                 int n4, int n2, FLOAT scale);

int *bitrev;
    FLOAT scale;
    int n;
    int log2n;
} MDCTContext;

typedef struct {
    MDCTContext *mdct;
    void (*mdct_thread_close)(struct A52ThreadContext *ctx);
    FLOAT *buffer;
    FLOAT *buffer1;
} MDCTThreadContext;

/* Reference post-rotation, shared by the portable kernel and the
 * SSE2 self-check. */
extern void mdct_post_reference(FLOAT *out, const FLOAT *w, const FLOAT *trig,
                                int n4, int n2, FLOAT scale);
extern void mdct_init(struct A52Context *ctx);
extern void mdct_thread_init(struct A52ThreadContext *tctx);


/* Bit-exactness harness shared by every SIMD post-kernel installer
 * (SSE2 and SSE3): runs the candidate against mdct_post_reference on
 * a deterministic stimulus. Returns non-zero on match. */
extern int mdct_post_matches_reference(
    void (*post)(FLOAT *out, const FLOAT *w, const FLOAT *trig,
                 int n4, int n2, FLOAT scale));

/* Verifies the transform wiring: post-rotation argument invariant
 * (trig/buffer/n4/n2/scale) and SIMD bit-exactness against the
 * portable reference. Returns 0 on success, non-zero on failure.
 * Called from AC3Syncer --selftest. */
extern int aften_mdct_selftest(void);

#ifndef CONFIG_DOUBLE
#ifdef HAVE_SSE
extern void sse_mdct_init(struct A52Context *ctx);
extern void sse_mdct_thread_init(struct A52ThreadContext *tctx);
#ifdef HAVE_SSE2
extern void sse2_mdct_post(FLOAT *out, const FLOAT *w, const FLOAT *trig,
                           int n4, int n2, FLOAT scale);
#endif
#endif

#ifdef HAVE_SSE3
extern void sse3_mdct_init(struct A52Context *ctx);
extern void sse3_mdct_thread_init(struct A52ThreadContext *tctx);
extern void sse3_mdct_post(FLOAT *out, const FLOAT *w, const FLOAT *trig,
                           int n4, int n2, FLOAT scale);
#endif

#endif /* CONFIG_DOUBLE */

#endif /* MDCT_H */