/*
 * trial_mm_ahead.cu - trial, not in the operator library: slm_mm_q4k_hmma_bs
 * with every global read turned into a cp.async that is issued some passes
 * before it is needed (#1166).
 *
 * Why. On the board a pass of slm_mm_q4k_hmma_bs (64 elements of K) takes about
 * 4,400 GPU cycles with two CTAs on an SM and 3,300 with one, against about
 * 1,600 and 800 cycles to issue its instructions. Each pass starts by loading x
 * and its weights into registers, and a barrier then holds all eight warps
 * until the slowest load is back. Here pass p waits only for copies issued in
 * pass p - AHEAD, while the passes between keep the tensor cores busy.
 *
 * Launch as slm_mm_q4k_hmma_bs: same arguments, B 9..64, block (32, 8, 1), grid
 * ceil(N / rows per CTA). W and x are 16-byte aligned (GGUF pads tensors to 32;
 * a Q4_K row is a multiple of 144 bytes).
 *
 *   AHEAD 0   copies of pass p issued in pass p: no load-ahead, for comparison
 *   AHEAD 1   issued one pass before
 *   AHEAD 2   issued two passes before
 *   R16 false slm_mm_bs.cu's arithmetic: 15 weight rows and a row of ones per
 *             tile, 120 rows per CTA
 *   R16 true  slm_mm_bs16.cu's: 16 weight rows, x means once per CTA, offsets
 *             by one mma per block, 128 rows per CTA. The means of a block are
 *             applied one barrier after its last pass, in the next block.
 *
 * Rings. x and weights have AHEAD + 1 slots of one pass (two for AHEAD 0). The
 * copy for pass p + AHEAD goes into the slot of pass p - 1, after the barrier of
 * pass p, which every warp reaches only when it is done with pass p - 1. Block
 * headers have two sets and are read by their own warp only.
 *
 * x stays as it lies in memory: the pairing that slm_mm_bs.cu gives to x (bytes
 * 0 and 2, 1 and 3) moves to the weights, one byte permute per register.
 *
 * With SLM_AHEAD_EMU defined the emulator supplies the pa_* primitives.
 */
#ifndef TRIAL_MM_AHEAD_CU
#define TRIAL_MM_AHEAD_CU

#include <cmath>
#include <cstdint>

#ifndef SLM_AHEAD_EMU
#include "slm_common.cuh"
#define PA_FN SLM_INL
PA_FN void pa_mma(float (&c)[4], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t b0,
                  uint32_t b1)
{
    slm_mma(c[0], c[1], c[2], c[3], a0, a1, a2, a3, b0, b1);
}
PA_FN void pa_sync() { __syncthreads(); }
PA_FN void pa_syncwarp() { __syncwarp(); }
PA_FN float pa_shfl(float v, int lane) { return __shfl_sync(0xFFFFFFFFu, v, lane); }
PA_FN void pa_cp16(void *dst, const void *src)
{
    const uint32_t d = (uint32_t)__cvta_generic_to_shared(dst);
    __asm__ volatile("cp.async.cg.shared.global [%0], [%1], 16;\n" ::"r"(d), "l"(src));
}
PA_FN void pa_commit() { __asm__ volatile("cp.async.commit_group;\n" ::); }
template <int N> PA_FN void pa_wait()
{
    __asm__ volatile("cp.async.wait_group %0;\n" ::"n"(N));
}
PA_FN uint32_t pa_perm(uint32_t v, uint32_t s) { return __byte_perm(v, 0u, s); }
#endif

#define PA_WARPS 8
#define PA_N4 0x0F0F0F0Fu
#define PA_2P24 16777216.0f
#define PA_INV32 0x28002800u /* FP16 1/32, twice */
#define PA_ONE2 0x3C003C00u  /* FP16 1.0, twice */

template <int AHEAD, bool R16> struct pa_smem {
    static constexpr int ring = AHEAD == 0 ? 2 : AHEAD + 1;
    slm_x16 x[ring][8][2][8][4]; /* [slot][x tile][nibble][batch][lane c] */
    slm_x16 w[ring][PA_WARPS][16][2]; /* [slot][warp][tile row][16 bytes] */
    slm_x16 h[2][PA_WARPS][16];       /* [block & 1][warp][tile row] */
    /* [block & 1][x tile][batch][sub-block pair][hi, lo], as slm_mm_bs16.cu. */
    uint32_t s[R16 ? 2 : 1][R16 ? 8 : 1][8][4][2];
};

