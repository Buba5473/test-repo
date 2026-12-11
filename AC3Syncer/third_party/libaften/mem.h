/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2007 Justin Ruggles
 * Copyright (c) 2007 Prakash Punnoor <prakash@punnoor.de>
 *
 * Uses a modified version of memalign hack from FFmpeg
 * Copyright (c) 2002 Fabrice Bellard.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/**
 * @file mem.h
 * Memory-related functions
 */

/*
 * Aligned allocator used by libaften internals (MDCT scratch
 * buffers, a52_window). The first-party AC3Syncer code uses
 * src/mem.hpp (AlignedArray<T>) instead; these macros are kept
 * separate because libaften is C99 and must not depend on C++.
 */
#ifndef MEM_H
#define MEM_H

#include "common.h"

#if defined(__MINGW32__)
/* MinGW-w64 ships its own aligned allocator; using it avoids the
 * manual pointer arithmetic below entirely (same choice as
 * src/mem.hpp in the host application). */
#include <malloc.h>
#define aligned_malloc(X) __mingw_aligned_malloc((X), 16)
#define aligned_free(X)   __mingw_aligned_free(X)
#elif defined(HAVE_MM_MALLOC)
/* _mm_malloc/_mm_free объявлены в <malloc.h> (MSVC) или
 * <mm_malloc.h> (GCC/Clang). Без прототипа C-компилятор
 * считает возврат int и усекает 64-битный указатель. */
#if defined(_MSC_VER)
#  include <malloc.h>
#else
#  include <mm_malloc.h>
#endif

#define aligned_malloc(X) _mm_malloc(X,16)

#define aligned_free(X) _mm_free(X)

#else
#ifdef HAVE_POSIX_MEMALIGN

/* _POSIX_C_SOURCE=200112L is supplied via CMake. */
#include <stdlib.h>

static inline void *
aligned_malloc(size_t size)
{
    void *mem;
    if (posix_memalign(&mem, 16, size))
        return NULL;
    return mem;
}

#define aligned_free(X) free(X)

#else

/* Portable fallback: over-allocate, align inside the block and stash
 * the original pointer in the word immediately before the returned
 * address.  uintptr_t + unsigned char arithmetic keeps this correct on
 * LLP64 (Win64, where long is 32-bit) and legal in C++. */
static inline void *
aligned_malloc(size_t size)
{
    unsigned char *raw;
    unsigned char *aligned;
    const size_t extra = 16 + sizeof(void *);
    if(size > (size_t)-1 - extra)
        return NULL;
    raw = (unsigned char *)malloc(size + extra);
    if(!raw)
        return NULL;
    aligned = raw + sizeof(void *);
    aligned += (16 - ((uintptr_t)aligned & 15)) & 15;
    ((void **)aligned)[-1] = raw;
    return aligned;
}
static inline void
aligned_free(void *ptr)
{
    if(ptr)
        free(((void **)ptr)[-1]);
}

#endif /* HAVE_POSIX_MEMALIGN */

#endif /* HAVE_MM_MALLOC */

#endif /* MEM_H */