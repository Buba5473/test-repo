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
 * @file convert.c
 * Raw audio sample format conversion
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "pcm.h"

\
/* ---------------------------------------------------------------------
 * Integer<->integer sample conversion.
 *
 * The 25 kernels below are generated from two templates: a plain copy
 * and a per-sample expression. Every LEFT shift is performed on an
 * UNSIGNED value -- left-shifting a negative int is UB in C99 (same
 * convention as asym_quant() in a52enc.c and the 24-bit expansion in
 * pcm.c). RIGHT shifts stay arithmetic: that is what the format needs,
 * division would round toward zero instead of -infinity.
 * ------------------------------------------------------------------ */
#define DEFINE_CONVERT_COPY(NAME, TYPE)                          \\
static void                                                      \\
NAME(void *dest_v, void *src_v, int n)                           \\
{                                                                \\
memcpy(dest_v, src_v, (size_t)n * sizeof(TYPE));             \\
}

#define DEFINE_CONVERT_SHIFT(NAME, DST, SRC, EXPR)               \\
static void                                                      \\
NAME(void *dest_v, void *src_v, int n)                           \\
{                                                                \\
DST *dest = dest_v;                                          \\
const SRC *src = src_v;                                      \\
int i;                                                       \\
for(i=0; i<n; i++)                                           \\
dest[i] = (DST)(EXPR);                                   \\
}

DEFINE_CONVERT_COPY(fmt_convert_u8_to_u8, uint8_t)

DEFINE_CONVERT_SHIFT(fmt_convert_s16_to_u8, uint8_t, int16_t, (src[i] >> 8) + 128)

DEFINE_CONVERT_SHIFT(fmt_convert_s20_to_u8, uint8_t, int32_t, (src[i] >> 12) + 128)

DEFINE_CONVERT_SHIFT(fmt_convert_s24_to_u8, uint8_t, int32_t, (src[i] >> 16) + 128)

DEFINE_CONVERT_SHIFT(fmt_convert_s32_to_u8, uint8_t, int32_t, (src[i] >> 24) + 128)

static void
fmt_convert_float_to_u8(void *dest_v, void *src_v, int n)
{
    uint8_t *dest = dest_v;
    float *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (uint8_t)CLIP(((src[i] * 128) + 128), 0, 255);
}

static void
fmt_convert_double_to_u8(void *dest_v, void *src_v, int n)
{
    uint8_t *dest = dest_v;
    double *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (uint8_t)CLIP(((src[i] * 128) + 128), 0, 255);
}

DEFINE_CONVERT_SHIFT(fmt_convert_u8_to_s16, int16_t, uint8_t, (uint32_t)(src[i] - 128) << 8)

DEFINE_CONVERT_COPY(fmt_convert_s16_to_s16, int16_t)

DEFINE_CONVERT_SHIFT(fmt_convert_s20_to_s16, int16_t, int32_t, src[i] >> 4)

DEFINE_CONVERT_SHIFT(fmt_convert_s24_to_s16, int16_t, int32_t, src[i] >> 8)

DEFINE_CONVERT_SHIFT(fmt_convert_s32_to_s16, int16_t, int32_t, src[i] >> 16)

static void
fmt_convert_float_to_s16(void *dest_v, void *src_v, int n)
{
    int16_t *dest = dest_v;
    float *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (int16_t)CLIP((src[i] * 32768), -32768, 32767);
}

static void
fmt_convert_double_to_s16(void *dest_v, void *src_v, int n)
{
    int16_t *dest = dest_v;
    double *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (int16_t)CLIP((src[i] * 32768), -32768, 32767);
}

DEFINE_CONVERT_SHIFT(fmt_convert_u8_to_s20, int32_t, uint8_t, (uint32_t)(src[i] - 128) << 12)

DEFINE_CONVERT_SHIFT(fmt_convert_s16_to_s20, int32_t, int16_t, (uint32_t)src[i] << 4)

DEFINE_CONVERT_COPY(fmt_convert_s20_to_s20, int32_t)

DEFINE_CONVERT_SHIFT(fmt_convert_s24_to_s20, int32_t, int32_t, src[i] >> 4)

DEFINE_CONVERT_SHIFT(fmt_convert_s32_to_s20, int32_t, int32_t, src[i] >> 12)

