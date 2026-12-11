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
 * @file exponent.h
 * A/52 exponent header
 */

#ifndef EXPONENT_H
#define EXPONENT_H

#include "a52.h"

extern uint16_t expstr_set_bits[6][256];

extern void exponent_tables_init(void);
extern void exponent_select(A52Context *ctx);

/* Portable reference implementation; the SSE2 kernel replaces only
 * the extraction stage and calls back into the shared pipeline. */
extern void process_exponents(A52ThreadContext *tctx);
extern void process_exponents_extracted(A52ThreadContext *tctx);

/* Bit-exactness harness for the extraction stage, mirroring
 * mdct_post_matches_reference(): runs the candidate against the
 * portable extract_exponents() on a deterministic stimulus.
 * Returns non-zero on match. exponent_select() installs the SSE2
 * kernel only when this passes — the contract the MDCT back-ends
 * already honour. */
extern int exponent_extract_matches_reference(
    void (*extract)(A52ThreadContext *tctx));

#if defined(HAVE_SSE2) && !defined(CONFIG_DOUBLE)
extern void sse2_process_exponents(A52ThreadContext *tctx);
/* Extraction stage alone, exposed for the harness above. */
extern void sse2_extract_exponents(A52ThreadContext *tctx);
#endif /* HAVE_SSE2 */
#endif /* EXPONENT_H */