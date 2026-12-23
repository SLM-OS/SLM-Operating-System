/*
 * slm_mm_pf.cu - prefill matmuls for prompt steps of more than 64 rows (#1744):
 * out[B,N] = x[B,K] @ W[N,K]^T + bias[N].
 *
 * Arguments and cbuf ABI of slm_mm_bs16.cu. x and Q4_K weights 16-byte aligned,
 * Q6_K weights at an even address, K a multiple of 256, any B.
 *
 * Launch: block (32, nw, 1). One CTA does 16 nw weight rows by XT x tiles of 8
 * batch rows: grid (ceil(N / (16 nw)), ceil(B / (8 XT)), 1), or the two swapped
 * with SLM_PF_XFIRST, which makes the CTAs of one group of weight rows
 * neighbours in launch order. flags bits 8..11 hold nw, 4 up to the kernel's NW.
 *
 * What differs from slm_mm_bs16.cu. There, every mma or pair of mma ends in four
 * FMA that apply the scale of its sub-block. Here:
 *
 *   - Q4_K: the scale (0..63) is multiplied into the nibble (0..15) before the
 *     mma. The product is at most 945, below the 1024 up to which raw FP16 bits
 *     n are exactly n * 2^-24, so A is exact and the mma accumulate directly.
 *   - Q6_K: A holds n - 32 as FP16, exactly, so there is no offset term and no
 *     sum of x. The int8 scale is applied after each mma (FMA form), or split
 *     into its even part and its lowest bit, one mma each (SPLIT form). Rounding
 *     the 13-bit product (n - 32) * scale to one FP16 value would save the second
 *     mma, but its error reached 1.1e-3 of the output's RMS on Qwen2.5-1.5B's
 *     weights, over the limit of 1e-3.
 *   - The block scale d is the accumulator's unit. At a block boundary the
 *     accumulators are multiplied by the ratio of the old unit to the new one,
 *     so no second set of accumulators is needed.
 *
 * Q6_K weights are copied to shared memory ahead, as Q4_K's are. A block is 210
 * bytes and cp.async moves aligned 16-byte chunks, so the chunks that hold the
 * wanted bytes are copied and read back at the block's own misalignment.
 *
 * Host emulation: as slm_mm_bs16.cu.
 */
#ifndef SLM_MM_PF_CU
#define SLM_MM_PF_CU

#ifndef SLM_BS16_EMU
#define SLM_BS16_HELPERS_ONLY
#include "slm_mm_bs16.cu"

B16_FN float pf_rcp(float v)
{
    float r;
    __asm__("rcp.approx.ftz.f32 %0, %1;\n" : "=f"(r) : "f"(v));
    return r;
}
/* a * b + c on two FP16 values, each rounded once; subnormals are kept. */
B16_FN uint32_t pf_fma2(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t r;
    __asm__("fma.rn.f16x2 %0, %1, %2, %3;\n" : "=r"(r) : "r"(a), "r"(b), "r"(c));
    return r;
}
/* 32 bits at an even address in shared memory. */
B16_FN uint32_t pf_u32(const uint8_t *p, uint32_t mis)
{
    const uint32_t *q = reinterpret_cast<const uint32_t *>(p);
    return __funnelshift_r(q[0], q[1], mis);
}
#endif

#define SLM_PF_XFIRST 0x1000 /* grid x counts x groups, grid y weight rows */
#define PF_RING 3
#define PF_ONE2 0x3C003C00u /* FP16 1.0, twice */
#define PF_M32 0x80208020u  /* FP16 -32 * 2^-24, twice */

/* The unit of a block's accumulators: its scale, times what turns the values in
 * A into integers. A block of scale 0 has all its weights 0 but for the offset;
 * a unit this small keeps them so, and its reciprocal is finite. */
B16_FN float pf_unit(uint32_t h, float a_unit)
{
    const float d = slm_h2f(h & 0xFFFFu);
    return d == 0.0f ? 8.6736174e-19f /* 2^-60 */ : d * a_unit;
}

