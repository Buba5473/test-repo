/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2006 Justin Ruggles
 *               2007 Prakash Punnoor <prakash@punnoor.de>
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
 * @file a52enc.c
 * A/52 encoder
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>

#include "a52.h"
#include "bitalloc.h"
#include "crc.h"
#include "mdct.h"
#include "window.h"
#include "exponent.h"
#include "dynrng.h"
#include "cpu_caps.h"
#include "cli_tables.h"

/**
 * LUT for number of exponent groups present.
 * expsizetab[exponent strategy][number of coefficients]
 */
int nexpgrptab[3][256];

/**
 * Pre-defined sets of exponent strategies. A strategy set is selected for
 * each channel in a frame.  All sets 1 to 5 use the same number of exponent
 * bits.  Set 0 (all EXP_D15) is selected by AftenEncParams.expstr_best
 * (--expstr-best); sets 1..5 are searched by compute_expstr_ch().
 */
uint8_t str_predef[6][6] = {
    { EXP_D15,   EXP_D15,   EXP_D15,   EXP_D15,   EXP_D15,   EXP_D15 },
    { EXP_D15, EXP_REUSE, EXP_REUSE, EXP_REUSE, EXP_REUSE, EXP_REUSE },
    { EXP_D25, EXP_REUSE, EXP_REUSE,   EXP_D25, EXP_REUSE, EXP_REUSE },
    { EXP_D25, EXP_REUSE, EXP_REUSE,   EXP_D45, EXP_REUSE,   EXP_D45 },
    { EXP_D25, EXP_REUSE,   EXP_D45, EXP_REUSE,   EXP_D45, EXP_REUSE },
    { EXP_D45,   EXP_D45, EXP_REUSE,   EXP_D45, EXP_REUSE,   EXP_D45 }
};

static const uint8_t rematbndtab[4][2] = {
    {13, 24}, {25, 36}, {37, 60}, {61, 252}
};

/* possible frequencies */
const uint16_t a52_freqs[3] = { 48000, 44100, 32000 };

/* possible bitrates */
const uint16_t a52_bitratetab[AC3SYNCER_AC3_BITRATE_COUNT] = {
#define A52_BR_ENTRY(v) v,
    AC3SYNCER_AC3_BITRATE_LIST(A52_BR_ENTRY)
#undef A52_BR_ENTRY
};

#ifndef NO_THREADS
static int threaded_encode(void* vtctx);
#endif

const char *
aften_get_version(void)
{
/* Plain library version; no VCS suffix is injected. */
    static const char *const str = AFTEN_VERSION;

    return str;
}

static void
set_available_simd_instructions(AftenSimdInstructions *simd_instructions)
{
    cpu_caps_detect();
    memset(simd_instructions, 0, sizeof(AftenSimdInstructions));
    /* All detectors are provided by x86_cpu_caps.c when HAVE_MMX is set.
     * Availability is reported independently of which kernels were
     * compiled in, so --version stays truthful on every build. */
#ifdef HAVE_MMX
    simd_instructions->mmx   = cpu_caps_have_mmx();
    simd_instructions->sse   = cpu_caps_have_sse();
    simd_instructions->sse2  = cpu_caps_have_sse2();
    simd_instructions->sse3  = cpu_caps_have_sse3();
    simd_instructions->ssse3 = cpu_caps_have_ssse3();
    simd_instructions->avx   = cpu_caps_have_avx();
    simd_instructions->fma   = cpu_caps_have_fma();
#endif
}

void
aften_set_defaults(AftenContext *s)
{
    if(s == NULL) {
        fprintf(stderr, "NULL parameter passed to aften_set_defaults\n");
        return;
    }


    /**
     * These 5 must be set explicitly before initialization.
     * There are utility functions to help setting acmod and lfe.
     */

    /* Tell the context which SIMD instruction sets are available. */
    set_available_simd_instructions(&s->system.available_simd_instructions);
    s->system.wanted_simd_instructions = s->system.available_simd_instructions;
    s->system.n_threads = 0;

    s->verbose = 1;
    s->channels = -1;
    s->samplerate = -1;
    s->acmod = -1;
s->bsmod = 0;
    s->lfe = -1;

    s->sample_format = A52_SAMPLE_FMT_S16;
    s->private_context = NULL;
    s->params.encoding_mode = AFTEN_ENC_MODE_CBR;
    s->params.bitrate = 0;
    s->params.quality = 240;
    s->params.bwcode = -1;
    s->params.use_rematrixing = 1;
    s->params.use_block_switching = 0;
    s->params.use_bw_filter = 0;
    s->params.use_dc_filter = 0;
    s->params.use_lfe_filter = 0;
s->params.use_hum_filter = 0;
s->params.hum_filter_hz  = 0;
    s->params.hum_filter_width = 0;
    s->params.bitalloc_fast = 0;
    s->params.expstr_best = 0;
    s->params.expstr_fast = 0;
    s->params.dynrng_profile = DYNRNG_PROFILE_NONE;
    s->params.min_bwcode = 0;
    s->params.max_bwcode = A52_MAX_BWCODE;
s->params.bw_filter_fir_taps = 0;

    s->params.bw_filter_order = 2;
    s->params.bw_filter_df     = 2;
    s->meta.cmixlev = 0;
    s->meta.surmixlev = 0;
    s->meta.dsurmod = 0;
    s->meta.dialnorm = 31;
    s->meta.xbsi1e = 0;
    s->meta.dmixmod = 0;
    s->meta.ltrtcmixlev = 4;
    s->meta.ltrtsmixlev = 4;
    s->meta.lorocmixlev = 4;
    s->meta.lorosmixlev = 4;
    s->meta.xbsi2e = 0;
    s->meta.dsurexmod = 0;
    s->meta.dheadphonmod = 0;
    s->meta.adconvtyp = 0;

    s->meta.dialnorm2  = 0;   /* 0 = mirror dialnorm */
    s->meta.langcode   = 0;
    s->meta.langcod    = 0;
    s->meta.audprodie  = 0;
    s->meta.mixlevel   = 0;
    s->meta.roomtyp    = 0;
    s->meta.langcode2  = 0;
    s->meta.langcod2   = 0;
    s->meta.audprodie2 = 0;
    s->meta.mixlevel2  = 0;
    s->meta.roomtyp2   = 0;
    s->meta.copyrightb = 0;
    s->meta.origbs     = 1;
    s->meta.bsid       = 8;
    s->status.quality = 0;
    s->status.bit_rate = 0;
    s->status.bwcode = 0;
}

/* One de-interleave skeleton for every source format. Floating-point
 * input is not inherently bounded: unclamped samples above full scale
 * drive MDCT exponents out of the 0..24 range and index psdtab[] out
 * of bounds, so float/double are clamped here. */
static inline FLOAT fmt_sanitize(FLOAT v)
{
    return isfinite(v) ? CLIP(v, FCONST(-1.0), FCONST(1.0)) : FCONST(0.0);
}
#define DEFINE_FMT_CONVERT(NAME, SRCTYPE, EXPR)                        \
static void                                                            \
NAME(FLOAT dest[A52_MAX_CHANNELS][A52_SAMPLES_PER_FRAME],               \
     const void *vsrc, int nch, int n)                                 \
{                                                                      \
    int i, j, ch;                                                       \
    const SRCTYPE *src = vsrc;                                          \
    for(ch=0; ch<nch; ch++) {                                           \
        FLOAT *dest_ch = dest[ch];                                      \
        const SRCTYPE *src_ch = src + ch;                               \
        for(i=0, j=0; i<n; i++, j+=nch) {                               \
            const SRCTYPE sample = src_ch[j];                           \
            dest_ch[i] = (EXPR);                                        \
        }                                                               \
    }                                                                   \
}

DEFINE_FMT_CONVERT(fmt_convert_from_u8, uint8_t,
                   (sample - FCONST(128.0)) / FCONST(128.0))
DEFINE_FMT_CONVERT(fmt_convert_from_s16, int16_t,
                   sample / FCONST(32768.0))
DEFINE_FMT_CONVERT(fmt_convert_from_s20, int32_t,
                   sample / FCONST(524288.0))
DEFINE_FMT_CONVERT(fmt_convert_from_s24, int32_t,
                   sample / FCONST(8388608.0))
DEFINE_FMT_CONVERT(fmt_convert_from_s32, int32_t,
                   sample / FCONST(2147483648.0))
DEFINE_FMT_CONVERT(fmt_convert_from_float, float, fmt_sanitize((FLOAT)sample))
DEFINE_FMT_CONVERT(fmt_convert_from_double, double, fmt_sanitize((FLOAT)sample))