PA_FN uint32_t pa_split(float v)
{
    const uint32_t hi = slm_f2h(v);
    return hi | (slm_f2h(v - slm_h2f(hi)) << 16);
}

/* 6-bit scale and min of sub-block is, from header words 1 to 3. */
PA_FN void pa_header(uint32_t w1, uint32_t w2, uint32_t w3, int is, uint32_t &sc, uint32_t &mn)
{
    const int s = (is & 3) * 8;
    if (is < 4) {
        sc = (w1 >> s) & 0x3Fu;
        mn = (w2 >> s) & 0x3Fu;
    } else {
        sc = ((w3 >> s) & 0x0Fu) | (((w1 >> s) >> 2) & 0x30u);
        mn = ((w3 >> (s + 4)) & 0x0Fu) | (((w2 >> s) >> 2) & 0x30u);
    }
}

/* The mins of sub-blocks 2c and 2c + 1, one per half. */
PA_FN uint32_t pa_mins(uint32_t w2, uint32_t w3, int c)
{
    const uint32_t m = c < 2 ? w2 & 0x3F3F3F3Fu
                             : ((w3 >> 4) & 0x0F0F0F0Fu) | ((w2 >> 2) & 0x30303030u);
    const uint32_t p = m >> (16 * (c & 1));
    return (p & 0x3Fu) | ((p << 8) & 0x3F0000u);
}

/* What one lane copies in every pass, fixed for the launch. */
struct pa_src {
    const uint8_t *x, *w, *h;
    bool ax, aw, ah;
};

/* Issue the copies of pass p and close their group, empty past the end of K. */
template <int AHEAD, bool R16>
PA_FN void pa_issue(pa_smem<AHEAD, R16> *sm, const pa_src &S, int p, int np, int slot, int lane,
                    int w)
{
    if (p < np) {
        const int g = lane >> 2, c = lane & 3;
        if (S.ax) {
            pa_cp16(&sm->x[slot][w][0][g][c], S.x + p * 128);
            pa_cp16(&sm->x[slot][w][1][g][c], S.x + p * 128 + 64);
        }
        const uint32_t bo = (uint32_t)(p >> 2) * 144u;
        if (S.aw) {
            pa_cp16(&sm->w[slot][w][lane >> 1][lane & 1], S.w + bo + (p & 3) * 32);
        }
        if ((p & 3) == 0 && S.ah) {
            pa_cp16(&sm->h[(p >> 2) & 1][w][lane & 15], S.h + bo);
        }
    }
    pa_commit();
}

