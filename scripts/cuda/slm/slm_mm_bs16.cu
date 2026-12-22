/*
 * slm_mm_bs16.cu - prefill matmul with x in shared memory and 16 weight rows
 * per tile (#1166): out[B,N] = x[B,K] @ W[N,K]^T + bias[N].
 *
 * Contract, arguments and cbuf ABI of slm_mm_bs.cu: B in 9..64, x 16-byte
 * aligned, K a multiple of 256. Launch: block (32, nw, 1), grid
 * (ceil(N / (16 nw)), 1, 1), nw = 4..8 in flags bits 8..11. slm_prog.c picks
 * nw = ceil(N / 256) within 4..8, which keeps 13 to 16 CTAs for the 8 SMs down
 * to N = 769: 6 warps at N = 1536, 8 from N = 1793 up. A smaller N makes fewer
 * CTAs, 8 at N = 512.
 *
 * What differs from slm_mm_bs.cu. A weight is scale * n - offset (Q4_K) or
 * scale * (n - 32) (Q6_K) with one scale and offset per sub-block, so each
 * output needs the sum of x over every sub-block. slm_mm_bs.cu gets it from a
 * tile row of ones: every warp computes it again for every x tile, broadcasts
 * it with two shuffles per mma pair and applies it with one FMA per output and
 * sub-block. Here:
 *
 *   - The warp that loads an x tile computes its sub-block sums, once per CTA,
 *     with a few mma against a constant, and leaves them in shared memory.
 *   - The offsets of a whole block are applied at its end by an mma whose 16
 *     columns are sub-blocks: A holds the integer mins (Q4_K) or scales (Q6_K),
 *     B the sums.
 *   - Tile row 15 is free for weights: 16 rows per tile, not 15.
 *
 * Sums in FP16. A single FP16 value per sum fails the pass rule of
 * mm_bs16_check.h, on real weights too (the mutant "lo"): its rounding error is
 * up to 2^-11 of an offset term that is often larger than the output. Each sum
 * is therefore stored as two FP16 values, hi and lo = 2^11 (sum - hi). A Q4_K
 * block has 8 sub-blocks, so hi and lo fill the 16 columns of one mma; a Q6_K
 * block has 16 and takes two mma. A holds exact values, 2^11 smaller in the lo
 * columns. The means are stored, not the sums (1/32 and 1/16), so a large
 * activation cannot overflow FP16.
 *
 * Domain: any finite FP16 x. A mean is stored to within 2^-22 of itself or
 * 2^-36, whichever is larger. At the top, |sum - hi| is at most 16 (FP16's
 * largest values are 32 apart), so lo is at most 2^15 and does not overflow. At
 * the bottom, lo's smallest step of 2^-24 stands for 2^-35 of the mean. Without
 * the 2^11 (the mutant "floor") the error stops shrinking at 2^-25, and
 * activations of +-6e-4 and below fail the pass rule.
 *
 * Buffers. As in slm_mm_bs.cu, x has two sets and one barrier per pass. The
 * sums have two sets as well, one per block: they are read after the last pass
 * of their block, when another warp may already be in the next one.
 *
 * Host emulation: with SLM_BS16_EMU defined, mm_bs16_emu_test.cpp supplies the
 * b16_* primitives and runs the bodies lane by lane (make test-mm-bs16-emu).
 */
#ifndef SLM_MM_BS16_CU
#define SLM_MM_BS16_CU

#include <cmath>
#include <cstdint>

#ifndef SLM_BS16_EMU
#include "slm_common.cuh"

#define B16_FN SLM_INL

B16_FN void b16_mma(float (&c)[4], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                    uint32_t b0, uint32_t b1)
{
    slm_mma(c[0], c[1], c[2], c[3], a0, a1, a2, a3, b0, b1);
}
B16_FN void b16_sync() { __syncthreads(); }
B16_FN slm_x16 b16_ld16(const void *p) { return *reinterpret_cast<const slm_x16 *>(p); }
#endif