/* MDCT backend selector: 3 = SSE3, 2 = SSE, 0 = portable.
* Only back-ends with a compiled kernel are offered. */
static int
select_mdct_backend(const AftenSimdInstructions *w)
{
#ifndef CONFIG_DOUBLE
#ifdef HAVE_SSE3
    if (w->sse3 && cpu_caps_have_sse3()) return 3;
#endif
#ifdef HAVE_SSE
    if (w->sse && cpu_caps_have_sse()) return 2;
#endif
#else
    (void)w;
#endif
    return 0;
}
static void
select_mdct(A52Context *ctx)
{
    switch (select_mdct_backend(&ctx->wanted_simd)) {
#ifdef HAVE_SSE3
    case 3: sse3_mdct_init(ctx); return;
#endif
#ifdef HAVE_SSE
    case 2: sse_mdct_init(ctx); return;
#endif
    default: mdct_init(ctx); return;
    }
}
static void
select_mdct_thread(A52ThreadContext *tctx)
{
    switch (select_mdct_backend(&tctx->ctx->wanted_simd)) {
#ifdef HAVE_SSE3
    case 3: sse3_mdct_thread_init(tctx); return;
#endif
#ifdef HAVE_SSE
    case 2: sse_mdct_thread_init(tctx); return;
#endif
    default: mdct_thread_init(tctx); return;
    }
}
/* ---------------------------------------------------------------------------
 * Однократная инициализация общих таблиц.
 *
 * bitalloc/crc/dynrng/KBD-window/exponent таблицы —
* process-wide и строятся один раз на процесс. Лок
* инициализируется статически, поэтому bootstrap-гонки нет.
 * ------------------------------------------------------------------------- */
static AftenGlobalLock aften_globals_lock = AFTEN_GLOBAL_LOCK_INIT;
static int aften_globals_ready = 0;

static void
aften_init_globals(void)
{
    aften_global_lock(&aften_globals_lock);
    if(!aften_globals_ready) {
        bitalloc_init();
        crc_init();
        dynrng_init();
        a52_window_init();
        exponent_tables_init();
        aften_globals_ready = 1;
    }
    aften_global_unlock(&aften_globals_lock);
}

