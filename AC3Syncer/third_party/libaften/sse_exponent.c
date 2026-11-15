/**
 * Aften: A/52 audio encoder
 *
 * SSE2 / MMX exponent-processing dispatch hooks.
 *
 * Real SSE2 extraction: vectorises extract_exponents over 4 MDCT
 * coefficients per iteration. The remaining exponent stages are
 * portable (called via process_exponents_extracted).
 */
#include "common.h"

#if (defined(HAVE_SSE2) || defined(HAVE_MMX)) && !defined(CONFIG_DOUBLE)

#include "a52.h"
#include "exponent.h"

#ifdef HAVE_SSE2
#include <emmintrin.h>
#include <string.h>

/* Real SSE2 extraction: vectorises extract_exponents over 4 MDCT
 * coefficients per iteration.  exp = (v==0) ? 24 : 23 - floor(log2(v)),
 * where v = (uint32_t)fabsf(coef * 2^24).  floor(log2(v)) is obtained
 * from the biased exponent of (float)v (exact for v <= 2^24, which
 * covers every normalised MDCT coefficient). */
static void
sse2_extract_exponents(A52ThreadContext *tctx)
{
    A52Frame *frame = &tctx->frame;
    const int all_channels = tctx->ctx->n_all_channels;
    int blk, ch, j;

    const __m128 scale    = _mm_set1_ps(16777216.0f);
    const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    const __m128i k24     = _mm_set1_epi32(24);
    const __m128i k23     = _mm_set1_epi32(23);
    const __m128i k127    = _mm_set1_epi32(127);
    const __m128i kByte   = _mm_set1_epi32(0xFF);
    const __m128i zero    = _mm_setzero_si128();

    for (ch = 0; ch < all_channels; ch++) {
        for (blk = 0; blk < A52_NUM_BLOCKS; blk++) {
            A52Block *block = &frame->blocks[blk];
            for (j = 0; j < 256; j += 4) {
                __m128  coef = _mm_loadu_ps(&block->mdct_coef[ch][j]);
                __m128  v    = _mm_and_ps(_mm_mul_ps(coef, scale), abs_mask);
                __m128i vi   = _mm_cvttps_epi32(v);

                __m128  fv     = _mm_cvtepi32_ps(vi);
                __m128i bits   = _mm_castps_si128(fv);
                __m128i biased = _mm_and_si128(_mm_srli_epi32(bits, 23), kByte);
                __m128i log2fl = _mm_sub_epi32(biased, k127);
                __m128i exp    = _mm_sub_epi32(k23, log2fl);

                __m128i is_zero = _mm_cmpeq_epi32(vi, zero);
                exp = _mm_or_si128(_mm_and_si128(is_zero, k24),
                                   _mm_andnot_si128(is_zero, exp));

                /* Match scalar uint8_t cast for the v>=2^24 edge case. */
                __m128i exp_byte = _mm_and_si128(exp, kByte);

                __m128i p16 = _mm_packs_epi32(exp_byte, exp_byte);
                __m128i p8  = _mm_packus_epi16(p16, p16);
                uint32_t out = (uint32_t)_mm_cvtsi128_si32(p8);
                memcpy(&block->exp[ch][j], &out, 4);
            }
        }
    }
}

void
sse2_process_exponents(A52ThreadContext *tctx)
{
    sse2_extract_exponents(tctx);
    process_exponents_extracted(tctx);
}
#endif

#ifdef HAVE_MMX
void mmx_process_exponents(A52ThreadContext *tctx)  { process_exponents(tctx); }
#endif

#endif /* (HAVE_SSE2 || HAVE_MMX) && !CONFIG_DOUBLE */
