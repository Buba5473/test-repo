/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2006 Justin Ruggles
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
 * @file filter.h
 * Audio filters header
 */

#ifndef FILTER_H
#define FILTER_H

#include "common.h"

/* BANDPASS / BANDSTOP / ALLPASS are implemented by the biquad family
 * (RBJ, finite Q from FilterContext.cutoff2). BANDSTOP is used by
 * --hum-filter. AC3SYNCER-API-RESERVE: BANDPASS and ALLPASS are
 * implemented and verified by --selftest; no internal preset
 * selects them, but they are part of the filter_init() surface.
 * The Butterworth family supports LOWPASS / HIGHPASS only. */
enum FilterType {
    FILTER_TYPE_LOWPASS,
    FILTER_TYPE_HIGHPASS,
    FILTER_TYPE_BANDPASS,
    FILTER_TYPE_BANDSTOP,
    FILTER_TYPE_ALLPASS,
};

/* Presets: bs -> BIQUAD_I, dc -> ONEPOLE, lfe -> BUTTERWORTH_II,
* hum -> BIQUAD_II. The bandwidth low-pass selects the cascaded
* BUTTERWORTH_II by default, a true first-order ONEPOLE via
* AftenEncParams.bw_filter_order (--bw-filter-order 1), or FIR
* via bw_filter_fir_taps (--bw-filter-fir). All three are wired
* and covered by --selftest.
* Live code (no reserve marker): BUTTERWORTH_I is Direct Form I of the
 * SAME second-order curve as BUTTERWORTH_II (identical magnitude
 * response); selected by --bw-filter-df 1 and compared against
 * DF-II by --selftest. */
enum FilterID {
    FILTER_ID_BIQUAD_I,
    FILTER_ID_BIQUAD_II,
    FILTER_ID_BUTTERWORTH_I,
    FILTER_ID_BUTTERWORTH_II,
    FILTER_ID_ONEPOLE,
    FILTER_ID_FIR,
};

struct Filter;

typedef struct {
    const struct Filter *filter;
    void *private_context;
    enum FilterType type;
    int cascaded;
    FLOAT cutoff;
    FLOAT cutoff2;   /* -3 dB width in Hz for band filters (Q = cutoff/cutoff2) */
    FLOAT samplerate;
    int taps;        /* FIR tap count (odd, >=3); 0 selects default 63. Unused by biquads. */
    /* Устанавливается filter_init(): позволяет тестам проверить,
     * какое семейство реально выбрано, а не только cascaded. */
    enum FilterID id;
} FilterContext;

extern int filter_init(FilterContext *f, enum FilterID id);

extern void filter_run(FilterContext *f, FLOAT *out, FLOAT *in, int n);

/* Family name of the installed kernel ("none" if absent): diagnostics. */
extern const char *filter_name(const FilterContext *f);
extern void filter_close(FilterContext *f);

#endif /* FILTER_H */