int
aften_encode_init(AftenContext *s)
{
    A52Context *ctx;
    A52ThreadContext *tctx;
    int i, j, brate;
    int last_quality;
    int n_threads;

    if(s == NULL) {
        fprintf(stderr, "NULL parameter passed to aften_encode_init\n");
        return -1;
    }

    cpu_caps_detect();
    apply_simd_restrictions(&s->system.wanted_simd_instructions);

    ctx = calloc(sizeof(A52Context), 1);
    if(!ctx) {
        fprintf(stderr, "error allocating memory for A52Context\n");
        return -1;
    }
    ctx->wanted_simd = s->system.wanted_simd_instructions;
    select_mdct(ctx);
    s->private_context = ctx;

    if(!ctx->mdct_ctx_512.trig || !ctx->mdct_ctx_512.bitrev ||
       !ctx->mdct_ctx_256.trig || !ctx->mdct_ctx_256.bitrev) {
        fprintf(stderr, "error allocating MDCT tables\n");
        goto fail;
    }
    switch(s->sample_format) {
        case A52_SAMPLE_FMT_U8:  ctx->fmt_convert_from_src = fmt_convert_from_u8;     break;
        case A52_SAMPLE_FMT_S16: ctx->fmt_convert_from_src = fmt_convert_from_s16;    break;
        case A52_SAMPLE_FMT_S20: ctx->fmt_convert_from_src = fmt_convert_from_s20;    break;
        case A52_SAMPLE_FMT_S24: ctx->fmt_convert_from_src = fmt_convert_from_s24;    break;
        case A52_SAMPLE_FMT_S32: ctx->fmt_convert_from_src = fmt_convert_from_s32;    break;
        case A52_SAMPLE_FMT_FLT: ctx->fmt_convert_from_src = fmt_convert_from_float;  break;
        case A52_SAMPLE_FMT_DBL: ctx->fmt_convert_from_src = fmt_convert_from_double; break;
        default:
            fprintf(stderr, "invalid sample format\n");
            goto fail;
    }

    if(s->channels < 1 || s->channels > 6) {
        fprintf(stderr, "invalid number of channels\n");
        goto fail;
    }
    if(s->acmod < 0 || s->acmod > 7) {
        fprintf(stderr, "invalid acmod\n");
        goto fail;
    }
    /* lfe must be 0/1; -1 default would corrupt n_channels */
    if(s->lfe != 0 && s->lfe != 1) {
        fprintf(stderr, "invalid lfe flag\n");
        goto fail;
    }
    if(s->channels == 6 && !s->lfe) {
        fprintf(stderr, "6-channel audio must have LFE channel\n");
        goto fail;
    }
    if(s->channels == 1 && s->lfe) {
        fprintf(stderr, "cannot encode stand-alone LFE channel\n");
        goto fail;
    }
    ctx->acmod = s->acmod;
    ctx->lfe = s->lfe;
    ctx->n_all_channels = s->channels;
    ctx->n_channels = s->channels - s->lfe;
    ctx->lfe_channel = s->lfe ? (s->channels - 1) : -1;
    ctx->params = s->params;
/* Clamp before any filter is created; the CLI validates the range. */
if(ctx->params.bw_filter_fir_taps < 0)
ctx->params.bw_filter_fir_taps = 0;
if(ctx->params.bw_filter_fir_taps > 4096)
ctx->params.bw_filter_fir_taps = 4096;
    if(ctx->params.bw_filter_order != 1 &&
       ctx->params.bw_filter_order != 2) {
        fprintf(stderr, "invalid bandwidth filter order\n");
        goto fail;
    }
    if(ctx->params.bw_filter_df != 1 && ctx->params.bw_filter_df != 2) {
        fprintf(stderr, "invalid bandwidth filter form\n");
        goto fail;
    }
    ctx->verbose = s->verbose;
    ctx->meta = s->meta;

    /* A/52 reserves dialnorm code 0; libaften accepts 1..31.
     * dialnorm2 == 0 means "mirror dialnorm". */
    if(ctx->meta.dialnorm < 1 || ctx->meta.dialnorm > 31)
        ctx->meta.dialnorm = 31;
    if(ctx->meta.dialnorm2 < 1 || ctx->meta.dialnorm2 > 31)
        ctx->meta.dialnorm2 = ctx->meta.dialnorm;
    ctx->meta.copyrightb = ctx->meta.copyrightb ? 1 : 0;
    ctx->meta.origbs     = ctx->meta.origbs ? 1 : 0;
    /* langcod / audio production info: нормализация до полей A/52.
     * Вторая программа существует только при acmod == 0. */
    ctx->meta.langcode  = ctx->meta.langcode ? 1 : 0;
    ctx->meta.audprodie = ctx->meta.audprodie ? 1 : 0;
    ctx->meta.langcod   = CLIP(ctx->meta.langcod, 0, 255);
    ctx->meta.mixlevel  = CLIP(ctx->meta.mixlevel, 0, 31);
    ctx->meta.roomtyp   = CLIP(ctx->meta.roomtyp, 0, 3);
    if(ctx->acmod == A52_ACMOD_DUAL_MONO) {
        ctx->meta.langcode2  = ctx->meta.langcode2 ? 1 : 0;
        ctx->meta.audprodie2 = ctx->meta.audprodie2 ? 1 : 0;
        ctx->meta.langcod2   = CLIP(ctx->meta.langcod2, 0, 255);
        ctx->meta.mixlevel2  = CLIP(ctx->meta.mixlevel2, 0, 31);
        ctx->meta.roomtyp2   = CLIP(ctx->meta.roomtyp2, 0, 3);
    } else {
        ctx->meta.langcode2  = ctx->meta.langcod2   = 0;
        ctx->meta.audprodie2 = ctx->meta.mixlevel2  = 0;
        ctx->meta.roomtyp2   = 0;
    }
    for(i=0;i<3;i++) {
        for(j=0;j<3;j++)
            if((a52_freqs[j] >> i) == s->samplerate)
                goto found;
    }
    fprintf(stderr, "invalid sample rate\n");
    goto fail;
found:
    ctx->sample_rate = s->samplerate;
    ctx->halfratecod = i;
    ctx->fscod = j;
    if(ctx->halfratecod) {
        ctx->bsid = 8 + ctx->halfratecod;          /* DolbyNet */
    } else if(ctx->meta.bsid == 6 || ctx->meta.xbsi1e || ctx->meta.xbsi2e) {
        ctx->bsid = 6;                             /* alternate bit stream syntax */
    } else {
        ctx->bsid = 8;
    }
    ctx->bsmod = (s->bsmod >= 0 && s->bsmod <= 7) ? s->bsmod : 0;

    brate = s->params.bitrate;
    if(ctx->params.encoding_mode == AFTEN_ENC_MODE_CBR) {
        if(brate == 0) {
            switch(ctx->n_channels) {
                case 1: brate =  96; break;
                case 2: brate = 192; break;
                case 3: brate = 256; break;
                case 4: brate = 384; break;
                case 5: brate = 448; break;
            }
        }
    } else if(ctx->params.encoding_mode == AFTEN_ENC_MODE_VBR) {
        if(s->params.quality < 0 || s->params.quality > A52_MAX_VBR_QUALITY) {
            fprintf(stderr, "invalid quality setting\n");
            goto fail;
        }
    } else {
        goto fail;
    }
    for(i=0; i<AC3SYNCER_AC3_BITRATE_COUNT; i++) {
        if((a52_bitratetab[i] >> ctx->halfratecod) == brate)
            break;
    }
    if(i == AC3SYNCER_AC3_BITRATE_COUNT) {
        if(ctx->params.encoding_mode == AFTEN_ENC_MODE_CBR) {
            fprintf(stderr, "invalid bitrate\n");
            goto fail;
        }
        i = AC3SYNCER_AC3_BITRATE_COUNT - 1;
    }
    ctx->frmsizecod = i*2;
    ctx->target_bitrate = a52_bitratetab[i] >> ctx->halfratecod;

    if(ctx->sample_rate <= 16000)
        ctx->params.use_block_switching = 0;

    if(ctx->params.encoding_mode == AFTEN_ENC_MODE_VBR) {
        last_quality = ctx->params.quality;
    } else {
        last_quality = ((((ctx->target_bitrate/ctx->n_channels)*35)/24)+95)
                     + (25*ctx->halfratecod);
    }

    /* --- bandwidth (validated before any resource is started) --- */
    if(s->params.expstr_fast && s->params.expstr_best) {
        fprintf(stderr, "expstr_fast and expstr_best are mutually exclusive\n");
        goto fail;
    }
    if(s->params.bwcode < -2 || s->params.bwcode > A52_MAX_BWCODE) {
        fprintf(stderr, "invalid bandwidth code\n");
        goto fail;
    }
    if(ctx->params.bwcode < 0) {
        int cutoff = ((last_quality-120) * 120) + 4000;
        ctx->fixed_bwcode = ((cutoff * 512 / ctx->sample_rate) - 73) / 3;
        if(ctx->params.bwcode == -2) {
            if(ctx->params.min_bwcode < 0 ||
                   ctx->params.min_bwcode > A52_MAX_BWCODE ||
                   ctx->params.max_bwcode < 0 ||
                   ctx->params.max_bwcode > A52_MAX_BWCODE ||
               ctx->params.min_bwcode > ctx->params.max_bwcode) {
                fprintf(stderr, "invalid min/max bandwidth code\n");
                goto fail;
            }
            if(ctx->params.encoding_mode == AFTEN_ENC_MODE_VBR) {
                fprintf(stderr, "variable bandwidth mode cannot be used with variable bitrate mode\n");
                goto fail;
            }
        }
        ctx->fixed_bwcode = CLIP(ctx->fixed_bwcode, ctx->params.min_bwcode,
                                 ctx->params.max_bwcode);
    } else {
        ctx->fixed_bwcode = ctx->params.bwcode;
    }

    aften_init_globals();
    a52_window_select(ctx);
    exponent_select(ctx);

    /* --- filters (may fail; still no threads running) --- */
    if(ctx->params.use_block_switching) {
        for(i=0; i<ctx->n_all_channels; i++) {
            ctx->bs_filter[i].type = FILTER_TYPE_HIGHPASS;
            ctx->bs_filter[i].cascaded = 1;
            ctx->bs_filter[i].cutoff = 8000;
            ctx->bs_filter[i].samplerate = (FLOAT)ctx->sample_rate;
            if(filter_init(&ctx->bs_filter[i], FILTER_ID_BIQUAD_I)) {
                fprintf(stderr, "error initializing transient-detect filter\n");
                goto fail;
            }
        }
    }
    if(ctx->params.use_dc_filter) {
        for(i=0; i<ctx->n_all_channels; i++) {
            ctx->dc_filter[i].type = FILTER_TYPE_HIGHPASS;
            ctx->dc_filter[i].cascaded = 0;
            ctx->dc_filter[i].cutoff = 3;
            ctx->dc_filter[i].samplerate = (FLOAT)ctx->sample_rate;
            if(filter_init(&ctx->dc_filter[i], FILTER_ID_ONEPOLE)) {
                fprintf(stderr, "error initializing dc filter\n");
                goto fail;
            }
        }
    }
    if(ctx->params.use_bw_filter) {
        int cutoff;
        if(ctx->params.bwcode == -2) {
            fprintf(stderr, "cannot use bandwidth filter with variable bandwidth\n");
            goto fail;
        }
        cutoff = (((ctx->fixed_bwcode * 3) + 73) * ctx->sample_rate) / 512;
        if(cutoff < 4000) {
            ctx->params.use_bw_filter = 0;
        } else {
            for(i=0; i<ctx->n_channels; i++) {
const int use_fir = ctx->params.bw_filter_fir_taps > 0;
                const int order1 =
                    (ctx->params.bw_filter_order == 1);
ctx->bw_filter[i].type = FILTER_TYPE_LOWPASS;
/* FIR is linear-phase and single-stage: cascading it would double
 * the group delay without improving the stopband. */
ctx->bw_filter[i].cascaded = (use_fir || order1) ? 0 : 1;
ctx->bw_filter[i].cutoff = (FLOAT)cutoff;
ctx->bw_filter[i].samplerate = (FLOAT)ctx->sample_rate;
ctx->bw_filter[i].taps = use_fir ? ctx->params.bw_filter_fir_taps : 0;
            const enum FilterID bw_id =
                    use_fir ? FILTER_ID_FIR
                  : order1  ? FILTER_ID_ONEPOLE
                  : (ctx->params.bw_filter_df == 1)
                    ? FILTER_ID_BUTTERWORTH_I
                    : FILTER_ID_BUTTERWORTH_II;
            if(filter_init(&ctx->bw_filter[i], bw_id)) {
                    fprintf(stderr, "error initializing bandwidth filter\n");
                    goto fail;
                }
            }
        }
    }
    if(ctx->params.use_hum_filter) {
if(ctx->params.hum_filter_hz < 20 ||
   ctx->params.hum_filter_hz > ctx->sample_rate / 2) {
            fprintf(stderr, "invalid hum filter frequency\n");
            goto fail;
        }
        if(ctx->params.hum_filter_width < 0 ||
           ctx->params.hum_filter_width > ctx->sample_rate / 2) {
            fprintf(stderr, "invalid hum filter width\n");
            goto fail;
        }
for(i=0; i<ctx->n_all_channels; i++) {
ctx->hum_filter[i].type       = FILTER_TYPE_BANDSTOP;
ctx->hum_filter[i].cascaded   = 0;
ctx->hum_filter[i].cutoff     = (FLOAT)ctx->params.hum_filter_hz;
ctx->hum_filter[i].cutoff2    =
            (ctx->params.hum_filter_width > 0)
            ? (FLOAT)ctx->params.hum_filter_width
            : FCONST(8.0);
ctx->hum_filter[i].samplerate = (FLOAT)ctx->sample_rate;
if(filter_init(&ctx->hum_filter[i], FILTER_ID_BIQUAD_II)) {
fprintf(stderr, "error initializing hum filter\n");
goto fail;
}
}
}
if(ctx->params.use_lfe_filter) {
        if(!ctx->lfe) {
            fprintf(stderr, "cannot use lfe filter. no lfe channel\n");
            goto fail;
        }
        ctx->lfe_filter.type = FILTER_TYPE_LOWPASS;
        ctx->lfe_filter.cascaded = 1;
        ctx->lfe_filter.cutoff = 120;
        ctx->lfe_filter.samplerate = (FLOAT)ctx->sample_rate;
        if(filter_init(&ctx->lfe_filter, FILTER_ID_BUTTERWORTH_II)) {
            fprintf(stderr, "error initializing lfe filter\n");
            goto fail;
        }
    }

    /* Diagnostics: surface the installed bandwidth filter family so the
* --bw-filter-* selection is observable without a debugger. */
if(ctx->verbose && ctx->params.use_bw_filter)
fprintf(stderr, "  bandwidth filter: %s\n",
filter_name(&ctx->bw_filter[0]));
/* --- worker threads: the very last step --- */
    n_threads = (s->system.n_threads > 0) ? s->system.n_threads : get_ncpus();
    n_threads = MIN(n_threads, MAX_NUM_THREADS);
    if(n_threads < 1) n_threads = 1;
#ifdef NO_THREADS
    /* No thread backend: A52Context has no sync primitives and
     * threaded_encode() does not exist. Force the serial path
     * instead of pretending a worker was created. */
    n_threads = 1;
#endif

    tctx = calloc(sizeof(A52ThreadContext), n_threads);
    if(!tctx) {
        fprintf(stderr, "error allocating thread contexts\n");
        goto fail;
    }
    ctx->tctx = tctx;

    for (j=0; j<n_threads; ++j) {
        A52ThreadContext *cur_tctx = &ctx->tctx[j];
        cur_tctx->ctx = ctx;
        cur_tctx->thread_num = j;
        select_mdct_thread(cur_tctx);
        if(!cur_tctx->mdct_tctx_512.buffer ||
           !cur_tctx->mdct_tctx_512.buffer1 ||
           !cur_tctx->mdct_tctx_256.buffer ||
           !cur_tctx->mdct_tctx_256.buffer1 ||
           !cur_tctx->frame.blocks[0].input_samples[0]) {
            fprintf(stderr, "error allocating MDCT thread buffers\n");
            ctx->n_threads = j + 1;  /* close() frees initialised slots */
            goto fail;
        }
        cur_tctx->bit_cnt = 0;
        cur_tctx->sample_cnt = 0;
        cur_tctx->last_quality = last_quality;
    }

    /* The sync primitives and the worker loop only exist when
     * a thread backend is compiled in (see threading.h).
     * Without one, n_threads is clamped to 1 above. */
    #ifndef NO_THREADS
    if (n_threads > 1) {
        posix_mutex_init(&ctx->ts.samples_mutex);
        windows_cs_init(&ctx->ts.samples_cs);
        ctx->ts.shutdown = 0;
        ctx->ts.ts_global_ready = 1;
        for (j=0; j<n_threads; ++j) {
            A52ThreadContext *cur_tctx = &ctx->tctx[j];
            cur_tctx->state = START;
            posix_cond_init(&cur_tctx->ts.enter_cond);
            posix_cond_init(&cur_tctx->ts.confirm_cond);
            posix_cond_init(&cur_tctx->ts.samples_cond);
            posix_mutex_init(&cur_tctx->ts.enter_mutex);
            posix_mutex_init(&cur_tctx->ts.confirm_mutex);
            windows_event_init(&cur_tctx->ts.ready_event);
            windows_event_init(&cur_tctx->ts.enter_event);
            windows_event_init(&cur_tctx->ts.samples_event);
            if (!cur_tctx->ts.ready_event ||
                !cur_tctx->ts.enter_event ||
                !cur_tctx->ts.samples_event) {
                fprintf(stderr, "event creation failed\n");
                /* ts_ready ещё 0, поэтому aften_encode_close() пропустит
                 * этот слот. Раскручиваем всё, что уже создано, иначе
                 * течёт и HANDLE первого события, и pthread-объекты. */
                windows_event_destroy(&cur_tctx->ts.samples_event);
                windows_event_destroy(&cur_tctx->ts.enter_event);
                windows_event_destroy(&cur_tctx->ts.ready_event);
                posix_mutex_destroy(&cur_tctx->ts.confirm_mutex);
                posix_mutex_destroy(&cur_tctx->ts.enter_mutex);
                posix_cond_destroy(&cur_tctx->ts.samples_cond);
                posix_cond_destroy(&cur_tctx->ts.confirm_cond);
                posix_cond_destroy(&cur_tctx->ts.enter_cond);
                ctx->n_threads = n_threads;
                goto fail;
            }
            cur_tctx->ts_ready = 1;
            posix_mutex_lock(&cur_tctx->ts.enter_mutex);
            if (thread_create(&cur_tctx->ts.thread, threaded_encode, cur_tctx) != 0) {
                posix_mutex_unlock(&cur_tctx->ts.enter_mutex);
                fprintf(stderr, "error creating encoder thread\n");
                ctx->n_threads = n_threads;  /* close() joins started ones */
                goto fail;
            }
            cur_tctx->thread_started = 1;
            posix_cond_wait(&cur_tctx->ts.enter_cond, &cur_tctx->ts.enter_mutex);
            posix_mutex_unlock(&cur_tctx->ts.enter_mutex);
        }
        for (j=0; j<n_threads; ++j) {
#ifdef HAVE_POSIX_THREADS
            ctx->tctx[j].ts.next_samples_cond = &ctx->tctx[(j + 1) % n_threads].ts.samples_cond;
#endif
#ifdef HAVE_WINDOWS_THREADS
            ctx->tctx[j].ts.next_samples_event = &ctx->tctx[(j + 1) % n_threads].ts.samples_event;
#endif
        }
    }
    #endif /* !NO_THREADS */
    ctx->n_threads = n_threads;
    s->system.n_threads = n_threads;
    return 0;

fail:
    aften_encode_close(s);
    return -1;
}

