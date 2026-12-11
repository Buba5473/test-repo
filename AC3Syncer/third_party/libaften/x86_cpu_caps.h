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
 * x86 CPU capability detection (runtime cpuid).
 *
 * Included from cpu_caps.h when HAVE_MMX is defined. Provides
 * cpu_caps_detect() and apply_simd_restrictions(), which are called
 * unconditionally from aften_set_defaults() / aften_encode_init().
 */
#ifndef X86_CPU_CAPS_H
#define X86_CPU_CAPS_H

#include "aften-types.h"

#ifdef __cplusplus
extern "C" {
#endif

void cpu_caps_detect(void);
int  cpu_caps_have_mmx(void);
int  cpu_caps_have_sse(void);
int  cpu_caps_have_sse2(void);
int  cpu_caps_have_sse3(void);
int  cpu_caps_have_ssse3(void);
int  cpu_caps_have_avx(void);
int  cpu_caps_have_fma(void);
void apply_simd_restrictions(AftenSimdInstructions *simd);

#ifdef __cplusplus
}
#endif

#endif /* X86_CPU_CAPS_H */