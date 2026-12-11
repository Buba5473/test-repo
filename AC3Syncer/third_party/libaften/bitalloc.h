/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2006 Justin Ruggles
 *
 * Based on "The simplest AC3 encoder" from FFmpeg
 * Copyright (c) 2000 Fabrice Bellard.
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
 * @file bitalloc.h
 * A/52 bit allocation header
 */

#ifndef BITALLOC_H
#define BITALLOC_H

#include "a52.h"

extern void bitalloc_init(void);

extern void vbw_bit_allocation(A52ThreadContext *tctx);

extern int compute_bit_allocation(A52ThreadContext *tctx);
/* Frame size in BITS for (frmsizecod, fscod), as derived by
* bitalloc_init() from a52_bitratetab/a52_freqs. Exposed so the host's
* --selftest can cross-lock its independently transcribed A/52
* Table 5.18 against the encoder's derived table (the bitrate lists
* are already locked). Returns 0 for out-of-range indices or before
* bitalloc_init() has run. */
extern unsigned a52_frame_size_bits(int frmsizecod, int fscod);
#endif /* BITALLOC_H */