static int
frame_init(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *block;
    int blk, bnd, ch;

    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block = &frame->blocks[blk];
        block->block_num = blk;
        block->rematstr = 0;
        if(blk == 0) {
            block->rematstr = 1;
            for(bnd=0; bnd<4; bnd++) {
                block->rematflg[bnd] = 0;
            }
        }
        for(ch=0; ch<ctx->n_channels; ch++) {
            block->blksw[ch] = 0;
            block->dithflag[ch] = 1;

            // input_samples will be null if context is not initialized
            if(block->input_samples[ch] == NULL) {
                return -1;
            }
        }
    }

    if(ctx->params.encoding_mode == AFTEN_ENC_MODE_CBR) {
        frame->bit_rate = ctx->target_bitrate;
        frame->frmsizecod = ctx->frmsizecod;
        frame->frame_size_min = frame->bit_rate * 96000 / ctx->sample_rate;
        frame->frame_size = frame->frame_size_min;
    }

    if(ctx->params.bwcode == -2) {
        frame->bwcode = A52_MAX_BWCODE;
    } else {
        frame->bwcode = ctx->fixed_bwcode;
    }
    for(ch=0; ch<ctx->n_channels; ch++) {
        frame->ncoefs[ch] = (frame->bwcode * 3) + 73;
    }
    if(ctx->lfe) {
        frame->ncoefs[ctx->lfe_channel] = 7;
    }

    frame->frame_bits = 0;
    frame->exp_bits = 0;
    frame->mant_bits = 0;

    // default bit allocation params
    frame->sdecaycod = 2;
    frame->fdecaycod = 1;
    frame->sgaincod = 1;
    frame->dbkneecod = 2;
    frame->floorcod = 7;
    frame->fgaincod = 4;

    return 0;
}

