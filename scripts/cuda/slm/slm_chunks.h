/*
 * slm_chunks.h - warp chunk arithmetic shared by the kernels and the host tests.
 * No CUDA dependency, so the host test checks the same expression the kernel uses.
 */
#ifndef SLM_CHUNKS_H
#define SLM_CHUNKS_H

/* 32-lane chunks needed to cover half_hd RoPE pairs, rounded up. */
#define SLM_ROPE_CHUNKS(half_hd) (((half_hd) + 31) >> 5)

/*
 * slm_add_w8 and slm_swiglu_w8 (#1166): each CTA of 8 warps does `span` chunks
 * of 512 elements, a warp 64 of each and a lane two neighbours. This is the
 * first of the two; the second is one more. Unsigned: a grid that ends past
 * INT_MAX must not come back as a negative index. SLM_SPAN_OF and
 * SLM_SPAN_GRID are the harness's copy of elementwise_grid in
 * kernel/gpu/slm_prog.c: at most 64 CTAs.
 */
#define SLM_SPAN_ELEMS 512u
#define SLM_SPAN_CHUNKS(total) (((unsigned)(total) + SLM_SPAN_ELEMS - 1u) / SLM_SPAN_ELEMS)
#define SLM_SPAN_OF(total) ((SLM_SPAN_CHUNKS(total) + 63u) / 64u)
#define SLM_SPAN_GRID(total) \
    ((SLM_SPAN_CHUNKS(total) + SLM_SPAN_OF(total) - 1u) / SLM_SPAN_OF(total))
#define SLM_SPAN_ELEM(cta, span, s, warp, lane) \
    ((((unsigned)(cta) * (unsigned)(span) + (unsigned)(s)) * SLM_SPAN_ELEMS) + \
     ((unsigned)(warp) << 6) + ((unsigned)(lane) << 1))

#endif /* SLM_CHUNKS_H */
