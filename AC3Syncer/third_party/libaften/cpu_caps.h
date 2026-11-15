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

#include "aften-types.h"

/*
 * Aften CPU capability detection.
 *
 * The bundled libaften is compiled without SIMD back-ends
 * (CMakeLists.txt of third_party/libaften does not define HAVE_MMX or
 * HAVE_ALTIVEC).  cpu_caps_detect() therefore has nothing to do in the
 * default configuration: the aften_system.available_simd_instructions
 * bitmask stays all-zero, which disables every SIMD path inside
 * set_available_simd_instructions() in a52enc.c.
 *
 * @api_extension the no-op fallback below keeps the ABI stable and
 * allows a SIMD build variant to be enabled later without touching
 * the rest of the code.
 */

#if defined(HAVE_MMX)
#include "x86_cpu_caps.h"
#elif defined(HAVE_ALTIVEC)
#include "ppc_cpu_caps.h"
#else
static inline void cpu_caps_detect(void) {}

/* apply_simd_restrictions() is called unconditionally from a52enc.c,
 * even when libaften is built without SIMD back-ends.  Provide a
 * matching no-op stub so the build succeeds without
 * -Wimplicit-function-declaration. */
static inline void apply_simd_restrictions(AftenSimdInstructions *simd)
{
    /* libaften собран без SIMD-бэкендов (HAVE_MMX/HAVE_SSE не
     * определены в CMakeLists.txt).  Явно сбрасываем все флаги,
     * чтобы a52enc.c не выбирал недоступные пути даже при
     * последующей сборке с SIMD. */
    if (simd) {
        simd->mmx            = 0;
        simd->sse            = 0;
        simd->sse2           = 0;
        simd->sse3           = 0;
        simd->ssse3          = 0;
        simd->amd_3dnow      = 0;
        simd->amd_3dnowext   = 0;
        simd->amd_sse_mmx    = 0;
        simd->altivec        = 0;
    }
}
#endif

#endif /* CPU_CAPS_H */
