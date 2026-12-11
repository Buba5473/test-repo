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
 * @file filter.c
 * Audio filters
 */

#include "common.h"

#include <stdlib.h>
#include <string.h>

#include "filter.h"

typedef struct Filter {
    const char *name;
    enum FilterID id;
    int private_size;
    int (*init)(FilterContext *f);
    void (*filter)(FilterContext *f, FLOAT *out, FLOAT *in, int n);
    void (*close)(FilterContext *f);   /* optional per-family teardown */
} Filter;


typedef struct {
    FLOAT coefs[5];
    FLOAT state[2][5];
} BiquadContext;

/* Shared RBJ front-end: omega/alpha/cs/a0 for every biquad family.
* lp_hp uses q = 1 (alpha = sin(omega)/2); the band families pass Q. */
typedef struct { FLOAT alpha, cs, a0; } RbjSetup;
static RbjSetup
rbj_setup(FLOAT fc, FLOAT q)
{
RbjSetup s;
const FLOAT omega = FCONST(2.0) * AFT_PI * fc;
s.alpha = AFT_SIN(omega) / (FCONST(2.0) * q);
s.cs    = AFT_COS(omega);
s.a0    = FCONST(1.0) + s.alpha;
return s;
}
/* Low-pass and high-pass share the denominator; only the
* numerator term (1 -/+ cos) and the sign of b1 differ. */
static void
biquad_generate_lp_hp(BiquadContext *f, FLOAT fc, int highpass)
{
FLOAT term;
FLOAT a[3], b[3];
const RbjSetup r = rbj_setup(fc, FCONST(1.0));
a[0] =  r.a0;
a[1] = -FCONST(2.0) * r.cs;
a[2] =  FCONST(1.0) - r.alpha;
term = highpass ? (FCONST(1.0) + r.cs) : (FCONST(1.0) - r.cs);
    b[0] =  term / FCONST(2.0);
    b[1] =  highpass ? -term : term;
    b[2] =  term / FCONST(2.0);
    f->coefs[0] = b[0] / a[0];
    f->coefs[1] = b[1] / a[0];
    f->coefs[2] = b[2] / a[0];
    f->coefs[3] = a[1] / a[0];
    f->coefs[4] = a[2] / a[0];
}

/* RBJ biquads with a finite Q: band-pass, band-stop and all-pass.
 * Q is derived from the -3 dB width supplied in FilterContext.cutoff2. */
static void
biquad_generate_bandpass(BiquadContext *f, FLOAT fc, FLOAT q)
{
const RbjSetup r = rbj_setup(fc, q);
f->coefs[0] =  r.alpha / r.a0;
f->coefs[1] =  FCONST(0.0);
f->coefs[2] = -r.alpha / r.a0;
f->coefs[3] = (-FCONST(2.0) * r.cs) / r.a0;
f->coefs[4] = (FCONST(1.0) - r.alpha) / r.a0;
}
static void
biquad_generate_bandstop(BiquadContext *f, FLOAT fc, FLOAT q)
{
const RbjSetup r = rbj_setup(fc, q);
f->coefs[0] =  FCONST(1.0) / r.a0;
f->coefs[1] = (-FCONST(2.0) * r.cs) / r.a0;
f->coefs[2] =  FCONST(1.0) / r.a0;
f->coefs[3] = f->coefs[1];
f->coefs[4] = (FCONST(1.0) - r.alpha) / r.a0;
}
static void
biquad_generate_allpass(BiquadContext *f, FLOAT fc, FLOAT q)
{
const RbjSetup r = rbj_setup(fc, q);
f->coefs[0] = (FCONST(1.0) - r.alpha) / r.a0;
f->coefs[1] = (-FCONST(2.0) * r.cs) / r.a0;
f->coefs[2] =  FCONST(1.0);
f->coefs[3] = f->coefs[1];
f->coefs[4] = f->coefs[0];
}

/* Shared validation + state reset for both biquad families.
 * biquad_init() and butterworth_init() differ only in the generator. */
static int
biquad_prepare(FilterContext *f, FLOAT *fc_out)
{
    BiquadContext *b = f->private_context;
    int i, j;
    if(f->samplerate <= 0) return -1;
    if(f->cutoff < 0 || f->cutoff > (f->samplerate/FCONST(2.0))) return -1;
    *fc_out = f->cutoff / f->samplerate;
    for(j=0; j<2; j++)
        for(i=0; i<5; i++)
            b->state[j][i] = 0.0;
    return 0;
}

