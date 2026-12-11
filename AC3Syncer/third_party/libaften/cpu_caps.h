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
/*********************************************************************
 * Copyright (C) 2006 by Prakash Punnoor                             *
 * prakash@punnoor.de                                                *
 *                                                                   *
 * This library is free software; you can redistribute it and/or     *
 * modify it under the terms of the GNU Library General Public       *
 * License as published by the Free Software Foundation;             *
 * version 2 of the License                                          *
 *                                                                   *
 * This library is distributed in the hope that it will be useful,   *
 * but WITHOUT ANY WARRANTY; without even the implied warranty of    *
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU *
 * Library General Public License for more details.                  *
 *                                                                   *
 * You should have received a copy of the GNU Library General Public *
 * License along with this library; if not, write to the             *
 * Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,      *
 * Boston, MA  02110-1301, USA.                                      *
 *********************************************************************/
#ifndef CPU_CAPS_H
#define CPU_CAPS_H

#include "aften-types.h"

/*
 * Aften CPU capability detection.
 *
 * The bundled libaften DOES enable x86 SIMD back-ends: when CMake
 * detects SSE2, third_party/libaften/CMakeLists.txt defines
 * HAVE_MMX / HAVE_SSE / HAVE_SSE2 / HAVE_SSE3 (and HAVE_AVX when an
 * AVX translation unit compiles). In that configuration
 * x86_cpu_caps.h supplies the real CPUID-based detectors and
 * apply_simd_restrictions().
 *
 * The inline fallback below is used only when no SIMD back-end is
 * compiled in (non-x86 target, or a compiler without SSE2). It keeps
 * the call sites in a52enc.c unconditional and the ABI stable.
 */

#if defined(HAVE_MMX) && (defined(__x86_64__) || defined(_M_X64) || \
    defined(__i386__) || defined(_M_IX86))
#include "x86_cpu_caps.h"
#else
static inline void cpu_caps_detect(void) {}
/* The call sites in a52enc.c / exponent.c / window.c are guarded by
 * HAVE_MMX / HAVE_SSE2 / HAVE_AVX, which may be defined even when this
 * fallback is active (non-x86 target).  Provide matching detectors so
 * the build links; every one reports "absent". */
static inline int cpu_caps_have_mmx(void)   { return 0; }
static inline int cpu_caps_have_sse(void)   { return 0; }
static inline int cpu_caps_have_sse2(void)  { return 0; }
static inline int cpu_caps_have_sse3(void)  { return 0; }
static inline int cpu_caps_have_ssse3(void) { return 0; }
static inline int cpu_caps_have_avx(void)   { return 0; }
static inline int cpu_caps_have_fma(void)   { return 0; }

/* apply_simd_restrictions() is called unconditionally from a52enc.c,
 * even when libaften is built without SIMD back-ends.  Provide a
 * matching no-op stub so the build succeeds without
 * -Wimplicit-function-declaration. */
static inline void apply_simd_restrictions(AftenSimdInstructions *simd)
{
    /* Reached only when no SIMD back-end is compiled in. Zero every
     * flag so a52enc.c cannot select an unavailable path. */
    if (simd) {
        simd->mmx            = 0;
        simd->sse            = 0;
        simd->sse2           = 0;
        simd->sse3           = 0;
        simd->ssse3          = 0;
        simd->avx          = 0;
        simd->fma          = 0;
        
    }
}
#endif

#endif /* CPU_CAPS_H */