static void
fmt_convert_float_to_s20(void *dest_v, void *src_v, int n)
{
    int32_t *dest = dest_v;
    float *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (int32_t)CLIP((src[i] * 524288), -524288, 524287);
}

static void
fmt_convert_double_to_s20(void *dest_v, void *src_v, int n)
{
    int32_t *dest = dest_v;
    double *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (int32_t)CLIP((src[i] * 524288), -524288, 524287);
}

DEFINE_CONVERT_SHIFT(fmt_convert_u8_to_s24, int32_t, uint8_t, (uint32_t)(src[i] - 128) << 16)

DEFINE_CONVERT_SHIFT(fmt_convert_s16_to_s24, int32_t, int16_t, (uint32_t)src[i] << 8)

DEFINE_CONVERT_SHIFT(fmt_convert_s20_to_s24, int32_t, int32_t, (uint32_t)src[i] << 4)

DEFINE_CONVERT_COPY(fmt_convert_s24_to_s24, int32_t)

DEFINE_CONVERT_SHIFT(fmt_convert_s32_to_s24, int32_t, int32_t, src[i] >> 8)

static void
fmt_convert_float_to_s24(void *dest_v, void *src_v, int n)
{
    int32_t *dest = dest_v;
    float *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (int32_t)CLIP((src[i] * 8388608), -8388608, 8388607);
}

static void
fmt_convert_double_to_s24(void *dest_v, void *src_v, int n)
{
    int32_t *dest = dest_v;
    double *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (int32_t)CLIP((src[i] * 8388608), -8388608, 8388607);
}

DEFINE_CONVERT_SHIFT(fmt_convert_u8_to_s32, int32_t, uint8_t, (uint32_t)(src[i] - 128) << 24)

DEFINE_CONVERT_SHIFT(fmt_convert_s16_to_s32, int32_t, int16_t, (uint32_t)src[i] << 16)

DEFINE_CONVERT_SHIFT(fmt_convert_s20_to_s32, int32_t, int32_t, (uint32_t)src[i] << 12)

DEFINE_CONVERT_SHIFT(fmt_convert_s24_to_s32, int32_t, int32_t, (uint32_t)src[i] << 8)

DEFINE_CONVERT_COPY(fmt_convert_s32_to_s32, int32_t)

static void
fmt_convert_float_to_s32(void *dest_v, void *src_v, int n)
{
    int32_t *dest = dest_v;
    float *src = src_v;
    int i;
    /* The upper clamp bound is evaluated in double: 2147483647.0f rounds
* up to 2^31 and would allow an out-of-range cast. */
    for(i=0; i<n; i++) {
        const double v = (double)src[i] * 2147483648.0;
        dest[i] = (int32_t)CLIP(v, -2147483648.0, 2147483647.0);
    }
}

static void
fmt_convert_double_to_s32(void *dest_v, void *src_v, int n)
{
    int32_t *dest = dest_v;
    double *src = src_v;
    int i;
    for(i=0; i<n; i++)
        dest[i] = (int32_t)CLIP(src[i] * 2147483648.0,
                                -2147483648.0, 2147483647.0);
}

static void
fmt_convert_u8_to_float(void *dest_v, void *src_v, int n)
{
    float *dest = dest_v;
    uint8_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (src[i] - FCONST(128.0)) / FCONST(128.0);
}

static void
fmt_convert_s16_to_float(void *dest_v, void *src_v, int n)
{
    float *dest = dest_v;
    int16_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(32768.0);
}

static void
fmt_convert_s20_to_float(void *dest_v, void *src_v, int n)
{
    float *dest = dest_v;
    int32_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(524288.0);
}

static void
fmt_convert_s24_to_float(void *dest_v, void *src_v, int n)
{
    float *dest = dest_v;
    int32_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(8388608.0);
}

static void
fmt_convert_s32_to_float(void *dest_v, void *src_v, int n)
{
    float *dest = dest_v;
    int32_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(2147483648.0);
}

static void
fmt_convert_float_to_float(void *dest_v, void *src_v, int n)
{
    memcpy(dest_v, src_v, n * sizeof(float));
}

static void
fmt_convert_double_to_float(void *dest_v, void *src_v, int n)
{
    float *dest = dest_v;
    double *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (float)src[i];
}

static void
fmt_convert_u8_to_double(void *dest_v, void *src_v, int n)
{
    double *dest = dest_v;
    uint8_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = (src[i] - FCONST(128.0)) / FCONST(128.0);
}

