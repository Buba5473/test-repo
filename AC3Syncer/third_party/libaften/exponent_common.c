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
 * @file exponent_common.c
 * A/52 common exponent functions
 */

#ifndef AFTEN_EXPONENT_COMMON_C
#define AFTEN_EXPONENT_COMMON_C
#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "exponent.h"
#include "a52.h"

/**
 * LUT for number of exponent groups present.
 * expsizetab[exponent strategy][number of coefficients]
 */
extern int nexpgrptab[3][256];

/**
 * Pre-defined sets of exponent strategies. A strategy set is selected for
 * each channel in a frame.  All sets 1 to 5 use the same number of exponent
 * bits.  Set 0 (all EXP_D15) is selected by AftenEncParams.expstr_best
 * (--expstr-best); sets 1..5 are searched by compute_expstr_ch().
 */
extern uint8_t str_predef[6][6];

/* set exp[i] to min(exp[i], exp1[i]) */
static void
exponent_min(uint8_t *exp, uint8_t *exp1, int n);

/**
 * Update the exponents so that they are the ones the decoder will decode.
 * Constrain DC exponent, group exponents based on strategy, constrain delta
 * between adjacent exponents to +2/-2.
 */
static void
encode_exp_blk_ch(uint8_t *exp, int ncoefs, int exp_strategy);

/**
 * Determine a good exponent strategy for all blocks of a single channel.
 * A pre-defined set of strategies is chosen based on the SSE between each set
 * and the most accurate strategy set (all blocks EXP_D15).
 */
static int
compute_expstr_ch(uint8_t *exp[A52_NUM_BLOCKS], int ncoefs);


/* Shared EXP_REUSE folding + encoding pass. encode_exponents() and the
 * strategy search (compute_expstr_ch) run the identical min-fold /
 * encode / copy sequence; one implementation keeps them bit-identical.
 * strategy[blk] supplies the per-block exponent strategy. */
static void
fold_encode_exponents(uint8_t *exp[A52_NUM_BLOCKS],
                      const uint8_t *strategy, int ncoefs)
{
int i, j, k;
i = 0;
while(i < A52_NUM_BLOCKS) {
j = i + 1;
while(j < A52_NUM_BLOCKS && strategy[j]==EXP_REUSE) {
exponent_min(exp[i], exp[j], ncoefs);
j++;
}
encode_exp_blk_ch(exp[i], ncoefs, strategy[i]);
for(k=i+1; k<j; k++) {
memcpy(exp[k], exp[i], ncoefs);
}
i = j;
}
}
/**
 * Runs the per-channel exponent strategy decision function for all channels
 */
static void
compute_exponent_strategy(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *blocks = frame->blocks;
    int *ncoefs = frame->ncoefs;
    uint8_t *exp[A52_MAX_CHANNELS][A52_NUM_BLOCKS];
    int ch, blk, str;

    if(ctx->params.expstr_best) {
        /* Maximum-accuracy mode: strategy set 0 (all EXP_D15).
         * Every block carries fresh exponents, so no EXP_REUSE
         * min-folding happens. Costs more exponent bits and
         * leaves fewer for the mantissas; --expstr-best. */
        for(ch=0; ch<ctx->n_channels; ch++) {
            for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
                blocks[blk].exp_strategy[ch] = str_predef[0][blk];
            }
            frame->expstr_set[ch] = 0;
        }
    } else if(ctx->params.expstr_fast) {
        for(ch=0; ch<ctx->n_channels; ch++) {
            for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
                blocks[blk].exp_strategy[ch] = str_predef[4][blk];
            }
            frame->expstr_set[ch] = 4;
        }
    } else {
        for(ch=0; ch<ctx->n_channels; ch++) {
            for(blk=0; blk<A52_NUM_BLOCKS; blk++)
                exp[ch][blk] = blocks[blk].exp[ch];

            str = compute_expstr_ch(exp[ch], ncoefs[ch]);
            for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
                blocks[blk].exp_strategy[ch] = str_predef[str][blk];
            }
            frame->expstr_set[ch] = str;
        }
    }

    // lfe channel
    if(ctx->lfe) {
        for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
            blocks[blk].exp_strategy[ctx->lfe_channel] = str_predef[1][blk];
        }
        /* vbw_bit_allocation() indexes expstr_set_bits with the LFE strategy
* set; it must match the strategy written above. */
        frame->expstr_set[ctx->lfe_channel] = 1;
    }
}