/* Store the accumulators of x tile group `grp`. */
template <int XT>
B16_FN void pf_finish(const float (&acc)[XT][4], const float *bias, void *out, int N, int B,
                      int b0, int r0, int c, int flags)
{
    const int r1 = r0 + 8;
    const bool has0 = r0 < N, has1 = r1 < N;
    const float bias0 = (bias && has0) ? bias[r0] : 0.0f;
    const float bias1 = (bias && has1) ? bias[r1] : 0.0f;
#pragma unroll
    for (int xt = 0; xt < XT; xt++) {
        const int n0 = b0 + xt * 8 + 2 * c, n1 = n0 + 1;
        if (has0 && n0 < B) {
            slm_store_out(out, (long)n0 * N + r0, acc[xt][0] + bias0, flags);
        }
        if (has0 && n1 < B) {
            slm_store_out(out, (long)n1 * N + r0, acc[xt][1] + bias0, flags);
        }
        if (has1 && n0 < B) {
            slm_store_out(out, (long)n0 * N + r1, acc[xt][2] + bias1, flags);
        }
        if (has1 && n1 < B) {
            slm_store_out(out, (long)n1 * N + r1, acc[xt][3] + bias1, flags);
        }
    }
}

/* ---- Q4_K ----
 *
 * Passes, rings and sums as in b16_q4k_body. A warp loads the x tiles w, w + nw,
 * w + 2 nw, ... below XT.
 */

template <int XT, int NW> struct pf_q4_smem {
    slm_x16 x[PF_RING][XT][2][8][4];
    slm_x16 w[PF_RING][NW][B16_ROWS][2];
    slm_x16 h[2][NW][B16_ROWS];
    uint32_t s[2][XT][8][4][2];
};

struct pf_q4_src {
    const uint8_t *x, *w, *h; /* x: batch row g of x tile 0 of this CTA */
    size_t xrow;              /* bytes of 8 batch rows */
    int bat;                  /* batch row of x */
    bool aw, ah;
};

template <int XT, int NW>
B16_FN void pf_q4_issue(pf_q4_smem<XT, NW> *sm, const pf_q4_src &S, int B, int p, int np, int slot,
                        int lane, int w, int nw)
{
    if (p < np) {
        const int g = lane >> 2, c = lane & 3;
#pragma unroll 1
        for (int t = w; t < XT; t += nw) {
            if (S.bat + 8 * t < B) {
                const uint8_t *src = S.x + t * S.xrow + p * 128;
                b16_cp16(&sm->x[slot][t][0][g][c], src);
                b16_cp16(&sm->x[slot][t][1][g][c], src + 64);
            }
        }
        const uint32_t blk = (uint32_t)(p >> 2) * B16_Q4_BLOCK;
        if (S.aw) {
            b16_cp16(&sm->w[slot][w][lane >> 1][lane & 1], S.w + blk + (p & 3) * 32);
        }
        if ((p & 3) == 0 && S.ah) {
            b16_cp16(&sm->h[(p >> 2) & 1][w][lane & 15], S.h + blk);
        }
    }
    b16_commit();
}