/* Program info word (dialnorm..roomtyp) is emitted once per program;
* dual mono writes it a second time. One implementation keeps both call
* sites bit-identical by construction. */
static void
write_program_info(BitWriter *bw, int dialnorm, int langcode, int langcod,
int audprodie, int mixlevel, int roomtyp)
{
bitwriter_writebits(bw, 5, dialnorm);
bitwriter_writebit(bw, 0); /* no compression control word */
bitwriter_writebit(bw, langcode);
if(langcode)
bitwriter_writebits(bw, 8, langcod);
bitwriter_writebit(bw, audprodie);
if(audprodie) {
bitwriter_writebits(bw, 5, mixlevel);
bitwriter_writebits(bw, 2, roomtyp);
}
}
/* output the A52 frame header */
static void
output_frame_header(A52ThreadContext *tctx, uint8_t *frame_buffer)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *f = &tctx->frame;
    BitWriter *bw = &tctx->bw;
    int frmsizecod = f->frmsizecod+(f->frame_size-f->frame_size_min);

    bitwriter_init(bw, frame_buffer, (int)(f->frame_size << 1));

    bitwriter_writebits(bw, 16, AC3SYNCER_AC3_SYNCWORD); /* frame header */
    bitwriter_writebits(bw, 16, 0); /* crc1: will be filled later */
    bitwriter_writebits(bw, 2, ctx->fscod);
    bitwriter_writebits(bw, 6, frmsizecod);
    bitwriter_writebits(bw, 5, ctx->bsid);
    bitwriter_writebits(bw, 3, ctx->bsmod);
    bitwriter_writebits(bw, 3, ctx->acmod);
    if((ctx->acmod & 0x01) && (ctx->acmod != A52_ACMOD_MONO))
        bitwriter_writebits(bw, 2, ctx->meta.cmixlev);
    if(ctx->acmod & 0x04)
        bitwriter_writebits(bw, 2, ctx->meta.surmixlev);
    if(ctx->acmod == A52_ACMOD_STEREO)
        bitwriter_writebits(bw, 2, ctx->meta.dsurmod);
    bitwriter_writebit(bw, ctx->lfe);
    write_program_info(bw, ctx->meta.dialnorm, ctx->meta.langcode,
ctx->meta.langcod, ctx->meta.audprodie,
ctx->meta.mixlevel, ctx->meta.roomtyp);
    if(ctx->acmod == A52_ACMOD_DUAL_MONO) {
        write_program_info(bw, ctx->meta.dialnorm2, ctx->meta.langcode2,
ctx->meta.langcod2, ctx->meta.audprodie2,
ctx->meta.mixlevel2, ctx->meta.roomtyp2);
    }
    bitwriter_writebit(bw, ctx->meta.copyrightb);
    bitwriter_writebit(bw, ctx->meta.origbs);
    if(ctx->bsid == 6) {
        // alternate bit stream syntax
        bitwriter_writebit(bw, ctx->meta.xbsi1e);
        if(ctx->meta.xbsi1e) {
            bitwriter_writebits(bw, 2, ctx->meta.dmixmod);
            bitwriter_writebits(bw, 3, ctx->meta.ltrtcmixlev);
            bitwriter_writebits(bw, 3, ctx->meta.ltrtsmixlev);
            bitwriter_writebits(bw, 3, ctx->meta.lorocmixlev);
            bitwriter_writebits(bw, 3, ctx->meta.lorosmixlev);
        }
        bitwriter_writebit(bw, ctx->meta.xbsi2e);
        if(ctx->meta.xbsi2e) {
            bitwriter_writebits(bw, 2, ctx->meta.dsurexmod);
            bitwriter_writebits(bw, 2, ctx->meta.dheadphonmod);
            bitwriter_writebit(bw, ctx->meta.adconvtyp);
            bitwriter_writebits(bw, 9, 0);
        }
    } else {
        bitwriter_writebit(bw, 0); // timecod1e
        bitwriter_writebit(bw, 0); // timecod2e
    }
    bitwriter_writebit(bw, 0); /* no addtional bit stream info */
}

/* symmetric quantization on 'levels' levels */
#define sym_quant(c, e, levels) \
    ((((((levels) * (c)) >> (24-(e))) + 1) >> 1) + ((levels) >> 1))

/* asymmetric quantization on 2^qbits levels */
static inline int
asym_quant(int c, int e, int qbits)
{
    int lshift, m, v;

    lshift = e + (qbits-1) - 24;
    if(lshift >= 0) v = (int)((unsigned)c << lshift); /* C99: left shift of negative is UB */
    else v = c >> (-lshift);

    m = (1 << (qbits-1));
    v = CLIP(v, -m, m-1);

    return v & ((1 << qbits)-1);
}

static void
quant_mant_ch(FLOAT *mdct_coef, uint8_t *exp, uint8_t *bap, uint16_t *qmant,
              int ncoefs, uint16_t *qmant_ptr[3], int mant_cnt[3])
{
    int i, c, e, b, v;

    for(i=0; i<ncoefs; i++) {
        c = (int)(mdct_coef[i] * (1 << 24));
        e = exp[i];
        b = bap[i];
        switch(b) {
            case 0:
                v = 0;
                break;
            case 1:
                v = sym_quant(c, e, 3);
                if(mant_cnt[0] == 0) {
                    qmant_ptr[0] = &qmant[i];
                    v = 9 * v;
                } else if(mant_cnt[0] == 1) {
                    *qmant_ptr[0] += 3 * v;
                    v = 128;
                } else {
                    *qmant_ptr[0] += v;
                    v = 128;
                }
                mant_cnt[0] = (mant_cnt[0] + 1) % 3;
                break;
            case 2:
                v = sym_quant(c, e, 5);
                if(mant_cnt[1] == 0) {
                    qmant_ptr[1] = &qmant[i];
                    v = 25 * v;
                } else if(mant_cnt[1] == 1) {
                    *qmant_ptr[1] += 5 * v;
                    v = 128;
                } else {
                    *qmant_ptr[1] += v;
                    v = 128;
                }
                mant_cnt[1] = (mant_cnt[1] + 1) % 3;
                break;
            case 3:
                v = sym_quant(c, e, 7);
                break;
            case 4:
                v = sym_quant(c, e, 11);
                if(mant_cnt[2]== 0) {
                    qmant_ptr[2] = &qmant[i];
                    v = 11 * v;
                } else {
                    *qmant_ptr[2] += v;
                    v = 128;
                }
                mant_cnt[2] = (mant_cnt[2] + 1) % 2;
                break;
            case 5:
                v = sym_quant(c, e, 15);
                break;
            case 14:
                v = asym_quant(c, e, 14);
                break;
            case 15:
                v = asym_quant(c, e, 16);
                break;
            default:
                v = asym_quant(c, e, b - 1);
        }
        qmant[i] = v;
    }
}

static void
quantize_mantissas(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *block;
    uint16_t *qmant_ptr[3];
    int blk, ch;
    int mant_cnt[3];

    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block = &frame->blocks[blk];
        mant_cnt[0] = mant_cnt[1] = mant_cnt[2] = 0;
        qmant_ptr[0] = qmant_ptr[1] = qmant_ptr[2] = NULL;
        for(ch=0; ch<ctx->n_all_channels; ch++) {
            quant_mant_ch(block->mdct_coef[ch], block->exp[ch], block->bap[ch],
                          block->qmant[ch], frame->ncoefs[ch], qmant_ptr,
                          mant_cnt);
        }
    }
}

/* Output each audio block. */
static void
output_audio_blocks(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *block;
    BitWriter *bw;
    int blk, ch, i, baie, rbnd;

    bw = &tctx->bw;
    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block = &frame->blocks[blk];
        for(ch=0; ch<ctx->n_channels; ch++) {
            bitwriter_writebit(bw, block->blksw[ch]);
        }
        for(ch=0; ch<ctx->n_channels; ch++) {
            bitwriter_writebit(bw, block->dithflag[ch]);
        }
        if(ctx->params.dynrng_profile == DYNRNG_PROFILE_NONE) {
            bitwriter_writebit(bw, 0); // no dynamic range
            if(ctx->acmod == A52_ACMOD_DUAL_MONO) {
                bitwriter_writebit(bw, 0); // no dynamic range 2
            }
        } else {
            bitwriter_writebit(bw, 1);
            bitwriter_writebits(bw, 8, block->dynrng);
            if(ctx->acmod == A52_ACMOD_DUAL_MONO) {
                bitwriter_writebit(bw, 1);
                bitwriter_writebits(bw, 8, block->dynrng);
            }
        }
        if(block->block_num == 0) {
            // must define coupling strategy in block 0
            bitwriter_writebit(bw, 1); // new coupling strategy
            bitwriter_writebit(bw, 0); // no coupling in use
        } else {
            bitwriter_writebit(bw, 0); // no new coupling strategy
        }

        if(ctx->acmod == A52_ACMOD_STEREO) {
            bitwriter_writebit(bw, block->rematstr);
            if(block->rematstr) {
                for(rbnd=0; rbnd<4; rbnd++) {
                    bitwriter_writebit(bw, block->rematflg[rbnd]);
                }
            }
        }

        // exponent strategy
        for(ch=0; ch<ctx->n_channels; ch++) {
            bitwriter_writebits(bw, 2, block->exp_strategy[ch]);
        }

        if(ctx->lfe) {
            bitwriter_writebit(bw, block->exp_strategy[ctx->lfe_channel]);
        }

        for(ch=0; ch<ctx->n_channels; ch++) {
            if(block->exp_strategy[ch] != EXP_REUSE)
                bitwriter_writebits(bw, 6, frame->bwcode);
        }

        // exponents
        for(ch=0; ch<ctx->n_all_channels; ch++) {
            if(block->exp_strategy[ch] != EXP_REUSE) {
                // first exponent
                bitwriter_writebits(bw, 4, block->grp_exp[ch][0]);

                // delta-encoded exponent groups
                for(i=1; i<=block->nexpgrps[ch]; i++) {
                    bitwriter_writebits(bw, 7, block->grp_exp[ch][i]);
                }

                // gain range info
                if(ch != ctx->lfe_channel) {
                    bitwriter_writebits(bw, 2, 0);
                }
            }
        }

        // bit allocation info
        baie = (block->block_num == 0);
        bitwriter_writebit(bw, baie);
        if(baie) {
            bitwriter_writebits(bw, 2, frame->sdecaycod);
            bitwriter_writebits(bw, 2, frame->fdecaycod);
            bitwriter_writebits(bw, 2, frame->sgaincod);
            bitwriter_writebits(bw, 2, frame->dbkneecod);
            bitwriter_writebits(bw, 3, frame->floorcod);
        }

        // snr offset
        bitwriter_writebit(bw, baie);
        if(baie) {
            bitwriter_writebits(bw, 6, frame->csnroffst);
            for(ch=0; ch<ctx->n_all_channels; ch++) {
                bitwriter_writebits(bw, 4, frame->fsnroffst);
                bitwriter_writebits(bw, 3, frame->fgaincod);
            }
        }

        bitwriter_writebit(bw, 0); // no delta bit allocation
        bitwriter_writebit(bw, 0); // no data to skip

        // mantissas
        for(ch=0; ch<ctx->n_all_channels; ch++) {
            int b, q;
            for(i=0; i<frame->ncoefs[ch]; i++) {
                q = block->qmant[ch][i];
                b = block->bap[ch][i];
                switch(b) {
                    case 0:  break;
                    case 1:  if(q != 128) bitwriter_writebits(bw, 5, q);
                             break;
                    case 2:  if(q != 128) bitwriter_writebits(bw, 7, q);
                             break;
                    case 3:  bitwriter_writebits(bw, 3, q);
                             break;
                    case 4:  if(q != 128) bitwriter_writebits(bw, 7, q);
                             break;
                    case 14: bitwriter_writebits(bw, 14, q);
                             break;
                    case 15: bitwriter_writebits(bw, 16, q);
                             break;
                    default: bitwriter_writebits(bw, b - 1, q);
                }
            }
        }
    }
}