template <int AHEAD, bool R16>
PA_FN void pa_q4k_body(const half *x, const uint8_t *W, void *out, const float *bias, int K, int N,
                       int B, int flags, int lane, int w, int cta, pa_smem<AHEAD, R16> *sm)
{
    constexpr int ring = pa_smem<AHEAD, R16>::ring, rows = R16 ? 16 : 15;
    const int g = lane >> 2, c = lane & 3;
    const int nb = K >> 8, np = nb * 4;
    const size_t row_bytes = (size_t)nb * 144;
    const int base = (cta * PA_WARPS + w) * rows;
    const int r0 = base + g, r1 = r0 + 8;
    const bool has0 = r0 < N, has1 = (R16 || g < 7) && r1 < N;
    const uint32_t keep1 = (R16 || g < 7) ? 0xFFFFFFFFu : 0u;
    const uint32_t one1 = (R16 || g < 7) ? 0u : PA_ONE2;

    pa_src S;
    const int bat = w * 8 + g, wr = lane >> 1, hr = lane & 15;
    S.ax = bat < B;
    S.aw = wr < rows && base + wr < N;
    S.ah = lane < 16 && hr < rows && base + hr < N;
    S.x = (const uint8_t *)(x + (size_t)(S.ax ? bat : 0) * K + 8 * c);
    S.w = W + (size_t)(S.aw ? base + wr : 0) * row_bytes + 16 + 16 * (lane & 1);
    S.h = W + (size_t)(S.ah ? base + hr : 0) * row_bytes;
    /* Batches past B are not copied: each is a column of its own in the mma, and
     * its outputs are not stored. */

    float acc[8][4];
#pragma unroll
    for (int xt = 0; xt < 8; xt++) {
#pragma unroll
        for (int i = 0; i < 4; i++) {
            acc[xt][i] = 0.0f;
        }
    }

    int slot = 0, ahead = 0; /* slots of pass p and of the next pass to issue */
#pragma unroll
    for (int p = 0; p < AHEAD; p++) {
        pa_issue<AHEAD, R16>(sm, S, p, np, p, lane, w);
        ahead = p + 1;
    }

    slm_x16 h0 = {0, 0, 0, 0}, h1 = {0, 0, 0, 0};
    float d0 = 0.0f, d1 = 0.0f, n0 = 0.0f, n1 = 0.0f;
    const int last = np + (R16 ? 1 : 0); /* one more barrier for the last offsets */
    for (int p = 0; p < last; p++) {
        const int b = p >> 2, j = p & 3;
        if (AHEAD == 0) {
            pa_issue<AHEAD, R16>(sm, S, p, np, slot, lane, w);
        }
        pa_wait<(AHEAD > 0 ? AHEAD - 1 : 0)>();
        pa_sync();
        if (AHEAD > 0) {
            pa_issue<AHEAD, R16>(sm, S, p + AHEAD, np, ahead, lane, w);
            ahead = ahead + 1 == ring ? 0 : ahead + 1;
        }

        if (R16 && j == 0 && p > 0) {
            /* The header of block b - 1: its set is refilled for block b + 1,
             * after this pass at the earliest. */
            const slm_x16 e0 = sm->h[(b - 1) & 1][w][g], e1 = sm->h[(b - 1) & 1][w][g + 8];
            const uint32_t pm0 = pa_mins(e0.w2, e0.w3, c), pm1 = pa_mins(e1.w2, e1.w3, c);
            const float po0 = -32.0f * PA_2P24 * slm_h2f(e0.w0 >> 16);
            const float po1 = -32.0f * PA_2P24 * slm_h2f(e1.w0 >> 16);
#pragma unroll
            for (int xt = 0; xt < 8; xt++) {
                const uint32_t *s = sm->s[(b - 1) & 1][xt][g][c];
                float h[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                pa_mma(h, pm0, pm1, pm0, pm1, s[0], s[1]);
                acc[xt][0] = fmaf(po0, h[0], acc[xt][0]);
                acc[xt][1] = fmaf(po0, h[1], acc[xt][1]);
                acc[xt][2] = fmaf(po1, h[2], acc[xt][2]);
                acc[xt][3] = fmaf(po1, h[3], acc[xt][3]);
            }
        }
        if (R16 && p == np) {
            break;
        }
        if (R16) {
            /* Means of this warp's x tile, read one barrier or more later. */
            const slm_x16 vl = sm->x[slot][w][0][g][c], vh = sm->x[slot][w][1][g][c];
            float ml[4] = {0.0f, 0.0f, 0.0f, 0.0f}, mh[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            pa_mma(ml, PA_INV32, PA_INV32, PA_INV32, PA_INV32, vl.w0, vl.w1);
            pa_mma(ml, PA_INV32, PA_INV32, PA_INV32, PA_INV32, vl.w2, vl.w3);
            pa_mma(mh, PA_INV32, PA_INV32, PA_INV32, PA_INV32, vh.w0, vh.w1);
            pa_mma(mh, PA_INV32, PA_INV32, PA_INV32, PA_INV32, vh.w2, vh.w3);
            if (g < 2) {
                const uint32_t a = pa_split(g ? ml[1] : ml[0]), e = pa_split(g ? mh[1] : mh[0]);
                uint32_t *s = sm->s[b & 1][w][2 * c + g][j];
                s[0] = (a & 0xFFFFu) | (e << 16);
                s[1] = (a >> 16) | (e & 0xFFFF0000u);
            }
        }

        /* With R16 the header is read again in every pass: held in registers
         * over the loop it costs the second CTA per SM (134 against 103). */
        if (R16 || j == 0) {
            h0 = sm->h[b & 1][w][g];
            h1 = sm->h[b & 1][w][g + 8];
            d0 = PA_2P24 * slm_h2f(h0.w0 & 0xFFFFu);
            n0 = slm_h2f(h0.w0 >> 16);
            d1 = keep1 ? PA_2P24 * slm_h2f(h1.w0 & 0xFFFFu) : 0.0f;
            n1 = keep1 ? slm_h2f(h1.w0 >> 16) : 0.0f;
        }
        const uint64_t q0 = *(const uint64_t *)((const uint8_t *)sm->w[slot][w][g] + 8 * c);
        const uint64_t q1 = *(const uint64_t *)((const uint8_t *)sm->w[slot][w][g + 8] + 8 * c);
        const uint32_t u0a = (uint32_t)q0, u0b = (uint32_t)(q0 >> 32);
        const uint32_t u1a = (uint32_t)q1 & keep1, u1b = (uint32_t)(q1 >> 32) & keep1;
#pragma unroll
        for (int hi = 0; hi < 2; hi++) {
            const int ns = hi * 4;
            const uint32_t v0a = (u0a >> ns) & PA_N4, v0b = (u0b >> ns) & PA_N4;
            const uint32_t v1a = (u1a >> ns) & PA_N4, v1b = (u1b >> ns) & PA_N4;
            /* Elements (0,1) and (2,3) of each word, raw FP16 subnormals. */
            const uint32_t a0a = pa_perm(v0a, 0x4140), a2a = pa_perm(v0a, 0x4342);
            const uint32_t a0b = pa_perm(v0b, 0x4140), a2b = pa_perm(v0b, 0x4342);
            const uint32_t a1a = one1 | pa_perm(v1a, 0x4140), a3a = one1 | pa_perm(v1a, 0x4342);
            const uint32_t a1b = one1 | pa_perm(v1b, 0x4140), a3b = one1 | pa_perm(v1b, 0x4342);
            uint32_t s0, m0, s1, m1;
            pa_header(h0.w1, h0.w2, h0.w3, 2 * j + hi, s0, m0);
            pa_header(h1.w1, h1.w2, h1.w3, 2 * j + hi, s1, m1);
            const float k0 = d0 * (float)s0, k1 = d1 * (float)s1;
            const float o0 = -n0 * (float)m0, o1 = -n1 * (float)m1;
#pragma unroll
            for (int xt = 0; xt < 8; xt++) {
                const slm_x16 xv = sm->x[slot][xt][hi][g][c];
                float h[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                pa_mma(h, a0a, a1a, a2a, a3a, xv.w0, xv.w1);
                pa_mma(h, a0b, a1b, a2b, a3b, xv.w2, xv.w3);
                acc[xt][0] = fmaf(k0, h[0], acc[xt][0]);
                acc[xt][1] = fmaf(k0, h[1], acc[xt][1]);
                acc[xt][2] = fmaf(k1, h[2], acc[xt][2]);
                acc[xt][3] = fmaf(k1, h[3], acc[xt][3]);
                if (!R16) {
                    const float t0 = pa_shfl(h[2], 28 + c), t1 = pa_shfl(h[3], 28 + c);
                    acc[xt][0] = fmaf(o0, t0, acc[xt][0]);
                    acc[xt][1] = fmaf(o0, t1, acc[xt][1]);
                    acc[xt][2] = fmaf(o1, t0, acc[xt][2]);
                    acc[xt][3] = fmaf(o1, t1, acc[xt][3]);
                }
            }
        }
        slot = slot + 1 == ring ? 0 : slot + 1;
    }
    pa_wait<0>();

    const float bias0 = (bias && has0) ? bias[r0] : 0.0f;
    const float bias1 = (bias && has1) ? bias[r1] : 0.0f;
#pragma unroll
    for (int xt = 0; xt < 8; xt++) {
        const int b0 = xt * 8 + 2 * c, b1 = b0 + 1;
        if (has0 && b0 < B) {
            slm_store_out(out, (long)b0 * N + r0, acc[xt][0] + bias0, flags);
        }
        if (has0 && b1 < B) {
            slm_store_out(out, (long)b1 * N + r0, acc[xt][1] + bias0, flags);
        }
        if (has1 && b0 < B) {
            slm_store_out(out, (long)b0 * N + r1, acc[xt][2] + bias1, flags);
        }
        if (has1 && b1 < B) {
            slm_store_out(out, (long)b1 * N + r1, acc[xt][3] + bias1, flags);
        }
    }
}

#ifndef SLM_AHEAD_EMU
#define PA_KERNEL(name, AHEAD, R16)                                                                \
    extern "C" __global__ void name(const half *x, const uint8_t *W, void *out,                    \
                                    const float *bias, int K, int N, int B, int flags)             \
    {                                                                                              \
        __shared__ __align__(16) uint8_t sm[sizeof(pa_smem<AHEAD, R16>)];                          \
        pa_q4k_body<AHEAD, R16>(x, W, out, bias, K, N, B, flags, threadIdx.x, threadIdx.y,         \
                                blockIdx.x, reinterpret_cast<pa_smem<AHEAD, R16> *>(sm));          \
    }
PA_KERNEL(trial_q4k_a0, 0, false)
PA_KERNEL(trial_q4k_a1, 1, false)
PA_KERNEL(trial_q4k_a2, 2, false)
PA_KERNEL(trial_q4k_a1r16, 1, true)
PA_KERNEL(trial_q4k_a2r16, 2, true)
#endif

#endif /* TRIAL_MM_AHEAD_CU */