static int
biquad_init(FilterContext *f)
{
    BiquadContext *b = f->private_context;
    FLOAT fc;
    if(biquad_prepare(f, &fc)) return -1;
    if(f->type == FILTER_TYPE_LOWPASS) {
        biquad_generate_lp_hp(b, fc, 0);
    } else if(f->type == FILTER_TYPE_HIGHPASS) {
        biquad_generate_lp_hp(b, fc, 1);
    } else if(f->type == FILTER_TYPE_BANDPASS ||
              f->type == FILTER_TYPE_BANDSTOP ||
              f->type == FILTER_TYPE_ALLPASS) {
        FLOAT width = f->cutoff2;
        FLOAT q;
        if(width <= FCONST(0.0)) width = f->cutoff / FCONST(4.0);
        q = f->cutoff / width;
        if(q < FCONST(0.05)) q = FCONST(0.05);
        if(f->type == FILTER_TYPE_BANDPASS)
            biquad_generate_bandpass(b, fc, q);
        else if(f->type == FILTER_TYPE_BANDSTOP)
            biquad_generate_bandstop(b, fc, q);
        else
            biquad_generate_allpass(b, fc, q);
    } else {
        return -1;
    }
    return 0;
}

static void
biquad_i_run_filter(FilterContext *f, FLOAT *out, FLOAT *in, int n)
{
    BiquadContext *b = f->private_context;
    FLOAT *coefs = b->coefs;
    FLOAT *tmp = in;
    int i, j;

    for(j=0; j<1+f->cascaded; j++) {
        FLOAT *state_j = b->state[j];
        for(i=0; i<n; i++) {
            FLOAT v = 0;
            state_j[0] = tmp[i];

            v += coefs[0] * state_j[0];
            v += coefs[1] * state_j[1];
            v += coefs[2] * state_j[2];
            v -= coefs[3] * state_j[3];
            v -= coefs[4] * state_j[4];

            state_j[2] = state_j[1];
            state_j[4] = state_j[3];
            state_j[1] = state_j[0];
            state_j[3] = v;

            out[i] = CLIP(v, -FCONST(1.0), FCONST(1.0));
        }
        tmp = out;
    }
}

static void
biquad_ii_run_filter(FilterContext *f, FLOAT *out, FLOAT *in, int n)
{
    BiquadContext *b = f->private_context;
    FLOAT *coefs = b->coefs;
    FLOAT *tmp = in;
    int i, j;
    FLOAT v;

    for(j=0; j<1+f->cascaded; j++) {
        FLOAT *state_j = b->state[j];
        for(i=0; i<n; i++) {
            state_j[0] = tmp[i];

            v = coefs[0] * state_j[0] + state_j[1];
            state_j[1] = coefs[1] * state_j[0] - coefs[3] * v + state_j[2];
            state_j[2] = coefs[2] * state_j[0] - coefs[4] * v;

            out[i] = CLIP(v, -FCONST(1.0), FCONST(1.0));
        }
        tmp = out;
    }
}

static const Filter biquad_i_filter = {
    "Biquad Direct Form I",
    FILTER_ID_BIQUAD_I,
    sizeof(BiquadContext),
    biquad_init,
    biquad_i_run_filter,
};

static const Filter biquad_ii_filter = {
    "Biquad Direct Form II",
    FILTER_ID_BIQUAD_II,
    sizeof(BiquadContext),
    biquad_init,
    biquad_ii_run_filter,
};

static void
butterworth_generate_lowpass(BiquadContext *f, FLOAT fc)
{
    FLOAT c = FCONST(1.0) / AFT_TAN(AFT_PI * fc);
    FLOAT c2 = (c * c);

    f->coefs[0] = FCONST(1.0) / (c2 + AFT_SQRT2 * c + FCONST(1.0));
    f->coefs[1] = FCONST(2.0) * f->coefs[0];
    f->coefs[2] = f->coefs[0];
    f->coefs[3] = FCONST(2.0) * (FCONST(1.0) - c2) * f->coefs[0];
    f->coefs[4] = (c2 - AFT_SQRT2 * c + FCONST(1.0)) * f->coefs[0];
}

static void
butterworth_generate_highpass(BiquadContext *f, FLOAT fc)
{
    FLOAT c = AFT_TAN(AFT_PI * fc);
    FLOAT c2 = (c * c);

    f->coefs[0] = FCONST(1.0) / (c2 + AFT_SQRT2 * c + FCONST(1.0));
    f->coefs[1] = -FCONST(2.0) * f->coefs[0];
    f->coefs[2] = f->coefs[0];
    f->coefs[3] = FCONST(2.0) * (c2 - FCONST(1.0)) * f->coefs[0];
    f->coefs[4] = (c2 - AFT_SQRT2 * c + FCONST(1.0)) * f->coefs[0];
}

static int
butterworth_init(FilterContext *f)
{
    BiquadContext *b = f->private_context;
    FLOAT fc;
    if(biquad_prepare(f, &fc)) return -1;
    if(f->type == FILTER_TYPE_LOWPASS)
        butterworth_generate_lowpass(b, fc);
    else if(f->type == FILTER_TYPE_HIGHPASS)
        butterworth_generate_highpass(b, fc);
    else
        return -1;
    return 0;
}