#define B16_ROWS 16      /* weight rows per warp */
#define B16_XT 8         /* x tiles of 8 batch rows */
#define B16_Q4_BLOCK 144 /* bytes: header 16, nibbles 128 */
#define B16_Q6_BLOCK 210 /* bytes: ql 128, qh 64, scales 16, d 2 */
#define B16_N4 0x000F000Fu
#define B16_N6 0x003F003Fu
#define B16_2P24 16777216.0f    /* raw FP16 bits n below 1024 are n * 2^-24 */
#define B16_INV32 0x28002800u   /* FP16 1/32, twice */
#define B16_INV16 0x2C002C00u   /* FP16 1/16, twice */
#define B16_NW(flags) (((flags) >> 8) & 0xF)

#define B16_LO 2048.0f          /* the remainder of a mean is stored times 2^11 */

/* A mean as two FP16 values: hi in the low half, the remainder in the high. */
B16_FN uint32_t b16_split(float v)
{
    const uint32_t hi = slm_f2h(v);
    return hi | (slm_f2h((v - slm_h2f(hi)) * B16_LO) << 16);
}

/* Two FP16 values from floats. */
B16_FN uint32_t b16_2h(float a, float b)
{
    return slm_f2h(a) | (slm_f2h(b) << 16);
}

/* Store the accumulators: acc[xt][0..1] rows r0, acc[xt][2..3] rows r0 + 8. */
B16_FN void b16_finish(const float (&acc)[B16_XT][4], const float *bias, void *out, int N, int B,
                       int r0, int c, int flags)
{
    const int r1 = r0 + 8;
    const bool has0 = r0 < N, has1 = r1 < N;
    const float bias0 = (bias && has0) ? bias[r0] : 0.0f;
    const float bias1 = (bias && has1) ? bias[r1] : 0.0f;
#pragma unroll
    for (int xt = 0; xt < B16_XT; xt++) {
        const int n0 = xt * 8 + 2 * c, n1 = n0 + 1;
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

/* ---- Q4_K: 8 sub-blocks of 32 elements per block ---- */

struct b16_q4_smem {
    /* [set][x tile][group][lane][nibble]: 8 elements, paired for bytes 0,2 1,3. */
    slm_x16 x[2][B16_XT][8][4][2];
    /* [set][x tile][batch][sub-block pair][hi, lo]: means of two sub-blocks. */
    uint32_t s[2][B16_XT][8][4][2];
};

/* Elements (0,2) (1,3) (4,6) (5,7), as the weight registers pair them. */
B16_FN slm_x16 b16_pair(const slm_x16 &v)
{
    return {(v.w0 & 0xFFFFu) | (v.w1 << 16), (v.w0 >> 16) | (v.w1 & 0xFFFF0000u),
            (v.w2 & 0xFFFFu) | (v.w3 << 16), (v.w2 >> 16) | (v.w3 & 0xFFFF0000u)};
}

/* Publish one x tile of pass j (sub-blocks 2j and 2j+1) and its means. */
B16_FN void b16_q4_put(b16_q4_smem *sm, int set, int bset, int xt, int j, int g, int c,
                       const slm_x16 &xl, const slm_x16 &xh)
{
    const slm_x16 pl = b16_pair(xl), ph = b16_pair(xh);
    sm->x[set][xt][g][c][0] = pl;
    sm->x[set][xt][g][c][1] = ph;
    float m0[4] = {0.0f, 0.0f, 0.0f, 0.0f}, m1[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    b16_mma(m0, B16_INV32, B16_INV32, B16_INV32, B16_INV32, pl.w0, pl.w1);
    b16_mma(m0, B16_INV32, B16_INV32, B16_INV32, B16_INV32, pl.w2, pl.w3);
    b16_mma(m1, B16_INV32, B16_INV32, B16_INV32, B16_INV32, ph.w0, ph.w1);
    b16_mma(m1, B16_INV32, B16_INV32, B16_INV32, B16_INV32, ph.w2, ph.w3);
    /* Every C row holds the same means: rows 0 and 1 store batches 2c, 2c+1. */
    if (g < 2) {
        const uint32_t a = b16_split(g ? m0[1] : m0[0]);
        const uint32_t b = b16_split(g ? m1[1] : m1[0]);
        uint32_t *d = sm->s[bset][xt][2 * c + g][j];
        d[0] = (a & 0xFFFFu) | (b << 16);
        d[1] = (a >> 16) | (b & 0xFFFF0000u);
    }
}

/* Factor of sub-block is: 2^24 * d * scale (ggml's 6-bit packing). */
B16_FN float b16_q4_scale(uint32_t w1, uint32_t w3, int is, float d)
{
    const int s = (is & 3) * 8;
    const uint32_t sc = is < 4 ? (w1 >> s) & 0x3Fu
                               : ((w3 >> s) & 0x0Fu) | (((w1 >> s) >> 2) & 0x30u);
    return B16_2P24 * d * (float)sc;
}

/* The mins of sub-blocks 2c and 2c+1, one per half. */
B16_FN uint32_t b16_q4_mins(uint32_t w2, uint32_t w3, int c)
{
    const uint32_t m = c < 2 ? w2 & 0x3F3F3F3Fu
                             : ((w3 >> 4) & 0x0F0F0F0Fu) | ((w2 >> 2) & 0x30303030u);
    const uint32_t p = m >> (16 * (c & 1));
    return (p & 0x3Fu) | ((p << 8) & 0x3F0000u);
}

/* The same mins as FP16 values, times 2^-9. */
B16_FN uint32_t b16_q4_hi(uint32_t m)
{
    return b16_2h((float)(m & 0xFFFFu) / 512.0f, (float)(m >> 16) / 512.0f);
}

B16_FN void b16_q4k_body(const half *x, const uint8_t *W, void *out, const float *bias, int K,
                         int N, int B, int flags, int lane, int w, int cta, b16_q4_smem *sm)
{
    const int nw = B16_NW(flags);
    const int g = lane >> 2, c = lane & 3;
    const int nb = K >> 8;
    const size_t row_bytes = (size_t)nb * B16_Q4_BLOCK;
    const int r0 = (cta * nw + w) * B16_ROWS + g, r1 = r0 + 8;
    const bool has0 = r0 < N, has1 = r1 < N;
    const uint8_t *w0 = W + (has0 ? (size_t)r0 : 0) * row_bytes;
    const uint8_t *w1 = W + (has1 ? (size_t)r1 : 0) * row_bytes;
    /* Eight x tiles for nw >= 4 warps: warp w loads tile w, and w + nw if any. */
    const int t1 = w + nw;
    const bool two = t1 < B16_XT;
    const int bat0 = w * 8 + g, bat1 = t1 * 8 + g;
    const bool act0 = bat0 < B, act1 = two && bat1 < B;
    const half *xr0 = x + (size_t)bat0 * K + 8 * c;
    const half *xr1 = x + (size_t)bat1 * K + 8 * c;
    int set = 0, bset = 0;

    float acc[B16_XT][4];
#pragma unroll
    for (int xt = 0; xt < B16_XT; xt++) {
#pragma unroll
        for (int i = 0; i < 4; i++) {
            acc[xt][i] = 0.0f;
        }
    }

    for (int b = 0; b < nb; b++) {
        const uint8_t *blk0 = w0 + b * B16_Q4_BLOCK;
        const uint8_t *blk1 = w1 + b * B16_Q4_BLOCK;
        const slm_x16 h0 = b16_ld16(blk0);
        const slm_x16 h1 = b16_ld16(blk1);
        const float d0 = slm_h2f(h0.w0 & 0xFFFFu), d1 = slm_h2f(h1.w0 & 0xFFFFu);

        for (int j = 0; j < 4; j++) {
            const int e = (b << 8) + (j << 6);
            slm_x16 xl0 = {0, 0, 0, 0}, xh0 = {0, 0, 0, 0};
            slm_x16 xl1 = {0, 0, 0, 0}, xh1 = {0, 0, 0, 0};
            if (act0) {
                xl0 = b16_ld16(xr0 + e);
                xh0 = b16_ld16(xr0 + e + 32);
            }
            if (act1) {
                xl1 = b16_ld16(xr1 + e);
                xh1 = b16_ld16(xr1 + e + 32);
            }
            const uint64_t q0 = *reinterpret_cast<const uint64_t *>(blk0 + 16 + (j << 5) + 8 * c);
            const uint64_t q1 = *reinterpret_cast<const uint64_t *>(blk1 + 16 + (j << 5) + 8 * c);
            b16_q4_put(sm, set, bset, w, j, g, c, xl0, xh0);
            if (two) {
                b16_q4_put(sm, set, bset, t1, j, g, c, xl1, xh1);
            }
            b16_sync();

            const uint32_t u0a = (uint32_t)q0, u0b = (uint32_t)(q0 >> 32);
            const uint32_t u1a = (uint32_t)q1, u1b = (uint32_t)(q1 >> 32);
#pragma unroll
            for (int hi = 0; hi < 2; hi++) {
                const int ns = hi * 4;
                const uint32_t a0a = (u0a >> ns) & B16_N4, a2a = (u0a >> (ns + 8)) & B16_N4;
                const uint32_t a1a = (u1a >> ns) & B16_N4, a3a = (u1a >> (ns + 8)) & B16_N4;
                const uint32_t a0b = (u0b >> ns) & B16_N4, a2b = (u0b >> (ns + 8)) & B16_N4;
                const uint32_t a1b = (u1b >> ns) & B16_N4, a3b = (u1b >> (ns + 8)) & B16_N4;
                const float k0 = b16_q4_scale(h0.w1, h0.w3, 2 * j + hi, d0);
                const float k1 = b16_q4_scale(h1.w1, h1.w3, 2 * j + hi, d1);
#pragma unroll
                for (int xt = 0; xt < B16_XT; xt++) {
                    const slm_x16 xv = sm->x[set][xt][g][c][hi];
                    float h[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                    b16_mma(h, a0a, a1a, a2a, a3a, xv.w0, xv.w1);
                    b16_mma(h, a0b, a1b, a2b, a3b, xv.w2, xv.w3);
                    acc[xt][0] = fmaf(k0, h[0], acc[xt][0]);
                    acc[xt][1] = fmaf(k0, h[1], acc[xt][1]);
                    acc[xt][2] = fmaf(k1, h[2], acc[xt][2]);
                    acc[xt][3] = fmaf(k1, h[3], acc[xt][3]);
                }
            }
            set ^= 1;
        }

        /* Offsets of the block: -dmin * min * 32 * mean, over its 8 sub-blocks.
         * A holds min * 2^-9 for hi, and min * 2^-20 (raw bits) for lo. */
        const uint32_t m0 = b16_q4_mins(h0.w2, h0.w3, c), m1 = b16_q4_mins(h1.w2, h1.w3, c);
        const uint32_t p0 = b16_q4_hi(m0), p1 = b16_q4_hi(m1);
        const float o0 = -32.0f * 512.0f * slm_h2f(h0.w0 >> 16);
        const float o1 = -32.0f * 512.0f * slm_h2f(h1.w0 >> 16);
#pragma unroll
        for (int xt = 0; xt < B16_XT; xt++) {
            const uint32_t *s = sm->s[bset][xt][g][c];
            float h[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            b16_mma(h, p0, p1, m0 << 4, m1 << 4, s[0], s[1]);
            acc[xt][0] = fmaf(o0, h[0], acc[xt][0]);
            acc[xt][1] = fmaf(o0, h[1], acc[xt][1]);
            acc[xt][2] = fmaf(o1, h[2], acc[xt][2]);
            acc[xt][3] = fmaf(o1, h[3], acc[xt][3]);
        }
        bset ^= 1;
    }
    b16_finish(acc, bias, out, N, B, r0, c, flags);
}

/* ---- Q6_K: 16 sub-blocks of 16 elements per block ---- */

struct b16_q6_smem {
    /* [set][x tile][sub-group][group][lane]: 4 elements, (0,2) low, (1,3) high.
     * The sub-group comes before the lane so that nvcc loads one per LDS: two in
     * one 128-bit load stay live over the whole pass and take 147 registers,
     * which leaves room for one CTA of 8 warps per SM instead of two (110). */
    uint64_t x[2][B16_XT][4][8][4];
    /* [set][x tile][batch][hi, lo][sub-block]: FP16 means. */
    uint16_t s[2][B16_XT][8][2][16];
};

/* 32 bits at a 2-byte aligned address. */
B16_FN uint32_t b16_u32(const uint8_t *p)
{
    return (uint32_t)*reinterpret_cast<const uint16_t *>(p) |
           ((uint32_t)*reinterpret_cast<const uint16_t *>(p + 2) << 16);
}

/* Publish one x tile of pass (h, t), sub-blocks 8h + 2g + t for g = 0..3, and
 * its means. ones[g] is 1/16 in the tile rows that sum sub-group g, else 0. */
B16_FN void b16_q6_put(b16_q6_smem *sm, int set, int bset, int xt, int ht, int gr, int c,
                       const uint32_t (&ones)[4], const uint64_t (&xv)[4])
{
    float m[4] = {0.0f, 0.0f, 0.0f, 0.0f};
#pragma unroll
    for (int g = 0; g < 4; g++) {
        const uint32_t x0 = (uint32_t)xv[g], x1 = (uint32_t)(xv[g] >> 32);
        const uint32_t p0 = (x0 & 0xFFFFu) | (x1 << 16), p1 = (x0 >> 16) | (x1 & 0xFFFF0000u);
        sm->x[set][xt][g][gr][c] = (uint64_t)p0 | ((uint64_t)p1 << 32);
        b16_mma(m, ones[g], ones[g], ones[g], ones[g], p0, p1);
    }
    const int hi4 = gr >> 2;
    const uint32_t v = b16_split(hi4 ? m[1] : m[0]);
    const int sb = ht + 2 * (gr & 3);
    sm->s[bset][xt][2 * c + hi4][0][sb] = (uint16_t)v;
    sm->s[bset][xt][2 * c + hi4][1][sb] = (uint16_t)(v >> 16);
}

/* Two int8 scales times f as FP16. */
B16_FN uint32_t b16_q6_scales(uint32_t s, float f)
{
    return b16_2h((float)(int8_t)s * f, (float)(int8_t)(s >> 8) * f);
}

B16_FN void b16_q6k_body(const half *x, const uint8_t *W, void *out, const float *bias, int K,
                         int N, int B, int flags, int lane, int w, int cta, b16_q6_smem *sm)
{
    const int nw = B16_NW(flags);
    const int gr = lane >> 2, c = lane & 3;
    const int nb = K >> 8;
    const size_t row_bytes = (size_t)nb * B16_Q6_BLOCK;
    const int r0 = (cta * nw + w) * B16_ROWS + gr, r1 = r0 + 8;
    const bool has0 = r0 < N, has1 = r1 < N;
    const uint8_t *w0 = W + (has0 ? (size_t)r0 : 0) * row_bytes;
    const uint8_t *w1 = W + (has1 ? (size_t)r1 : 0) * row_bytes;
    const int t1 = w + nw;
    const bool two = t1 < B16_XT;
    const int bat0 = w * 8 + gr, bat1 = t1 * 8 + gr;
    const bool act0 = bat0 < B, act1 = two && bat1 < B;
    const half *xr0 = x + (size_t)bat0 * K + 4 * c;
    const half *xr1 = x + (size_t)bat1 * K + 4 * c;
    uint32_t ones[4];
#pragma unroll
    for (int g = 0; g < 4; g++) {
        ones[g] = (gr & 3) == g ? B16_INV16 : 0u;
    }
    int set = 0, bset = 0;

    float acc[B16_XT][4];
#pragma unroll
    for (int xt = 0; xt < B16_XT; xt++) {
#pragma unroll
        for (int i = 0; i < 4; i++) {
            acc[xt][i] = 0.0f;
        }
    }

    for (int b = 0; b < nb; b++) {
        const uint8_t *blk0 = w0 + b * B16_Q6_BLOCK;
        const uint8_t *blk1 = w1 + b * B16_Q6_BLOCK;
        const float d0 = slm_h2f(*reinterpret_cast<const uint16_t *>(blk0 + 208));
        const float d1 = slm_h2f(*reinterpret_cast<const uint16_t *>(blk1 + 208));
        uint32_t sc0[2], sc1[2]; /* this lane's two columns of scales, per half */

#pragma unroll 1
        for (int h = 0; h < 2; h++) {
            const uint32_t s0a = b16_u32(blk0 + 192 + h * 8), s0b = b16_u32(blk0 + 196 + h * 8);
            const uint32_t s1a = b16_u32(blk1 + 192 + h * 8), s1b = b16_u32(blk1 + 196 + h * 8);
            const uint32_t p0 = (c < 2 ? s0a : s0b) >> (16 * (c & 1));
            const uint32_t p1 = (c < 2 ? s1a : s1b) >> (16 * (c & 1));
            if (h == 0) {
                sc0[0] = p0;
                sc1[0] = p1;
            } else {
                sc0[1] = p0;
                sc1[1] = p1;
            }

#pragma unroll 1
            for (int t = 0; t < 2; t++) {
                const int e = (b << 8) + h * 128 + t * 16;
                uint64_t xv0[4], xv1[4];
#pragma unroll
                for (int g = 0; g < 4; g++) {
                    xv0[g] = 0;
                    xv1[g] = 0;
                    if (act0) {
                        xv0[g] = *reinterpret_cast<const uint64_t *>(xr0 + e + g * 32);
                    }
                    if (act1) {
                        xv1[g] = *reinterpret_cast<const uint64_t *>(xr1 + e + g * 32);
                    }
                }
                const int l = t * 16 + 4 * c;
                const uint32_t la0 = b16_u32(blk0 + h * 64 + l);
                const uint32_t lb0 = b16_u32(blk0 + h * 64 + 32 + l);
                const uint32_t qh0 = b16_u32(blk0 + 128 + h * 32 + l);
                const uint32_t la1 = b16_u32(blk1 + h * 64 + l);
                const uint32_t lb1 = b16_u32(blk1 + h * 64 + 32 + l);
                const uint32_t qh1 = b16_u32(blk1 + 128 + h * 32 + l);
                b16_q6_put(sm, set, bset, w, 8 * h + t, gr, c, ones, xv0);
                if (two) {
                    b16_q6_put(sm, set, bset, t1, 8 * h + t, gr, c, ones, xv1);
                }
                b16_sync();

#pragma unroll
                for (int g = 0; g < 4; g++) {
                    const int ns = (g >> 1) * 4;
                    const uint32_t v0 = ((((g & 1) ? lb0 : la0) >> ns) & 0x0F0F0F0Fu) |
                                        (((qh0 >> (2 * g)) & 0x03030303u) << 4);
                    const uint32_t v1 = ((((g & 1) ? lb1 : la1) >> ns) & 0x0F0F0F0Fu) |
                                        (((qh1 >> (2 * g)) & 0x03030303u) << 4);
                    const uint32_t a0 = v0 & B16_N6, a2 = (v0 >> 8) & B16_N6;
                    const uint32_t a1 = v1 & B16_N6, a3 = (v1 >> 8) & B16_N6;
                    const int sh = ((2 * g + t) & 3) * 8;
                    const float f0 = B16_2P24 * d0 * (float)(int8_t)((g < 2 ? s0a : s0b) >> sh);
                    const float f1 = B16_2P24 * d1 * (float)(int8_t)((g < 2 ? s1a : s1b) >> sh);
#pragma unroll
                    for (int xt = 0; xt < B16_XT; xt++) {
                        const uint64_t xv = sm->x[set][xt][g][gr][c];
                        float m[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                        b16_mma(m, a0, a1, a2, a3, (uint32_t)xv, (uint32_t)(xv >> 32));
                        acc[xt][0] = fmaf(f0, m[0], acc[xt][0]);
                        acc[xt][1] = fmaf(f0, m[1], acc[xt][1]);
                        acc[xt][2] = fmaf(f1, m[2], acc[xt][2]);
                        acc[xt][3] = fmaf(f1, m[3], acc[xt][3]);
                    }
                }
                set ^= 1;
            }
        }

        /* Offsets of the block: -32 * d * scale * 16 * mean, 16 sub-blocks. */
        uint32_t a[2][4]; /* for hi, and 2^11 smaller for lo */
#pragma unroll
        for (int part = 0; part < 2; part++) {
            const float f = part ? 1.0f / B16_LO : 1.0f;
            a[part][0] = b16_q6_scales(sc0[0], f);
            a[part][1] = b16_q6_scales(sc1[0], f);
            a[part][2] = b16_q6_scales(sc0[1], f);
            a[part][3] = b16_q6_scales(sc1[1], f);
        }
        const float o0 = -512.0f * d0, o1 = -512.0f * d1;
#pragma unroll
        for (int xt = 0; xt < B16_XT; xt++) {
            const uint16_t (&s)[2][16] = sm->s[bset][xt][gr];
            float m[4] = {0.0f, 0.0f, 0.0f, 0.0f};
#pragma unroll
            for (int part = 0; part < 2; part++) {
                b16_mma(m, a[part][0], a[part][1], a[part][2], a[part][3],
                        *reinterpret_cast<const uint32_t *>(&s[part][2 * c]),
                        *reinterpret_cast<const uint32_t *>(&s[part][2 * c + 8]));
            }
            acc[xt][0] = fmaf(o0, m[0], acc[xt][0]);
            acc[xt][1] = fmaf(o0, m[1], acc[xt][1]);
            acc[xt][2] = fmaf(o1, m[2], acc[xt][2]);
            acc[xt][3] = fmaf(o1, m[3], acc[xt][3]);
        }
        bset ^= 1;
    }
    b16_finish(acc, bias, out, N, B, r0, c, flags);
}

#ifndef SLM_BS16_EMU
__global__ void slm_mm_q4k_hmma_bs16(const half *x, const uint8_t *W, void *out, const float *bias,
                                     int K, int N, int B, int flags)
{
    __shared__ __align__(16) b16_q4_smem sm;
    b16_q4k_body(x, W, out, bias, K, N, B, flags, threadIdx.x, threadIdx.y, blockIdx.x, &sm);
}

__global__ void slm_mm_q6k_hmma_bs16(const half *x, const uint8_t *W, void *out, const float *bias,
                                     int K, int N, int B, int flags)
{
    __shared__ __align__(16) b16_q6_smem sm;
    b16_q6k_body(x, W, out, bias, K, N, B, flags, threadIdx.x, threadIdx.y, blockIdx.x, &sm);
}
#endif

#endif /* SLM_MM_BS16_CU */
