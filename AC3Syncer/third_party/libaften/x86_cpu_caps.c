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
 * x86 CPU capability detection via CPUID.
 *
 * Compiled to an empty translation unit on non-x86 builds (HAVE_MMX
 * not defined). On x86 the results are cached in file-static flags and
 * queried by the dispatch machinery in a52enc.c / exponent.c /
 * window.c / mdct.c.
 */
#include "common.h"
#include "cpu_caps.h"
#include "threading.h"

#if defined(HAVE_MMX) && (defined(__x86_64__) || defined(_M_X64) || \
                          defined(__i386__) || defined(_M_IX86))

#if defined(_MSC_VER)
#  include <intrin.h>
static void cpuid_leaf(int regs[4], int leaf)
{
    __cpuid(regs, leaf);
}
#else
#  include <cpuid.h>
static void cpuid_leaf(int regs[4], int leaf)
{
    unsigned int a = 0, b = 0, c = 0, d = 0;
    __get_cpuid((unsigned int)leaf, &a, &b, &c, &d);
    regs[0] = (int)a; regs[1] = (int)b; regs[2] = (int)c; regs[3] = (int)d;
}
#endif

static int s_have_mmx   = 0;
static int s_have_sse   = 0;
static int s_have_sse2  = 0;
static int s_have_sse3  = 0;
static int s_have_ssse3 = 0;
static int s_have_avx   = 0;
static int s_have_fma   = 0;

static void
cpu_caps_detect_locked(void)
{
    int regs[4] = {0, 0, 0, 0};
    /* Clear every flag first: cpu_caps_detect() may run more than once
     * and the early-return path must not leave stale AVX/FMA results
     * from a previous call. */
    s_have_mmx = s_have_sse = s_have_sse2 = 0;
    s_have_sse3 = s_have_ssse3 = 0;
    s_have_avx = s_have_fma = 0;
    cpuid_leaf(regs, 0);
    if (regs[0] < 1)
        return;

    cpuid_leaf(regs, 1);
    const int edx = regs[3];
    const int ecx = regs[2];

    s_have_mmx   = (edx >> 23) & 1;  /* CPUID.01H:EDX.MMX[bit 23]   */
    s_have_sse   = (edx >> 25) & 1;  /* CPUID.01H:EDX.SSE[bit 25]   */
    s_have_sse2  = (edx >> 26) & 1;  /* CPUID.01H:EDX.SSE2[bit 26]  */
    s_have_sse3  = (ecx >>  0) & 1;  /* CPUID.01H:ECX.SSE3[bit 0]   */
    s_have_ssse3 = (ecx >>  9) & 1;  /* CPUID.01H:ECX.SSSE3[bit 9]  */

    /* AVX requires HW support + OS support (XCR0[2:1] = 11b). */
    const int avx_hw  = (ecx >> 28) & 1;  /* AVX     */
    const int osxsave = (ecx >> 27) & 1;  /* OSXSAVE */
    const int fma_hw  = (ecx >> 12) & 1;  /* FMA     */
    if (avx_hw && osxsave) {
#if defined(_MSC_VER)
        const unsigned __int64 xcr0 = _xgetbv(0);
#else
        unsigned int xcr0_lo = 0, xcr0_hi = 0;
        __asm__ __volatile__("xgetbv"
            : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
        const unsigned long long xcr0 =
            ((unsigned long long)xcr0_hi << 32) | xcr0_lo;
#endif
        if ((xcr0 & 0x6ULL) == 0x6ULL) {
            s_have_avx = 1;
            s_have_fma = fma_hw;
        }
    }
}

/* Cached once per process under a statically initialised
 * lock: concurrent encoder inits must not race here. */
static AftenGlobalLock s_caps_lock = AFTEN_GLOBAL_LOCK_INIT;
static int s_caps_done = 0;
void
cpu_caps_detect(void)
{
    aften_global_lock(&s_caps_lock);
    if(!s_caps_done) {
        cpu_caps_detect_locked();
        s_caps_done = 1;
    }
    aften_global_unlock(&s_caps_lock);
}
int cpu_caps_have_mmx(void)   { return s_have_mmx; }
int cpu_caps_have_sse(void)   { return s_have_sse; }
int cpu_caps_have_sse2(void)  { return s_have_sse2; }
int cpu_caps_have_sse3(void)  { return s_have_sse3; }
int cpu_caps_have_ssse3(void) { return s_have_ssse3; }
int cpu_caps_have_avx(void)   { return s_have_avx; }
int cpu_caps_have_fma(void)   { return s_have_fma; }

void
apply_simd_restrictions(AftenSimdInstructions *simd)
{
    if (!simd) return;

    if (!s_have_mmx)   simd->mmx   = 0;
    if (!s_have_sse)   simd->sse   = 0;
    if (!s_have_sse2)  simd->sse2  = 0;
    if (!s_have_sse3)  simd->sse3  = 0;
    if (!s_have_ssse3) simd->ssse3 = 0;
    if (!s_have_avx)   simd->avx   = 0;
    if (!s_have_fma)   simd->fma   = 0;

    
}

#endif /* HAVE_MMX && x86 */