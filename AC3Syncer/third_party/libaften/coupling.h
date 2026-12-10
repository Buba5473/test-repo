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
* A/52 channel coupling: shared constants and helpers.
*
* The helpers below are live code: bitalloc.c uses a52_cpl_leak() for the
* coupling excitation leak terms, and AC3Syncer --selftest verifies them.
*
* AC3SYNCER-API-RESERVE: full channel coupling is NOT implemented. Every audio block
* is written with cplinu = 0, which is spec-legal (ATSC A/52 5.4.2.4) and
* matches the reference encoders used for verification. A conforming
* implementation additionally needs:
*   - coupling band layout from cplbegf / cplendf / cplbndstrc
*     (up to A52_CPL_MAX_BANDS bands, NOT 4 -- 4 is the rematrixing count);
*   - a coupling channel with its own exponents and bit allocation
*     (a52_bit_allocation_prepare() already handles bndstrt != 0);
*   - per-channel, per-band coupling coordinates and leak values
*     (A52BitAllocParams.cplfleak / cplsleak);
*   - phase flags and the master coupling coordinate;
*   - a bit-exact regression harness against a reference decoder.
* Until that harness exists the encoder must keep emitting cplinu = 0.
*/
#ifndef COUPLING_H
#define COUPLING_H

/* AC3SYNCER-API-RESERVE: maximum number of coupling bands in an A/52 coupling
 * band structure. Not referenced until channel coupling is implemented
 * (see the rationale above); kept as part of the future API surface. */
#define A52_CPL_MAX_BANDS   18

/* Coupling excitation leak terms: leak = (code << 8) + 768.
 * Centralised so bitalloc.c does not open-code the expression twice. */
#define A52_CPL_LEAK_SHIFT  8
#define A52_CPL_LEAK_BASE   768

static inline int
a52_cpl_leak(int code)
{
    return (code << A52_CPL_LEAK_SHIFT) + A52_CPL_LEAK_BASE;
}

#endif /* COUPLING_H */