static int
output_frame_end(A52ThreadContext *tctx)
{
    uint8_t *frame;
    int fs, fs58, n, crc1, crc2, bitcount;

    fs = tctx->frame.frame_size;
    // align to 8 bits
    bitwriter_flushbits(&tctx->bw);

    /* BitWriter eof means truncated frame; report it. */
    if(tctx->bw.eof) {
        fprintf(stderr, "frame buffer exhausted before end of frame\n");
        return -1;
    }

    // add zero bytes to reach the frame size
    frame = tctx->bw.buffer;
    bitcount = bitwriter_bitcount(&tctx->bw);
    n = (fs << 1) - 2 - (bitcount >> 3);
    if(n < 0) {
        fprintf(stderr, "data size exceeds frame size (frame=%d data=%d)\n",
                (fs << 1) - 2, bitcount >> 3);
        return -1;
    }
    if(n > 0) memset(&tctx->bw.buffer[bitcount>>3], 0, n);

    // compute crc1 for 1st 5/8 of frame
    fs58 = (fs >> 1) + (fs >> 3);
    crc1 = calc_crc16(&frame[4], (fs58<<1)-4);
    crc1 = crc16_zero(crc1, (fs58<<1)-2);
    frame[2] = crc1 >> 8;
    frame[3] = crc1;
    // double-check
    crc1 = calc_crc16(&frame[2], (fs58<<1)-2);
    if(crc1 != 0 && tctx->ctx->verbose)
        fprintf(stderr, "CRC ERROR\n");

    // compute crc2 for final 3/8 of frame
    crc2 = calc_crc16(&frame[fs58<<1], ((fs - fs58) << 1) - 2);
    frame[(fs<<1)-2] = crc2 >> 8;
    frame[(fs<<1)-1] = crc2;

    return (fs << 1);
}

static int
copy_samples(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    FLOAT buffer[A52_SAMPLES_PER_FRAME];
    FLOAT *in_audio;
    FLOAT *out_audio;
    FLOAT *temp;
    int ch, blk;
#define SWAP_BUFFERS temp=in_audio;in_audio=out_audio;out_audio=temp;

#ifndef NO_THREADS
    if (ctx->n_threads > 1) {
        posix_mutex_lock(&ctx->ts.samples_mutex);

        windows_cs_enter(&ctx->ts.samples_cs);

        while (ctx->ts.samples_thread_num != tctx->thread_num && !ctx->ts.shutdown) {
            posix_cond_wait(&tctx->ts.samples_cond, &ctx->ts.samples_mutex);
            windows_cs_leave(&ctx->ts.samples_cs);
            windows_event_wait(&tctx->ts.samples_event);
            windows_cs_enter(&ctx->ts.samples_cs);
        }
        // Auto-reset events self-consume on wait; the predicate is re-checked under
// samples_cs, so an explicit ResetEvent here is redundant.
if (ctx->ts.shutdown) {
            posix_mutex_unlock(&ctx->ts.samples_mutex);
            windows_cs_leave(&ctx->ts.samples_cs);
            return -1;   /* teardown: do not encode a stale frame */
        }
    }
#endif
    for(ch=0; ch<ctx->n_all_channels; ch++) {
        out_audio = buffer;
        in_audio = frame->input_audio[ch];
        // DC-removal high-pass filter
        if(ctx->params.use_dc_filter) {
            filter_run(&ctx->dc_filter[ch], out_audio, in_audio,
                       A52_SAMPLES_PER_FRAME);
            SWAP_BUFFERS
        }
        if(ctx->params.use_hum_filter) {
filter_run(&ctx->hum_filter[ch], out_audio, in_audio,
           A52_SAMPLES_PER_FRAME);
SWAP_BUFFERS
}
if (ch < ctx->n_channels) {
            // channel bandwidth filter
            if(ctx->params.use_bw_filter) {
                filter_run(&ctx->bw_filter[ch], out_audio, in_audio,
                           A52_SAMPLES_PER_FRAME);
                SWAP_BUFFERS
            }
            // block-switching high-pass filter
            if(ctx->params.use_block_switching) {
                filter_run(&ctx->bs_filter[ch], out_audio, in_audio,
                           A52_SAMPLES_PER_FRAME);
                memcpy(frame->blocks[0].transient_samples[ch],
                       ctx->last_transient_samples[ch], 256 * sizeof(FLOAT));
                memcpy(&frame->blocks[0].transient_samples[ch][256], out_audio,
                       256 * sizeof(FLOAT));
                for(blk=1; blk<A52_NUM_BLOCKS; blk++) {
                    memcpy(frame->blocks[blk].transient_samples[ch],
                           &out_audio[256*(blk-1)], 512 * sizeof(FLOAT));
                }
                memcpy(ctx->last_transient_samples[ch],
                       &out_audio[256*5], 256 * sizeof(FLOAT));
            }
        } else {
            // LFE bandwidth low-pass filter
            if(ctx->params.use_lfe_filter) {
                assert(ch == ctx->lfe_channel);
                filter_run(&ctx->lfe_filter, out_audio, in_audio,
                           A52_SAMPLES_PER_FRAME);
                SWAP_BUFFERS
            }
        }

        memcpy(frame->blocks[0].input_samples[ch], ctx->last_samples[ch],
               256 * sizeof(FLOAT));
        memcpy(&frame->blocks[0].input_samples[ch][256], in_audio,
               256 * sizeof(FLOAT));
        for(blk=1; blk<A52_NUM_BLOCKS; blk++) {
            memcpy(frame->blocks[blk].input_samples[ch], &in_audio[256*(blk-1)],
                   512 * sizeof(FLOAT));
        }
        memcpy(ctx->last_samples[ch],
               &in_audio[256*5], 256 * sizeof(FLOAT));
    }
#ifndef NO_THREADS
    if (ctx->n_threads > 1) {
        ++ctx->ts.samples_thread_num;
        ctx->ts.samples_thread_num %= ctx->n_threads;

        posix_cond_signal(tctx->ts.next_samples_cond);
        posix_mutex_unlock(&ctx->ts.samples_mutex);

        windows_event_set(tctx->ts.next_samples_event);
        windows_cs_leave(&ctx->ts.samples_cs);
    }
#endif
#undef SWAP_BUFFERS
    return 0;
}