template <int XT, int NW>
B16_FN void pf_q4_means(pf_q4_smem<XT, NW> *sm, int slot, int bset, int t, int j, int g, int c)
{
    const slm_x16 xl = sm->x[slot][t][0][g][c], xh = sm->x[slot][t][1][g][c];
    float m0[4] = {0.0f, 0.0f, 0.0f, 0.0f}, m1[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    b16_mma(m0, B16_INV32, B16_INV32, B16_INV32, B16_INV32, xl.w0, xl.w1);
    b16_mma(m0, B16_INV32, B16_INV32, B16_INV32, B16_INV32, xl.w2, xl.w3);
    b16_mma(m1, B16_INV32, B16_INV32, B16_INV32, B16_INV32, xh.w0, xh.w1);
    b16_mma(m1, B16_INV32, B16_INV32, B16_INV32, B16_INV32, xh.w2, xh.w3);
    if (g < 2) {
        const uint32_t a = b16_split(g ? m0[1] : m0[0]);
        const uint32_t b = b16_split(g ? m1[1] : m1[0]);
        uint32_t *d = sm->s[bset][t][2 * c + g][j];
        d[0] = (a & 0xFFFFu) | (b << 16);
        d[1] = (a >> 16) | (b & 0xFFFF0000u);
    }
}

/* End of the block in set bset: change the unit by r0, r1 and add the offsets,
 * in the new unit (i0, i1: its reciprocal). */
template <int XT, int NW>
B16_FN void pf_q4_offsets(const pf_q4_smem<XT, NW> *sm, int bset, int w, int g, int c, float r0,
                          float r1, float i0, float i1, float (&acc)[XT][4])
{
    const slm_x16 h0 = sm->h[bset][w][g], h1 = sm->h[bset][w][g + 8];
    const uint32_t m0 = b16_q4_mins(h0.w2, h0.w3, c), m1 = b16_q4_mins(h1.w2, h1.w3, c);
    const uint32_t p0 = b16_q4_hi(m0), p1 = b16_q4_hi(m1);
    const float o0 = -32.0f * 512.0f * slm_h2f(h0.w0 >> 16) * i0;
    const float o1 = -32.0f * 512.0f * slm_h2f(h1.w0 >> 16) * i1;
#pragma unroll
    for (int xt = 0; xt < XT; xt++) {
        const uint32_t *s = sm->s[bset][xt][g][c];
        float h[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        b16_mma(h, p0, p1, m0 << 4, m1 << 4, s[0], s[1]);
        acc[xt][0] = fmaf(o0, h[0], acc[xt][0] * r0);
        acc[xt][1] = fmaf(o0, h[1], acc[xt][1] * r0);
        acc[xt][2] = fmaf(o1, h[2], acc[xt][2] * r1);
        acc[xt][3] = fmaf(o1, h[3], acc[xt][3] * r1);
    }
}

template <int XT, int NW>
B16_FN void pf_q4k_body(const half *x, const uint8_t *W, void *out, const float *bias, int K,
                        int N, int B, int flags, int lane, int w, int gx, int gy,
                        pf_q4_smem<XT, NW> *sm)
{
    const int nw = B16_NW(flags);
    const int cta = (flags & SLM_PF_XFIRST) ? gy : gx, grp = (flags & SLM_PF_XFIRST) ? gx : gy;
    const int g = lane >> 2, c = lane & 3;
    const int np = (K >> 8) * 4;
    const size_t row_bytes = (size_t)(K >> 8) * B16_Q4_BLOCK;
    const int base = (cta * nw + w) * B16_ROWS, b0 = grp * XT * 8;

    pf_q4_src S;
    const int wrow = base + (lane >> 1), hrow = base + (lane & 15);
    S.bat = b0 + g;
    S.xrow = (size_t)K * 16;
    S.aw = wrow < N;
    S.ah = lane < 16 && hrow < N;
    S.x = (const uint8_t *)(x + (size_t)S.bat * K + 8 * c);
    S.w = W + (size_t)(S.aw ? wrow : 0) * row_bytes + 16 + 16 * (lane & 1);
    S.h = W + (size_t)(S.ah ? hrow : 0) * row_bytes;

    float acc[XT][4];
#pragma unroll
    for (int xt = 0; xt < XT; xt++) {
#pragma unroll
        for (int i = 0; i < 4; i++) {
            acc[xt][i] = 0.0f;
        }
    }

    pf_q4_issue(sm, S, B, 0, np, 0, lane, w, nw);
    pf_q4_issue(sm, S, B, 1, np, 1, lane, w, nw);
    int slot = 0, ahead = 2;
    float u0 = 1.0f, u1 = 1.0f; /* units of rows r0 and r0 + 8 */
    for (int p = 0;; p++) {
        const int j = p & 3, bset = (p >> 2) & 1;
        b16_wait1();
        b16_sync();
        pf_q4_issue(sm, S, B, p + 2, np, ahead, lane, w, nw);
        ahead = ahead == PF_RING - 1 ? 0 : ahead + 1;
        if (j == 0) {
            float v0 = 1.0f, v1 = 1.0f;
            if (p < np) {
                v0 = pf_unit(sm->h[bset][w][g].w0, B16_2P24);
                v1 = pf_unit(sm->h[bset][w][g + 8].w0, B16_2P24);
            }
            if (p > 0) {
                const float i0 = pf_rcp(v0), i1 = pf_rcp(v1);
                pf_q4_offsets(sm, bset ^ 1, w, g, c, u0 * i0, u1 * i1, i0, i1, acc);
            }
            u0 = v0;
            u1 = v1;
        }
        if (p == np) {
            break;
        }
#pragma unroll 1
        for (int t = w; t < XT; t += nw) {
            pf_q4_means(sm, slot, bset, t, j, g, c);
        }

        const slm_x16 h0 = sm->h[bset][w][g], h1 = sm->h[bset][w][g + 8];
        const uint64_t q0 = *(const uint64_t *)((const uint8_t *)sm->w[slot][w][g] + 8 * c);
        const uint64_t q1 = *(const uint64_t *)((const uint8_t *)sm->w[slot][w][g + 8] + 8 * c);
#pragma unroll
        for (int hi = 0; hi < 2; hi++) {
            const int ns = hi * 4;
            const uint32_t v0a = ((uint32_t)q0 >> ns) & B16_N4;
            const uint32_t v0b = ((uint32_t)(q0 >> 32) >> ns) & B16_N4;
            const uint32_t v1a = ((uint32_t)q1 >> ns) & B16_N4;
            const uint32_t v1b = ((uint32_t)(q1 >> 32) >> ns) & B16_N4;
            /* Two products of at most 945 per register: no carry between them. */
            const uint32_t s0 = b16_q4_scale(h0.w1, h0.w3, 2 * j + hi);
            const uint32_t s1 = b16_q4_scale(h1.w1, h1.w3, 2 * j + hi);
            const uint32_t a0a = b16_perm(v0a, 0x4140) * s0, a2a = b16_perm(v0a, 0x4342) * s0;
            const uint32_t a0b = b16_perm(v0b, 0x4140) * s0, a2b = b16_perm(v0b, 0x4342) * s0;
            const uint32_t a1a = b16_perm(v1a, 0x4140) * s1, a3a = b16_perm(v1a, 0x4342) * s1;
            const uint32_t a1b = b16_perm(v1b, 0x4140) * s1, a3b = b16_perm(v1b, 0x4342) * s1;
#pragma unroll
            for (int xt = 0; xt < XT; xt++) {
                const slm_x16 xv = sm->x[slot][xt][hi][g][c];
                b16_mma(acc[xt], a0a, a1a, a2a, a3a, xv.w0, xv.w1);
                b16_mma(acc[xt], a0b, a1b, a2b, a3b, xv.w2, xv.w3);
            }
        }
        slot = slot == PF_RING - 1 ? 0 : slot + 1;
    }
    b16_wait0();
    pf_finish<XT>(acc, bias, out, N, B, b0, base + g, c, flags);
}

/* ---- Q6_K ----
 *
 * A pass is 64 elements of K, sub-blocks 8h + 2g + t for g = 0..3: the four that
 * share the bytes of the high bits. Two passes (t) make half a block (h). x has
 * the three slots of the Q4_K kernel. A half block of weights is ten chunks of
 * 16 bytes per row: five that cover its 64 low bytes, three for the 32 high
 * bytes and two for its 8 scales and d. Only their own warp reads them, so two
 * slots do, the second filled while the first is in use.
 */

template <int XT, int NW> struct pf_q6_smem {
    slm_x16 x[PF_RING][XT][4][8][2]; /* [slot][x tile][sub-group][batch][8 elements] */
    slm_x16 w[2][NW][B16_ROWS][10];
};

#define PF_Q6_QH 80  /* bytes of a row's slot before the high bits */
#define PF_Q6_SC 128 /* and before the scales */

struct pf_q6_src {
    const uint8_t *x, *w; /* w: the start of row base */
    size_t xrow, row_bytes;
    int bat, base;
};

template <int XT, int NW>
B16_FN void pf_q6_issue(pf_q6_smem<XT, NW> *sm, const pf_q6_src &S, int N, int B, int p, int np,
                        int slot, int lane, int w, int nw)
{
    if (p < np) {
        const int g = lane >> 2, c = lane & 3;
        const int b = p >> 2, h = (p >> 1) & 1, t = p & 1;
        /* Lane c: 8 elements of sub-groups c and, 16 further on, the other half. */
#pragma unroll 1
        for (int xt = w; xt < XT; xt += nw) {
            if (S.bat + 8 * xt < B) {
                const uint8_t *src = S.x + xt * S.xrow + b * 512 + h * 256 + t * 32 + c * 64;
                b16_cp16(&sm->x[slot][xt][c][g][0], src);
                b16_cp16(&sm->x[slot][xt][c][g][1], src + 16);
            }
        }
        if (t == 0) {
            /* 160 chunks: lane by lane, five each. */
#pragma unroll 1
            for (int e = lane; e < 16 * 10; e += 32) {
                const int r = e & 15, k = e >> 4;
                if (S.base + r < N) {
                    const uint8_t *blk = S.w + r * S.row_bytes + (size_t)b * B16_Q6_BLOCK;
                    const uint8_t *f = k < 5 ? blk + 64 * h : k < 8 ? blk + 128 + 32 * h
                                                                    : blk + 192 + 8 * h;
                    const uint8_t *src = (const uint8_t *)((uintptr_t)f & ~(uintptr_t)15) +
                                         16 * (k < 5 ? k : k < 8 ? k - 5 : k - 8);
                    if (src < blk + B16_Q6_BLOCK) {
                        b16_cp16(&sm->w[(p >> 1) & 1][w][r][k], src);
                    }
                }
            }
        }
    }
    b16_commit();
}

/* What one row's lane keeps for half a block: 8 scales, and where the bytes of
 * the two bit planes start in its slot. */
struct pf_q6_row {
    uint32_t sa, sb;
    const uint8_t *ql, *qh;
    uint32_t mis; /* 0 or 16 bits: the block starts at 2 mod 4 */
};

B16_FN pf_q6_row pf_q6_half(const slm_x16 *s, const uint8_t *blk, int h, float a_unit, float &unit)
{
    const uint32_t a = (uint32_t)(uintptr_t)blk & 15u;
    const uint8_t *b = reinterpret_cast<const uint8_t *>(s);
    pf_q6_row r;
    /* 64 h and 32 h are multiples of 16, 192 and 128 too. */
    const uint32_t sc = (a + 8 * h) & 15u;
    r.mis = (a & 2u) * 8u;
    r.ql = b + (a & 12u);
    r.qh = b + PF_Q6_QH + (a & 12u);
    const uint8_t *q = b + PF_Q6_SC + (sc & 12u);
    r.sa = pf_u32(q, r.mis);
    r.sb = pf_u32(q + 4, r.mis);
    if (h == 0) {
        unit = pf_unit(*reinterpret_cast<const uint16_t *>(b + PF_Q6_SC + sc + 16), a_unit);
    }
    return r;
}

/* Scale f of a sub-block (|f| <= 128) times 2^8, twice, and -32 times that in
 * units of 2^-24: pf_fma2(n, s, o) is then (n - 32) * f * 2^-16. */
B16_FN void pf_q6_pair(float f, uint32_t &s, uint32_t &o)
{
    s = slm_f2h(f * 256.0f) * 0x10001u;
    o = slm_f2h(f * -0.00048828125f) * 0x10001u;
}

template <bool SPLIT, int XT, int NW>
B16_FN void pf_q6k_body(const half *x, const uint8_t *W, void *out, const float *bias, int K,
                        int N, int B, int flags, int lane, int w, int gx, int gy,
                        pf_q6_smem<XT, NW> *sm)
{
    const int nw = B16_NW(flags);
    const int cta = (flags & SLM_PF_XFIRST) ? gy : gx, grp = (flags & SLM_PF_XFIRST) ? gx : gy;
    const int gr = lane >> 2, c = lane & 3;
    const int np = (K >> 8) * 4;
    const int base = (cta * nw + w) * B16_ROWS, b0 = grp * XT * 8;
    const float a_unit = SPLIT ? 65536.0f : B16_2P24;

    pf_q6_src S;
    S.bat = b0 + gr;
    S.base = base;
    S.xrow = (size_t)K * 16;
    S.row_bytes = (size_t)(K >> 8) * B16_Q6_BLOCK;
    S.x = (const uint8_t *)(x + (size_t)S.bat * K);
    S.w = W + (size_t)base * S.row_bytes;
    const uint8_t *w0 = S.w + gr * S.row_bytes, *w1 = w0 + 8 * S.row_bytes;

    float acc[XT][4];
#pragma unroll
    for (int xt = 0; xt < XT; xt++) {
#pragma unroll
        for (int i = 0; i < 4; i++) {
            acc[xt][i] = 0.0f;
        }
    }

    pf_q6_issue(sm, S, N, B, 0, np, 0, lane, w, nw);
    pf_q6_issue(sm, S, N, B, 1, np, 1, lane, w, nw);
    int slot = 0, ahead = 2;
    float u0 = 1.0f, u1 = 1.0f;
    pf_q6_row q0 = {}, q1 = {};
    for (int p = 0; p < np; p++) {
        const int h = (p >> 1) & 1, t = p & 1;
        b16_wait1();
        b16_sync();
        if (t == 0) {
            const size_t blk = (size_t)(p >> 2) * B16_Q6_BLOCK;
            float v0 = u0, v1 = u1;
            q0 = pf_q6_half(sm->w[h][w][gr], w0 + blk, h, a_unit, v0);
            q1 = pf_q6_half(sm->w[h][w][gr + 8], w1 + blk, h, a_unit, v1);
            if (h == 0) {
                const float r0 = u0 * pf_rcp(v0), r1 = u1 * pf_rcp(v1);
#pragma unroll
                for (int xt = 0; xt < XT; xt++) {
                    acc[xt][0] *= r0;
                    acc[xt][1] *= r0;
                    acc[xt][2] *= r1;
                    acc[xt][3] *= r1;
                }
                u0 = v0;
                u1 = v1;
            }
        }
        pf_q6_issue(sm, S, N, B, p + 2, np, ahead, lane, w, nw);
        ahead = ahead == PF_RING - 1 ? 0 : ahead + 1;

        const int l = t * 16 + 4 * c;
        const uint32_t la0 = pf_u32(q0.ql + l, q0.mis), lb0 = pf_u32(q0.ql + 32 + l, q0.mis);
        const uint32_t la1 = pf_u32(q1.ql + l, q1.mis), lb1 = pf_u32(q1.ql + 32 + l, q1.mis);
        const uint32_t qh0 = pf_u32(q0.qh + l, q0.mis), qh1 = pf_u32(q1.qh + l, q1.mis);
#pragma unroll
        for (int g = 0; g < 4; g++) {
            const int ns = (g >> 1) * 4, sh = ((2 * g + t) & 3) * 8;
            const uint32_t v0 = ((((g & 1) ? lb0 : la0) >> ns) & 0x0F0F0F0Fu) |
                                (((qh0 >> (2 * g)) & 0x03030303u) << 4);
            const uint32_t v1 = ((((g & 1) ? lb1 : la1) >> ns) & 0x0F0F0F0Fu) |
                                (((qh1 >> (2 * g)) & 0x03030303u) << 4);
            const uint32_t n0 = b16_perm(v0, 0x4140), n2 = b16_perm(v0, 0x4342);
            const uint32_t n1 = b16_perm(v1, 0x4140), n3 = b16_perm(v1, 0x4342);
            const int s0 = (int8_t)((g < 2 ? q0.sa : q0.sb) >> sh);
            const int s1 = (int8_t)((g < 2 ? q1.sa : q1.sb) >> sh);
            if (SPLIT) {
                uint32_t e0, o0, e1, o1, f0, p0, f1, p1;
                pf_q6_pair((float)(s0 & ~1), e0, o0);
                pf_q6_pair((float)(s1 & ~1), e1, o1);
                pf_q6_pair((float)(s0 & 1), f0, p0);
                pf_q6_pair((float)(s1 & 1), f1, p1);
                const uint32_t a0 = pf_fma2(n0, e0, o0), a2 = pf_fma2(n2, e0, o0);
                const uint32_t a1 = pf_fma2(n1, e1, o1), a3 = pf_fma2(n3, e1, o1);
                const uint32_t z0 = pf_fma2(n0, f0, p0), z2 = pf_fma2(n2, f0, p0);
                const uint32_t z1 = pf_fma2(n1, f1, p1), z3 = pf_fma2(n3, f1, p1);
#pragma unroll
                for (int xt = 0; xt < XT; xt++) {
                    const uint64_t xv = reinterpret_cast<const uint64_t *>(sm->x[slot][xt][g][gr])[c];
                    b16_mma(acc[xt], a0, a1, a2, a3, (uint32_t)xv, (uint32_t)(xv >> 32));
                    b16_mma(acc[xt], z0, z1, z2, z3, (uint32_t)xv, (uint32_t)(xv >> 32));
                }
            } else {
                /* (n - 32) * 2^-24, a sum of subnormals: exact. */
                const uint32_t a0 = pf_fma2(n0, PF_ONE2, PF_M32), a2 = pf_fma2(n2, PF_ONE2, PF_M32);
                const uint32_t a1 = pf_fma2(n1, PF_ONE2, PF_M32), a3 = pf_fma2(n3, PF_ONE2, PF_M32);
                const float f0 = (float)s0, f1 = (float)s1;
#pragma unroll
                for (int xt = 0; xt < XT; xt++) {
                    const uint64_t xv = reinterpret_cast<const uint64_t *>(sm->x[slot][xt][g][gr])[c];
                    float m[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    b16_mma(m, a0, a1, a2, a3, (uint32_t)xv, (uint32_t)(xv >> 32));
                    acc[xt][0] = fmaf(f0, m[0], acc[xt][0]);
                    acc[xt][1] = fmaf(f0, m[1], acc[xt][1]);
                    acc[xt][2] = fmaf(f1, m[2], acc[xt][2]);
                    acc[xt][3] = fmaf(f1, m[3], acc[xt][3]);
                }
            }
        }
        slot = slot == PF_RING - 1 ? 0 : slot + 1;
    }
    b16_wait0();
#pragma unroll
    for (int xt = 0; xt < XT; xt++) {
        acc[xt][0] *= u0;
        acc[xt][1] *= u0;
        acc[xt][2] *= u1;
        acc[xt][3] *= u1;
    }
    pf_finish<XT>(acc, bias, out, N, B, b0, base + gr, c, flags);
}

#ifndef SLM_BS16_EMU
/* Shared memory is sized at launch: ptxas refuses more than 48 KB for a static
 * array, an SM has 164. The launch gives sizeof the kernel's pf_q*_smem, which
 * PF_SMEM_* repeats for the tables that cannot see the type. */
extern __shared__ __align__(16) uint8_t pf_smem[];
#define PF_KERNEL(name, body, smem_t)                                                             \
    __global__ void name(const half *x, const uint8_t *W, void *out, const float *bias, int K,    \
                         int N, int B, int flags)                                                 \
    {                                                                                             \
        body(x, W, out, bias, K, N, B, flags, threadIdx.x, threadIdx.y, blockIdx.x, blockIdx.y,   \
             reinterpret_cast<smem_t *>(pf_smem));                                                \
    }
typedef pf_q4_smem<8, 8> pf_q4_smem_8x8;
typedef pf_q4_smem<16, 6> pf_q4_smem_16x6;
typedef pf_q6_smem<8, 8> pf_q6_smem_8x8;
typedef pf_q6_smem<16, 6> pf_q6_smem_16x6;
PF_KERNEL(slm_mm_q4k_hmma_pf8, (pf_q4k_body<8, 8>), pf_q4_smem_8x8)
PF_KERNEL(slm_mm_q4k_hmma_pf16, (pf_q4k_body<16, 6>), pf_q4_smem_16x6)
PF_KERNEL(slm_mm_q6k_hmma_pf8, (pf_q6k_body<false, 8, 8>), pf_q6_smem_8x8)
PF_KERNEL(slm_mm_q6k_hmma_pf8s, (pf_q6k_body<true, 8, 8>), pf_q6_smem_8x8)
PF_KERNEL(slm_mm_q6k_hmma_pf16, (pf_q6k_body<false, 16, 6>), pf_q6_smem_16x6)
PF_KERNEL(slm_mm_q6k_hmma_pf16s, (pf_q6k_body<true, 16, 6>), pf_q6_smem_16x6)
#endif

/* Bytes of shared memory per CTA. */
#define PF_SMEM_Q4_8X8 45056
#define PF_SMEM_Q4_16X6 69632
#define PF_SMEM_Q6_8X8 65536
#define PF_SMEM_Q6_16X6 79872
static_assert(sizeof(pf_q4_smem<8, 8>) == PF_SMEM_Q4_8X8, "q4 8x8");
static_assert(sizeof(pf_q4_smem<16, 6>) == PF_SMEM_Q4_16X6, "q4 16x6");
static_assert(sizeof(pf_q6_smem<8, 8>) == PF_SMEM_Q6_8X8, "q6 8x8");
static_assert(sizeof(pf_q6_smem<16, 6>) == PF_SMEM_Q6_16X6, "q6 16x6");

#endif /* SLM_MM_PF_CU */