static void
fmt_convert_s16_to_double(void *dest_v, void *src_v, int n)
{
    double *dest = dest_v;
    int16_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(32768.0);
}

static void
fmt_convert_s20_to_double(void *dest_v, void *src_v, int n)
{
    double *dest = dest_v;
    int32_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(524288.0);
}

static void
fmt_convert_s24_to_double(void *dest_v, void *src_v, int n)
{
    double *dest = dest_v;
    int32_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(8388608.0);
}

static void
fmt_convert_s32_to_double(void *dest_v, void *src_v, int n)
{
    double *dest = dest_v;
    int32_t *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i] / FCONST(2147483648.0);
}

static void
fmt_convert_float_to_double(void *dest_v, void *src_v, int n)
{
    double *dest = dest_v;
    float *src = src_v;
    int i;

    for(i=0; i<n; i++)
        dest[i] = src[i];
}

static void
fmt_convert_double_to_double(void *dest_v, void *src_v, int n)
{
    memcpy(dest_v, src_v, n * sizeof(double));
}

/* Source-format x read-format dispatch table. 49 kernels: the 25
* integer<->integer ones are generated from the two templates above;
* the 24 float/double ones stay written out (distinct scaling/clamping).
* Row/column order follows enum PcmSampleFormat. */
static void (*const fmt_convert_tab[7][7])(void *, void *, int) = {
    { fmt_convert_u8_to_u8,     fmt_convert_u8_to_s16,
      fmt_convert_u8_to_s20,    fmt_convert_u8_to_s24,
      fmt_convert_u8_to_s32,    fmt_convert_u8_to_float,
      fmt_convert_u8_to_double },
    { fmt_convert_s16_to_u8,    fmt_convert_s16_to_s16,
      fmt_convert_s16_to_s20,   fmt_convert_s16_to_s24,
      fmt_convert_s16_to_s32,   fmt_convert_s16_to_float,
      fmt_convert_s16_to_double },
    { fmt_convert_s20_to_u8,    fmt_convert_s20_to_s16,
      fmt_convert_s20_to_s20,   fmt_convert_s20_to_s24,
      fmt_convert_s20_to_s32,   fmt_convert_s20_to_float,
      fmt_convert_s20_to_double },
    { fmt_convert_s24_to_u8,    fmt_convert_s24_to_s16,
      fmt_convert_s24_to_s20,   fmt_convert_s24_to_s24,
      fmt_convert_s24_to_s32,   fmt_convert_s24_to_float,
      fmt_convert_s24_to_double },
    { fmt_convert_s32_to_u8,    fmt_convert_s32_to_s16,
      fmt_convert_s32_to_s20,   fmt_convert_s32_to_s24,
      fmt_convert_s32_to_s32,   fmt_convert_s32_to_float,
      fmt_convert_s32_to_double },
    { fmt_convert_float_to_u8,  fmt_convert_float_to_s16,
      fmt_convert_float_to_s20, fmt_convert_float_to_s24,
      fmt_convert_float_to_s32, fmt_convert_float_to_float,
      fmt_convert_float_to_double },
    { fmt_convert_double_to_u8, fmt_convert_double_to_s16,
      fmt_convert_double_to_s20, fmt_convert_double_to_s24,
      fmt_convert_double_to_s32, fmt_convert_double_to_float,
      fmt_convert_double_to_double },
};

void
pcmfile_set_source(PcmFile *pf, int fmt, int order)
{
    pf->source_format = fmt;
    pf->order = order;
    if(fmt >= PCM_SAMPLE_FMT_U8 && fmt <= PCM_SAMPLE_FMT_DBL &&
       pf->read_format >= PCM_SAMPLE_FMT_U8 &&
       pf->read_format <= PCM_SAMPLE_FMT_DBL) {
        static const int bit_widths[7] = { 8, 16, 20, 24, 32, 32, 64 };
        pf->fmt_convert = fmt_convert_tab[fmt][pf->read_format];
        pf->bit_width   = bit_widths[fmt];
    }
    if(pf->file_format != PCM_FORMAT_WAVE || pf->wav_format == WAVE_FORMAT_PCM ||
            pf->wav_format == WAVE_FORMAT_IEEEFLOAT) {
        pf->block_align = MAX(1, ((pf->bit_width + 7) >> 3) * pf->channels);
        pf->samples = (pf->data_size / pf->block_align);
    }
}