/* determines block length by detecting transients */
static int
detect_transient(FLOAT *in)
{
    FLOAT *xx = in;
    int i, j;
    FLOAT level1[2] = {0};
    FLOAT level2[4] = {0};
    FLOAT level3[8] = {0};
    FLOAT tmax = FCONST(100.0) / FCONST(32768.0);
    FLOAT t1 = FCONST(0.100);
    FLOAT t2 = FCONST(0.075);
    FLOAT t3 = FCONST(0.050);

    // level 1 (2 x 256)
    for(i=0; i<2; i++) {
        level1[i] = 0;
        for(j=0; j<256; j++) {
            level1[i] = MAX(AFT_FABS(xx[i*256+j]), level1[i]);
        }
        if(level1[i] < tmax) {
            return 0;
        }
        if((i > 0) && (level1[i] * t1 > level1[i-1])) {
            return 1;
        }
    }

    // level 2 (4 x 128)
    for(i=1; i<4; i++) {
        level2[i] = 0;
        for(j=0; j<128; j++) {
            level2[i] = MAX(AFT_FABS(xx[i*128+j]), level2[i]);
        }
        if((i > 1) && (level2[i] * t2 > level2[i-1])) {
            return 1;
        }
    }

    // level 3 (8 x 64)
    for(i=3; i<8; i++) {
        level3[i] = 0;
        for(j=0; j<64; j++) {
            level3[i] = MAX(AFT_FABS(xx[i*64+j]), level3[i]);
        }
        if((i > 3) && (level3[i] * t3 > level3[i-1])) {
            return 1;
        }
    }

    return 0;
}

static void
generate_coefs(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Block *block;
    void (*mdct_256)(struct A52ThreadContext *tctx, FLOAT *out, FLOAT *in) =
        ctx->mdct_ctx_256.mdct;
    void (*mdct_512)(struct A52ThreadContext *tctx, FLOAT *out, FLOAT *in) =
        ctx->mdct_ctx_512.mdct;
    int blk, ch, i;

    for(ch=0; ch<ctx->n_all_channels; ch++) {
        for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
            block = &tctx->frame.blocks[blk];
            if(ctx->params.use_block_switching) {
                block->blksw[ch] = detect_transient(block->transient_samples[ch]);
            } else {
                block->blksw[ch] = 0;
            }
            ctx->apply_a52_window(block->input_samples[ch]);
            if(block->blksw[ch]) {
                mdct_256(tctx, block->mdct_coef[ch], block->input_samples[ch]);
            } else {
                mdct_512(tctx, block->mdct_coef[ch], block->input_samples[ch]);
            }
            for(i=tctx->frame.ncoefs[ch]; i<256; i++) {
                block->mdct_coef[ch][i] = 0.0;
            }
        }
    }
}

static void
calc_rematrixing(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *block;
    FLOAT sum[4][4];
    FLOAT lt, rt, ctmp1, ctmp2;
    int blk, bnd, i;


    if(!ctx->params.use_rematrixing) {
        frame->blocks[0].rematstr = 1;
        for(bnd=0; bnd<4; bnd++) {
            frame->blocks[0].rematflg[bnd] = 0;
        }
        for(blk=1; blk<A52_NUM_BLOCKS; blk++) {
            frame->blocks[blk].rematstr = 0;
        }
        return;
    }

    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block = &frame->blocks[blk];

        block->rematstr = 0;
        if(blk == 0) block->rematstr = 1;

        for(bnd=0; bnd<4; bnd++) {
            block->rematflg[bnd] = 0;
            sum[bnd][0] = sum[bnd][1] = sum[bnd][2] = sum[bnd][3] = 0;
            for(i=rematbndtab[bnd][0]; i<=rematbndtab[bnd][1]; i++) {
                if(i == frame->ncoefs[0]) break;
                lt = block->mdct_coef[0][i];
                rt = block->mdct_coef[1][i];
                sum[bnd][0] += lt * lt;
                sum[bnd][1] += rt * rt;
                sum[bnd][2] += (lt + rt) * (lt + rt) / FCONST(4.0);
                sum[bnd][3] += (lt - rt) * (lt - rt) / FCONST(4.0);
            }
            if(sum[bnd][0]+sum[bnd][1] >= (sum[bnd][2]+sum[bnd][3])/FCONST(2.0)) {
                block->rematflg[bnd] = 1;
                for(i=rematbndtab[bnd][0]; i<=rematbndtab[bnd][1]; i++) {
                    if(i == frame->ncoefs[0]) break;
                    ctmp1 = block->mdct_coef[0][i] * FCONST(0.5);
                    ctmp2 = block->mdct_coef[1][i] * FCONST(0.5);
                    block->mdct_coef[0][i] = ctmp1 + ctmp2;
                    block->mdct_coef[1][i] = ctmp1 - ctmp2;
                }
            }
            if(blk != 0 && block->rematstr == 0 &&
                    block->rematflg[bnd] != frame->blocks[blk-1].rematflg[bnd]) {
                block->rematstr = 1;
            }
        }
    }
}

/** Adjust for fractional frame sizes in CBR mode */
static void
adjust_frame_size(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *f = &tctx->frame;
    uint32_t kbps = f->bit_rate * 1000;
    uint32_t srate = ctx->sample_rate;
    int add;

    while(tctx->bit_cnt >= kbps && tctx->sample_cnt >= srate) {
        tctx->bit_cnt -= kbps;
        tctx->sample_cnt -= srate;
    }
    add = !!((uint64_t)tctx->bit_cnt * srate < (uint64_t)tctx->sample_cnt * kbps);
    f->frame_size = f->frame_size_min + add;
}

static void
compute_dither_strategy(A52ThreadContext *tctx)
{
    A52Block *block0;
    A52Block *block1;
    int channels = tctx->ctx->n_channels;
    int blk, ch;

    block0 = NULL;
    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block1 = &tctx->frame.blocks[blk];
        for(ch=0; ch<channels; ch++) {
            if(block1->blksw[ch] || ((blk>0) && block0->blksw[ch])) {
                block1->dithflag[ch] = 0;
            } else {
                block1->dithflag[ch] = 1;
            }
        }
        block0 = block1;
    }
}

static void
calculate_dynrng(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Block *block;
    int blk;

    if(ctx->params.dynrng_profile == DYNRNG_PROFILE_NONE)
        return;

    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block = &tctx->frame.blocks[blk];
        block->dynrng = calculate_block_dynrng(block->input_samples,
                                               ctx->n_all_channels,
                                               -ctx->meta.dialnorm,
                                               ctx->params.dynrng_profile);
    }
}

static int
encode_frame(A52ThreadContext *tctx, uint8_t *frame_buffer)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;

    if(frame_init(tctx)) {
        fprintf(stderr, "Encoding has not properly initialized\n");
        return -1;
    }

    if (copy_samples(tctx)) {
        /* Teardown in progress: the ordering wait was released by
         * aften_encode_close(). Do not run MDCT / bit allocation on a
         * frame whose input was only partially refreshed. */
        tctx->framesize = 0;
        return -1;
    }
    calculate_dynrng(tctx);

    generate_coefs(tctx);

    compute_dither_strategy(tctx);

    if(ctx->acmod == A52_ACMOD_STEREO) {
        calc_rematrixing(tctx);
    }

    // variable bandwidth
    if(ctx->params.bwcode == -2) {
        // process exponents at full bandwidth
        ctx->process_exponents(tctx);
        // run bit allocation at q=240 to calculate bandwidth
        vbw_bit_allocation(tctx);
    }

    ctx->process_exponents(tctx);

    if(ctx->params.encoding_mode == AFTEN_ENC_MODE_CBR) {
        adjust_frame_size(tctx);
    }

    if(compute_bit_allocation(tctx)) {
        fprintf(stderr, "Error in bit allocation\n");
        tctx->framesize = 0;
        return -1;
    }

    quantize_mantissas(tctx);

    // increment counters
    tctx->bit_cnt += frame->frame_size * 16;
    tctx->sample_cnt += A52_SAMPLES_PER_FRAME;

    // update encoding status
    tctx->status.quality = frame->quality;
    tctx->status.bit_rate = frame->bit_rate;
    tctx->status.bwcode = frame->bwcode;

    output_frame_header(tctx, frame_buffer);
    output_audio_blocks(tctx);
    tctx->framesize = output_frame_end(tctx);

    return 0;
}

#ifndef NO_THREADS
static int
threaded_encode(void* vtctx)
{
    A52ThreadContext *tctx;


    tctx = vtctx;

    posix_mutex_lock(&tctx->ts.enter_mutex);
    posix_cond_signal(&tctx->ts.enter_cond);
    while(1) {
        posix_cond_wait(&tctx->ts.enter_cond, &tctx->ts.enter_mutex);
        posix_mutex_lock(&tctx->ts.confirm_mutex);
        posix_cond_signal(&tctx->ts.confirm_cond);
        posix_mutex_unlock(&tctx->ts.confirm_mutex);

        windows_event_set(&tctx->ts.ready_event);
        windows_event_wait(&tctx->ts.enter_event);
        /* end thread if nothing to encode */
        if (tctx->state == END) {
            tctx->framesize = 0;
            break;
        }
        if (tctx->state == ABORT) {
            tctx->framesize = -1;
            break;
        }
        if (encode_frame(tctx, tctx->frame_buffer))
            tctx->state = ABORT;
    }
    posix_mutex_unlock(&tctx->ts.enter_mutex);

    windows_event_set(&tctx->ts.ready_event);


    return 0;
}