static const Filter butterworth_i_filter = {
    "Butterworth Direct Form I",
    FILTER_ID_BUTTERWORTH_I,
    sizeof(BiquadContext),
    butterworth_init,
    biquad_i_run_filter,
};

static const Filter butterworth_ii_filter = {
    "Butterworth Direct Form II",
    FILTER_ID_BUTTERWORTH_II,
    sizeof(BiquadContext),
    butterworth_init,
    biquad_ii_run_filter,
};


/* One-pole / one-zero filter.
 *
 * Both modes share the pole p. The zero differs:
 *   lowpass : y[n] = (1-p)*x[n]              + p*y[n-1]
 *   highpass: y[n] = (1+p)/2*(x[n]-x[n-1]) + p*y[n-1]
 *
 * The pole is computed in double precision using sin(omega/2). This avoids
 * float cancellation in 2-cos(omega) for very low cutoffs (e.g. 3 Hz),
 * where a float-only formula can collapse to p == 1 and fail to remove DC.
 */
typedef struct {
    FLOAT p;
    FLOAT gain;
    FLOAT last_out;
    FLOAT last_in;
} OnePoleContext;

static void
onepole_generate(FilterContext *f, OnePoleContext *o, FLOAT fc)
{
    const double omega = 2.0 * (double)AFT_PI * (double)fc;
    const double half_sin = sin(omega * 0.5);
    const double one_minus_cos = 2.0 * half_sin * half_sin;
    /* two_minus_cos is 2 - cos(omega), NOT cos(omega):
    * p = u - sqrt(u^2 - 1) with u = 2 - cos(omega). */
    const double two_minus_cos = 1.0 + one_minus_cos;
    const double p = two_minus_cos
                   - sqrt(one_minus_cos * (2.0 + one_minus_cos));

    o->p = (FLOAT)p;
    o->gain = (f->type == FILTER_TYPE_LOWPASS)
            ? (FCONST(1.0) - o->p)
            : (FCONST(0.5) * (FCONST(1.0) + o->p));
    o->last_out = FCONST(0.0);
    o->last_in  = FCONST(0.0);
}

static int
onepole_init(FilterContext *f)
{
    OnePoleContext *o = f->private_context;

    if(f->cascaded) {
        return -1;
    }
    if(f->samplerate <= 0) {
        return -1;
    }
    if(f->cutoff < 0 || f->cutoff > (f->samplerate/FCONST(2.0))) {
        return -1;
    }
    if(f->type != FILTER_TYPE_LOWPASS && f->type != FILTER_TYPE_HIGHPASS) {
        return -1;
    }

    onepole_generate(f, o, f->cutoff / f->samplerate);
    return 0;
}

static void
onepole_run_filter(FilterContext *f, FLOAT *out, FLOAT *in, int n)
{
    OnePoleContext *o = f->private_context;
    const int hp = (f->type == FILTER_TYPE_HIGHPASS);
    int i;

    for(i = 0; i < n; i++) {
        const FLOAT x = in[i];
        const FLOAT drive = hp ? (o->gain * (x - o->last_in))
                               : (o->gain * x);
        FLOAT v = drive + (o->p * o->last_out);
        o->last_in = x;
        v = CLIP(v, -FCONST(1.0), FCONST(1.0));
        o->last_out = v;
        out[i] = v;
    }
}


static const Filter onepole_filter = {
    "One-Pole Filter",
    FILTER_ID_ONEPOLE,
    sizeof(OnePoleContext),
    onepole_init,
    onepole_run_filter,
};


/* Linear-phase windowed-sinc FIR (Hamming). Selected by
* AftenEncParams.bw_filter_fir_taps (--bw-filter-fir) or directly via
* filter_init(FILTER_ID_FIR); uses FilterContext.taps (0 -> 63, forced odd).
 * LOWPASS normalises DC gain to 1; HIGHPASS uses spectral inversion. */