/**
 * Encode exponent groups.  3 exponents are in per 7-bit group.  The number of
 * groups varies depending on exponent strategy and bandwidth
 */
static void
group_exponents(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *block;
    uint8_t *p;
    int delta[3];
    int blk, ch, i, gsize, bits;
    int expstr;
    int exp0, exp1, exp2, exp3;

    bits = 0;
    for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
        block = &frame->blocks[blk];
        for(ch=0; ch<ctx->n_all_channels; ch++) {
            expstr = block->exp_strategy[ch];
            if(expstr == EXP_REUSE) {
                block->nexpgrps[ch] = 0;
                continue;
            }
            block->nexpgrps[ch] = nexpgrptab[expstr-1][frame->ncoefs[ch]];
            bits += (4 + (block->nexpgrps[ch] * 7));
            gsize = expstr + (expstr == EXP_D45);
            p = block->exp[ch];

            exp1 = *p++;
            block->grp_exp[ch][0] = exp1;

            for(i=1; i<=block->nexpgrps[ch]; i++) {
                /* merge three delta into one code */
                exp0 = exp1;
                exp1 = p[0];
                p += gsize;
                delta[0] = exp1 - exp0 + 2;

                exp2 = p[0];
                p += gsize;
                delta[1] = exp2 - exp1 + 2;

                exp3 = p[0];
                p += gsize;
                delta[2] = exp3 - exp2 + 2;
                exp1 = exp3;

                block->grp_exp[ch][i] = ((delta[0]*5+delta[1])*5)+delta[2];
            }
        }
    }
    frame->exp_bits = bits;
}

/**
 * Creates final exponents for the entire frame based on exponent strategies.
 * If the strategy for a block & channel is EXP_REUSE, exponents are copied,
 * otherwise they are encoded according to the specific exponent strategy.
 */
static void
encode_exponents(A52ThreadContext *tctx)
{
    A52Context *ctx = tctx->ctx;
    A52Frame *frame = &tctx->frame;
    A52Block *blocks = frame->blocks;
    int *ncoefs = frame->ncoefs;
    int ch;
for(ch=0; ch<ctx->n_all_channels; ch++) {
uint8_t *exp[A52_NUM_BLOCKS];
uint8_t strategy[A52_NUM_BLOCKS];
int blk;
for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
exp[blk] = blocks[blk].exp[ch];
strategy[blk] = blocks[blk].exp_strategy[ch];
}
fold_encode_exponents(exp, strategy, ncoefs[ch]);
}
}

/* Extracts the optimal exponent portion of each MDCT
 * coefficient. Internal to this translation unit: the SSE2
 * kernel has its own vectorised extraction and never calls
 * this one. */
static void
extract_exponents(A52ThreadContext *tctx)
{
    A52Frame *frame = &tctx->frame;
    A52Block *block;
    int all_channels = tctx->ctx->n_all_channels;
    int blk, ch, j;
    uint32_t v1, v2;

    for(ch=0; ch<all_channels; ch++) {
        for(blk=0; blk<A52_NUM_BLOCKS; blk++) {
            block = &frame->blocks[blk];
            for(j=0; j<256; j+=2) {
                v1 = (uint32_t)AFT_FABS(block->mdct_coef[ch][j  ] * FCONST(16777216.0));
                v2 = (uint32_t)AFT_FABS(block->mdct_coef[ch][j+1] * FCONST(16777216.0));
                /* |coef| >= 1.0 даёт 23-24 = -1, что в uint8_t превращалось
* в 255 и индексировало psdtab[25] за границей массива. */
block->exp[ch][j  ] = (v1 == 0)? 24 : CLIP(23 - log2i(v1), 0, 24);
block->exp[ch][j+1] = (v2 == 0)? 24 : CLIP(23 - log2i(v2), 0, 24);
            }
        }
    }
}

#endif /* AFTEN_EXPONENT_COMMON_C */