static int
encode_frame_parallel(AftenContext *s, uint8_t *frame_buffer, const void *samples)
{
A52Context *ctx = s->private_context;
    if(ctx == NULL) {
        fprintf(stderr, "aften_encode_frame() called before aften_encode_init()\n");
        return -1;
    }
if(ctx->fatal) return -1;
/* Repeated drain after EOF must not re-wait a consumed ready_event. */
if(ctx->ts.drain_done) return 0;
int framesize = 0;

    int idle = 0;
    int idle_scanned = 0;
    do {
        A52ThreadContext *tctx = &ctx->tctx[ctx->ts.current_thread_num];

        idle = 0;
        posix_mutex_lock(&tctx->ts.enter_mutex);

        windows_event_wait(&tctx->ts.ready_event);

        if (tctx->state == ABORT || ctx->ts.threads_to_abort) {
            tctx->state = ABORT;
            framesize = -1; ctx->fatal = 1; if (!ctx->ts.threads_to_abort)
                ctx->ts.threads_to_abort = ctx->n_threads;
            --ctx->ts.threads_to_abort;
        } else {
            if (tctx->state == START) {
                /* A worker that never received samples holds no frame.
                 * During flush it must be retired and the ring walk
                 * continued: stopping here would drop every frame still
                 * buffered in the workers that were fed. */
                tctx->state = samples ? WORK : END;
                idle = !samples;
            } else {
                if(tctx->framesize > 0) {
                    framesize = tctx->framesize;
                    memcpy(frame_buffer, tctx->frame_buffer, framesize);
                   // update encoding status
                    s->status.quality   = tctx->status.quality;
                    s->status.bit_rate  = tctx->status.bit_rate;
                    s->status.bwcode    = tctx->status.bwcode;
                } else {
                    posix_mutex_unlock(&tctx->ts.enter_mutex);
                    goto end;
                }
            }
            if(!samples)
                tctx->state = END;
            else
                // convert sample format and de-interleave channels
                ctx->fmt_convert_from_src(tctx->frame.input_audio, samples,
                                          ctx->n_all_channels,
                                          A52_SAMPLES_PER_FRAME);
        }
        posix_mutex_lock(&tctx->ts.confirm_mutex);
        posix_cond_signal(&tctx->ts.enter_cond);
        posix_mutex_unlock(&tctx->ts.enter_mutex);
        posix_cond_wait(&tctx->ts.confirm_cond, &tctx->ts.confirm_mutex);
        posix_mutex_unlock(&tctx->ts.confirm_mutex);

        windows_event_set(&tctx->ts.enter_event);
end:
        ++ctx->ts.current_thread_num;
        ctx->ts.current_thread_num %= ctx->n_threads;
        if (idle) {
/* Bounded ring walk: at most n_threads iterations retire never-fed
 * workers; the extra wakeups are O(n_threads), not a spin. */
            if (++idle_scanned >= ctx->n_threads)
                break;
        } else {
            idle_scanned = 0;
        }
} while (ctx->ts.threads_to_abort || idle);
if (!samples && framesize == 0) ctx->ts.drain_done = 1;
return framesize;
}
#endif

int
aften_encode_frame(AftenContext *s, uint8_t *frame_buffer, const void *samples)
{
    A52Context *ctx;
    A52ThreadContext *tctx;
    A52Frame *frame;

    if(s == NULL || frame_buffer == NULL) {
        fprintf(stderr, "One or more NULL parameters passed to aften_encode_frame\n");
        return -1;
    }
    ctx = s->private_context;
    if(ctx == NULL) {
        fprintf(stderr, "aften_encode_frame() called before aften_encode_init()\n");
        return -1;
    }
if(ctx->fatal) return -1;
#ifndef NO_THREADS
if (ctx->n_threads > 1)
return encode_frame_parallel(s, frame_buffer, samples);
#endif
    if (!samples)
        return 0;

    tctx = ctx->tctx;
    frame = &tctx->frame;

    ctx->fmt_convert_from_src(frame->input_audio, samples, ctx->n_all_channels,
                              A52_SAMPLES_PER_FRAME);

    if (encode_frame(tctx, frame_buffer) != 0) {
ctx->fatal = 1;
tctx->framesize = -1;
        return -1;
    }
    s->status.quality   = tctx->status.quality;
    s->status.bit_rate  = tctx->status.bit_rate;
    s->status.bwcode    = tctx->status.bwcode;

    return tctx->framesize;
}

void
aften_encode_close(AftenContext *s)
{
    A52Context *ctx;
    int i;

    if(s == NULL || s->private_context == NULL)
        return;
    ctx = s->private_context;

#ifndef NO_THREADS
    if (ctx->tctx && ctx->n_threads > 1
        && ctx->ts.ts_global_ready) {
        /* Publish shutdown UNDER the same lock copy_samples() reads it
         * with: volatile is not an atomic, so a store outside the lock is
         * a data race even though the mutex hand-off happens to make it
         * visible on common hardware.
         * Release the ordering condition BEFORE taking enter_mutex: a
         * worker in copy_samples() holds enter_mutex while waiting on
         * samples_cond, so the reverse order deadlocks. */
        posix_mutex_lock(&ctx->ts.samples_mutex);
        windows_cs_enter(&ctx->ts.samples_cs);
        ctx->ts.shutdown = 1;
        for (i = 0; i < ctx->n_threads; ++i) {
            A52ThreadContext *t = &ctx->tctx[i];
            if (!t->ts_ready) continue;
            posix_cond_broadcast(&t->ts.samples_cond);
            windows_event_set(&t->ts.samples_event);
        }
        windows_cs_leave(&ctx->ts.samples_cs);
        posix_mutex_unlock(&ctx->ts.samples_mutex);

        for (i = 0; i < ctx->n_threads; ++i) {
            A52ThreadContext *t = &ctx->tctx[i];
            if (!t->ts_ready) continue;
            posix_mutex_lock(&t->ts.enter_mutex);
            t->state = ABORT;
            posix_cond_signal(&t->ts.enter_cond);
            posix_mutex_unlock(&t->ts.enter_mutex);
            windows_event_set(&t->ts.enter_event);
        }
    }
    /* Workers read shared tables until they exit; joins precede teardown. */
    if (ctx->tctx) {
        for (i = 0; i < ctx->n_threads; ++i)
            if (ctx->tctx[i].thread_started)
                thread_join(ctx->tctx[i].ts.thread);
    }
#endif

    if (ctx->mdct_ctx_512.mdct_close)
        ctx->mdct_ctx_512.mdct_close(ctx);

    for (i = 0; i < ctx->n_all_channels; ++i) {
        filter_close(&ctx->bs_filter[i]);
        filter_close(&ctx->dc_filter[i]);
        filter_close(&ctx->bw_filter[i]);
        filter_close(&ctx->hum_filter[i]);
    }
    filter_close(&ctx->lfe_filter);

    if (ctx->tctx) {
        for (i = 0; i < ctx->n_threads; ++i) {
            A52ThreadContext *t = &ctx->tctx[i];
            if (t->mdct_tctx_512.mdct_thread_close)
                t->mdct_tctx_512.mdct_thread_close(t);
            if (t->ts_ready) {
                posix_cond_destroy(&t->ts.enter_cond);
                posix_cond_destroy(&t->ts.confirm_cond);
                posix_cond_destroy(&t->ts.samples_cond);
                posix_mutex_destroy(&t->ts.enter_mutex);
                posix_mutex_destroy(&t->ts.confirm_mutex);
                windows_event_destroy(&t->ts.ready_event);
                windows_event_destroy(&t->ts.enter_event);
                windows_event_destroy(&t->ts.samples_event);
            }
        }
        if (ctx->n_threads > 1 && ctx->ts.ts_global_ready) {
            posix_mutex_destroy(&ctx->ts.samples_mutex);
            windows_cs_destroy(&ctx->ts.samples_cs);
        }
        free(ctx->tctx);
        ctx->tctx = NULL;
    }

    free(ctx);
    s->private_context = NULL;
}