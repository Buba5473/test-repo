/**
 * SSE MDCT dispatch (delegates to the portable MDCT).
 *
 * The MDCT context and per-thread buffers are already sized and
 * aligned for a vectorised kernel (MDCTContext carries
 * trig_bitreverse / trig_forward / trig_butterfly_* fields under
 * HAVE_SSE). The current build wires the SSE dispatch path so that
 * cpu_caps_have_sse() is actually exercised, but delegates the
 * actual transform to the portable mdct.c implementation.
 *
 * @api_extension to add a real SSE kernel, replace the two bodies
 * below with SSE versions of mdct_butterflies() / mdct_bitreverse();
 * no other file needs to change.
 */
#include "common.h"

#if defined(HAVE_SSE) && !defined(CONFIG_DOUBLE)

#include "a52.h"
#include "mdct.h"

void sse_mdct_init(struct A52Context *ctx)            { mdct_init(ctx); }
void sse_mdct_thread_init(struct A52ThreadContext *tctx) { mdct_thread_init(tctx); }

#endif /* HAVE_SSE && !CONFIG_DOUBLE */