typedef struct {
    FLOAT *coef;   /* one block: coef[taps] followed by hist[taps] */
    FLOAT *hist;
    int taps;
    int pos;
} FirContext;
static int
fir_init(FilterContext *f)
{
    FirContext *o = f->private_context;
    int taps, i, mid;
    double fc, sum, h, w, x, sinc;
    if(f->cascaded) return -1;
    if(f->samplerate <= 0) return -1;
    if(f->cutoff < 0 || f->cutoff > (f->samplerate/FCONST(2.0))) return -1;
    if(f->type != FILTER_TYPE_LOWPASS && f->type != FILTER_TYPE_HIGHPASS) return -1;
    taps = (f->taps > 0) ? f->taps : 63;
    if(taps < 3) taps = 3;
    if(!(taps & 1)) taps--; /* round down keeps max even (4096) within cap */
    if(taps > 4096) return -1;
    o->coef = calloc((size_t)taps * 2, sizeof(FLOAT));
    if(!o->coef) return -1;
    o->hist = o->coef + taps;
    o->taps = taps;
    o->pos = 0;
    mid = taps / 2;
    fc = (double)f->cutoff / (double)f->samplerate;
    sum = 0.0;
    for(i=0; i<taps; i++) {
        x = (double)(i - mid);
        sinc = (x == 0.0) ? 2.0*fc : sin(2.0*(double)AFT_PI*fc*x)/((double)AFT_PI*x);
        w = 0.54 - 0.46*cos(2.0*(double)AFT_PI*(double)i/(double)(taps-1));
        h = sinc * w;
        o->coef[i] = (FLOAT)h;
        sum += h;
    }
    if(f->type == FILTER_TYPE_LOWPASS) {
        for(i=0; i<taps; i++) o->coef[i] = (FLOAT)((double)o->coef[i]/sum);
    } else {
        for(i=0; i<taps; i++) o->coef[i] = (FLOAT)(-(double)o->coef[i]/sum);
        o->coef[mid] = (FLOAT)((double)o->coef[mid] + 1.0);
    }
    return 0;
}
static void
fir_close(FilterContext *f)
{
    FirContext *o = f->private_context;
    if(o && o->coef) { free(o->coef); o->coef = NULL; o->hist = NULL; }
}
static void
fir_run_filter(FilterContext *f, FLOAT *out, FLOAT *in, int n)
{
    FirContext *o = f->private_context;
int i, j;
    for(i=0; i<n; i++) {
        FLOAT acc = 0;
        o->hist[o->pos] = in[i];
        /* Two straight runs replace the per-tap wrap branch. The
         * accumulation order (j ascending) is unchanged, so the result
         * stays bit-exact against the previous kernel. */
        /* Кольцо пишется в обратную сторону: старейшие сэмплы лежат по
 * возрастающим индексам, поэтому оба прогона — прямые скалярные
 * произведения (авто-векторизация SSE/AVX). Порядок накопления (j по
 * возрастанию) и сами произведения не изменились — результат бит-в-бит
 * идентичен прежнему кернелу. */
const int head = o->taps - o->pos;
for(j=0; j<head; j++)
acc += o->coef[j] * o->hist[o->pos + j];
for(j=head; j<o->taps; j++)
acc += o->coef[j] * o->hist[o->pos + j - o->taps];
out[i] = CLIP(acc, -FCONST(1.0), FCONST(1.0));
if(--o->pos < 0) o->pos = o->taps - 1;
    }
}
static const Filter fir_filter = {
    "Windowed-sinc FIR",
    FILTER_ID_FIR,
    sizeof(FirContext),
    fir_init,
    fir_run_filter,
    fir_close,
};
int
filter_init(FilterContext *f, enum FilterID id)
{
    if(f == NULL) return -1;

    switch(id) {
        case FILTER_ID_BIQUAD_I:        f->filter = &biquad_i_filter;
                                        break;
        case FILTER_ID_BIQUAD_II:       f->filter = &biquad_ii_filter;
                                        break;
        case FILTER_ID_BUTTERWORTH_I:   f->filter = &butterworth_i_filter;
                                        break;
        case FILTER_ID_BUTTERWORTH_II:  f->filter = &butterworth_ii_filter;
                                        break;
        case FILTER_ID_ONEPOLE:         f->filter = &onepole_filter;
        break;
        case FILTER_ID_FIR:             f->filter = &fir_filter;
        break;
        default:                        return -1;
    }

    f->id = id;
    f->private_context = calloc(f->filter->private_size, 1);
    if(!f->private_context) {
        f->filter = NULL;
        return -1;
    }
    /* On generator failure the context is released and the slot reset,
* so filter_init() may be retried with another ID. */
    if(f->filter->init(f)) {
        free(f->private_context);
        f->private_context = NULL;
        f->filter = NULL;
        return -1;
    }
    return 0;
}

void filter_run(FilterContext *f, FLOAT *out, FLOAT *in, int n)
{
if(!f || !f->filter) return;
f->filter->filter(f, out, in, n);
}

/* Human-readable family name of the installed kernel; makes the
* write-only Filter::name observable in diagnostics (a52enc.c verbose
* init line, --selftest filter checks). "none" when no filter installed. */
const char *
filter_name(const FilterContext *f)
{
return (f && f->filter) ? f->filter->name : "none";
}
void
filter_close(FilterContext *f)
{
    if(!f) return;
    if(f->filter && f->filter->close)
        f->filter->close(f);
    if(f->private_context) {
        free(f->private_context);
        f->private_context = NULL;
    }
    f->filter = NULL;
}