/**
 * SSE3 MDCT dispatch (delegates to the SSE or portable MDCT).
 *
 * @api_extension delegates to sse_mdct.c (which itself delegates to
 * the portable mdct.c). A real SSE3 kernel (haddps-based butterflies)
 * can be dropped in here without touching any other file.
 */
#include "common.h"

#if defined(HAVE_SSE3) && !defined(CONFIG_DOUBLE)

#include "a52.h"
#include "mdct.h"

void
sse3_mdct_init(struct A52Context *ctx)
{
#ifdef HAVE_SSE
    sse_mdct_init(ctx);
#else
    mdct_init(ctx);
#endif
}

void
sse3_mdct_thread_init(struct A52ThreadContext *tctx)
{
#ifdef HAVE_SSE
    sse_mdct_thread_init(tctx);
#else
    mdct_thread_init(tctx);
#endif
}

#endif /* HAVE_SSE3 && !CONFIG_DOUBLE */
