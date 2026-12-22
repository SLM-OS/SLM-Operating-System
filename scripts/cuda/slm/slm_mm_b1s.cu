/*
 * slm_mm_b1s.cu - single-row Q6_K matmul for large N, weights staged through
 * shared memory: out[N] = W[N,K] @ x[K] (#1488).
 *
 * Contract and cbuf ABI of slm_mm_q6k_hmma_b1 with one warp per CTA: block
 * (32,1,1), grid (ceil(N/15),1,1), B = 1, x 16-byte aligned. Any K that is a
 * multiple of 256. kernel/gpu/slm_prog.c selects it for N of 1024 and more;
 * below that there are too few tiles to fill the SMs with one warp each.
 *
 * Why it exists. A Q6_K block is 210 bytes, so a field is only 2-byte aligned,
 * and slm_mm_q6k_hmma_b1 reads every 32-bit word as two 16-bit loads from
 * global memory. In the m16n8k16 layout each of those loads touches eight
 * weight rows, which are eight cache lines, for 64 bytes of data. Here:
 *
 *   - Weights go global -> shared with cp.async, 16 aligned bytes per lane and
 *     two rows per instruction: 8 copies per block of 15 rows instead of 66
 *     loads. A row keeps its offset from 16-byte alignment (its lead) in
 *     shared memory. Lanes then read aligned words and shift by 0 or 16 bits.
 *   - The eight columns of the mma, all copies of x in the b1 kernel, hold the
 *     eight 16-weight sub-blocks of half a block: column n sees x only where
 *     the weight belongs to sub-block n, and 0 elsewhere. Eight mma then share
 *     one set of accumulators, and the four lanes of a row split the scale
 *     arithmetic, which one lane did for all while three repeated it.
 *   - A 6-bit weight stays where its nibble lies, in bits 0..5 or 4..9 of a
 *     half. Both are FP16 subnormals, n * 2^-24 and n * 2^-20, and exact; the
 *     factor is the same for every weight of a column.
 *   - Row 15 of the tile is a constant row in shared memory whose weights are
 *     all 1, so it gives S = sum(x) per sub-block in the units of its column,
 *     with no special case in the unpacking.
 *
 * Over a sub-block, out += d * sc * (H - 32 * S), as in the b1 kernel.
 *
 * W must be 2-byte aligned and end within 4 GB of W rounded down to 16 bytes
 * (offsets are uint32_t); slm_prog_encode refuses anything else.
 *
 * Reads: whole aligned 16-byte chunks that hold at least one byte of a block.
 * With W 16-byte aligned and N a multiple of 8 the tensor is a multiple of 16
 * bytes long (8 x 210 = 105 x 16), so nothing past it is read. That holds for
 * every Q6_K tensor of Qwen2.5-1.5B and Llama-3.2-1B. For another N up to 14
 * bytes past the end are read, in the same chunk as its last byte and so in a
 * page that is mapped for the tensor anyway.
 *
 * Host emulation: with SLM_B1S_EMU defined, mm_b1s_emu_test.cpp supplies the
 * b1s_* primitives and runs the body lane by lane (make test-mm-b1s-emu).
 */
#ifndef SLM_MM_B1S_CU
#define SLM_MM_B1S_CU

#include <cstdint>

#ifndef SLM_B1S_EMU
#include "slm_common.cuh"

#define B1S_FN SLM_INL

B1S_FN void b1s_mma(float (&c)[4], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                    uint32_t b0, uint32_t b1)
{
    slm_mma(c[0], c[1], c[2], c[3], a0, a1, a2, a3, b0, b1);
}
/* 16 bytes global -> shared without registers. */
B1S_FN void b1s_cp16(void *dst, const void *src)
{
    const uint32_t d = (uint32_t)__cvta_generic_to_shared(dst);
    __asm__ volatile("cp.async.cg.shared.global [%0], [%1], 16;\n" ::"r"(d), "l"(src));
}
/* The CTA is one warp, so __syncwarp orders the copies for every reader and the
 * launch needs no control barrier (barrier count 0 in the QMD). */
B1S_FN void b1s_cp_wait()
{
    __asm__ volatile("cp.async.commit_group;\n" ::);
    __asm__ volatile("cp.async.wait_group 0;\n" ::);
    __syncwarp();
}
B1S_FN void b1s_syncwarp() { __syncwarp(); }
B1S_FN float b1s_shfl(float v, int lane) { return __shfl_sync(0xFFFFFFFFu, v, lane); }
B1S_FN uint32_t b1s_funnel(uint32_t lo, uint32_t hi, uint32_t sh)
{
    return __funnelshift_r(lo, hi, sh);
}
B1S_FN slm_x16 b1s_ld16(const void *p) { return *reinterpret_cast<const slm_x16 *>(p); }
#endif

#define B1S_ROWS 15       /* weight rows per CTA; row 15 is the constant row */
#define B1S_BLOCK 210     /* bytes of a Q6_K block: ql 128, qh 64, sc 16, d 2 */
#define B1S_CHUNKS 14     /* 16-byte chunks that cover a block at any lead */
/* Bytes per row in shared memory. 60 words: 60 r mod 32 puts eight consecutive
 * rows on eight different groups of four banks. */
#define B1S_STRIDE 240
#define B1S_SMEM (16 * B1S_STRIDE)

/* One 32-bit word of ql or qh gives four weights per sub-block pair. Bytes 0
 * and 2 make one FP16x2 register, bytes 1 and 3 the other. */
#define B1S_L0 0x000F000Fu /* low nibble, in place */
#define B1S_H0 0x00300030u /* its two high bits */
#define B1S_L1 0x00F000F0u /* high nibble, in place */
#define B1S_H1 0x03000300u

/* Weights of one row from words la (ql, groups 0 and 2), lb (ql + 32, groups 1
 * and 3) and qh: v[g][0] is bytes 0 and 2, v[g][1] bytes 1 and 3. Shifting qh
 * by 4 (or 2) lines up the high bits of two groups at once. */
B1S_FN void b1s_unpack(uint32_t (&v)[4][2], uint32_t la, uint32_t lb, uint32_t qh)
{
    const uint32_t la8 = la >> 8, lb8 = lb >> 8;
    const uint32_t h4 = qh << 4, h2 = qh << 2, h4b = qh >> 4, h2b = qh >> 6;
    v[0][0] = (la & B1S_L0) | (h4 & B1S_H0);
    v[0][1] = (la8 & B1S_L0) | (h4b & B1S_H0);
    v[1][0] = (lb & B1S_L0) | (h2 & B1S_H0);
    v[1][1] = (lb8 & B1S_L0) | (h2b & B1S_H0);
    v[2][0] = (la & B1S_L1) | (h4 & B1S_H1);
    v[2][1] = (la8 & B1S_L1) | (h4b & B1S_H1);
    v[3][0] = (lb & B1S_L1) | (h2 & B1S_H1);
    v[3][1] = (lb8 & B1S_L1) | (h2b & B1S_H1);
}

/* Two consecutive words at p + 0..7, where p is 2-byte aligned: q is p rounded
 * down to 4 bytes and sh is 0 or 16. */
B1S_FN void b1s_words(uint32_t (&w)[2], const uint8_t *q, uint32_t sh)
{
    const uint32_t *u = reinterpret_cast<const uint32_t *>(q);
    const uint32_t a = u[0], b = u[1], c = u[2];
    w[0] = b1s_funnel(a, b, sh);
    w[1] = b1s_funnel(b, c, sh);
}

B1S_FN void b1s_body(const half *x, const uint8_t *W, void *out, const float *bias, int K, int N,
                     int flags, int lane, int tile, uint8_t *sm)
{
    const int gr = lane >> 2, c = lane & 3;
    const int nb = K >> 8;
    const uint32_t row_bytes = (uint32_t)nb * B1S_BLOCK;
    const int r0 = tile * B1S_ROWS + gr, r1 = r0 + 8;

    /* Offsets are from W rounded down to 16 bytes. A tensor is under 4 GB. */
    const uint8_t *Wa = W - ((uintptr_t)W & 15);
    const uint32_t wlead = (uint32_t)((uintptr_t)W & 15);
    /* Copy p takes rows 2p and 2p + 1. Every lane copies in every pass, which
     * costs fewer instructions than predicates: lanes with nothing left repeat
     * the last chunk, or row 14 in the last pass, to the same place. Rows past
     * N repeat the last one and are not stored. */
    const int ch = 16 * ((lane & 15) < B1S_CHUNKS ? lane & 15 : B1S_CHUNKS - 1);
    uint32_t rsrc[8];
    uint8_t *rdst[8];
#pragma unroll
    for (int p = 0; p < 8; p++) {
        const int i = p < 7 ? 2 * p + (lane >> 4) : B1S_ROWS - 1;
        const int r = tile * B1S_ROWS + i;
        rsrc[p] = wlead + (uint32_t)(r < N ? r : N - 1) * row_bytes;
        rdst[p] = sm + i * B1S_STRIDE + ch;
    }
    const uint8_t *Wc = Wa + ch;
    uint32_t off0 = wlead + (uint32_t)(r0 < N ? r0 : N - 1) * row_bytes;
    uint32_t off1 = wlead + (uint32_t)(r1 < N ? r1 : N - 1) * row_bytes;

    /* The constant row: low nibbles 1, high bits 0. Its scales are not used. */
    if (lane < 24) {
        const uint32_t one = lane < 16 ? 0x11111111u : 0u;
        uint32_t *s = reinterpret_cast<uint32_t *>(sm + B1S_ROWS * B1S_STRIDE + 8 * lane);
        s[0] = one;
        s[1] = one;
    }

    /* Lane (gr, c) feeds column gr of B with x for its own k. Its weights are
     * of sub-block 2g + (c >> 1), so x is non-zero in one g at most. */
    const bool own = (((c >> 1) ^ gr) & 1) == 0;
    const int gsel = own ? gr >> 1 : 4;
    const half *xb = x + 32 * (gr >> 1) + 8 * c;
    /* Lane c sums sub-blocks 2c and 2c + 1, group g = c. Weights of groups 2 and
     * 3 sit four bits higher. */
    const float unit = c < 2 ? 16777216.0f : 1048576.0f;

    float acc0 = 0.0f, acc1 = 0.0f;
    b1s_syncwarp();

    for (int b = 0; b < nb; b++) {
        const uint32_t bo = (uint32_t)b * B1S_BLOCK;
#pragma unroll
        for (int p = 0; p < 8; p++) {
            b1s_cp16(rdst[p], Wc + ((rsrc[p] + bo) & ~15u));
        }
        b1s_cp_wait();

        const uint32_t lead0 = (off0 + bo) & 15u;
        const uint32_t lead1 = gr == 7 ? 0u : (off1 + bo) & 15u;
        const uint8_t *s0 = sm + gr * B1S_STRIDE + (lead0 & ~3u) + 8 * c;
        const uint8_t *s1 = sm + (gr + 8) * B1S_STRIDE + (lead1 & ~3u) + 8 * c;
        const uint32_t sh0 = (lead0 & 2u) << 3, sh1 = (lead1 & 2u) << 3;
        /* Scales and d are 16-bit reads, at the row's true address. */
        const uint8_t *t0 = sm + gr * B1S_STRIDE + lead0;
        const uint8_t *t1 = sm + (gr + 8) * B1S_STRIDE + lead1;

        float sum0 = 0.0f, sum1 = 0.0f;
#pragma unroll
        for (int h = 0; h < 2; h++) {
            uint32_t la0[2], lb0[2], qh0[2], la1[2], lb1[2], qh1[2];
            b1s_words(la0, s0 + 64 * h, sh0);
            b1s_words(lb0, s0 + 64 * h + 32, sh0);
            b1s_words(qh0, s0 + 128 + 32 * h, sh0);
            b1s_words(la1, s1 + 64 * h, sh1);
            b1s_words(lb1, s1 + 64 * h + 32, sh1);
            b1s_words(qh1, s1 + 128 + 32 * h, sh1);
            const slm_x16 xv = b1s_ld16(xb + 256 * b + 128 * h);
            const uint32_t xw[4] = {xv.w0, xv.w1, xv.w2, xv.w3};

            float C[4] = {0.0f, 0.0f, 0.0f, 0.0f};
#pragma unroll
            for (int w = 0; w < 2; w++) {
                uint32_t v0[4][2], v1[4][2];
                b1s_unpack(v0, la0[w], lb0[w], qh0[w]);
                b1s_unpack(v1, la1[w], lb1[w], qh1[w]);
                /* x elements 0 and 2, then 1 and 3, as the weight bytes. */
                const uint32_t x02 = (xw[2 * w] & 0xFFFFu) | (xw[2 * w + 1] << 16);
                const uint32_t x13 = (xw[2 * w] >> 16) | (xw[2 * w + 1] & 0xFFFF0000u);
#pragma unroll
                for (int g = 0; g < 4; g++) {
                    b1s_mma(C, v0[g][0], v1[g][0], v0[g][1], v1[g][1], gsel == g ? x02 : 0u,
                            gsel == g ? x13 : 0u);
                }
            }

            const float Sa = b1s_shfl(C[2], 28 + c), Sb = b1s_shfl(C[3], 28 + c);
            const uint32_t sc0 = *reinterpret_cast<const uint16_t *>(t0 + 192 + 8 * h + 2 * c);
            const uint32_t sc1 = *reinterpret_cast<const uint16_t *>(t1 + 192 + 8 * h + 2 * c);
            /* q8_1 scale of this lane's 32 elements (1 for plain x). */
            const float dx = slm_xq_d_rt(x, K, flags, 8 * b + 4 * h + c);
            float part0 = (float)(int8_t)sc0 * fmaf(-32.0f, Sa, C[0]);
            float part1 = (float)(int8_t)sc1 * fmaf(-32.0f, Sa, C[2]);
            part0 = fmaf((float)(int8_t)(sc0 >> 8), fmaf(-32.0f, Sb, C[1]), part0);
            part1 = fmaf((float)(int8_t)(sc1 >> 8), fmaf(-32.0f, Sb, C[3]), part1);
            sum0 = SLM_XQ_RT ? fmaf(dx, part0, sum0) : sum0 + part0;
            sum1 = SLM_XQ_RT ? fmaf(dx, part1, sum1) : sum1 + part1;
        }
        const float d0 = slm_h2f(*reinterpret_cast<const uint16_t *>(t0 + 208));
        const float d1 = slm_h2f(*reinterpret_cast<const uint16_t *>(t1 + 208));
        acc0 = fmaf(unit * d0, sum0, acc0);
        acc1 = fmaf(unit * d1, sum1, acc1);
        /* Every read of this block is done before the next one lands. */
        b1s_syncwarp();
    }

    /* The four lanes of a row hold four of its sums. */
#pragma unroll
    for (int m = 1; m < 4; m <<= 1) {
        acc0 += b1s_shfl(acc0, lane ^ m);
        acc1 += b1s_shfl(acc1, lane ^ m);
    }
    if (c == 0 && r0 < N) {
        slm_store_out(out, r0, acc0 + (bias ? bias[r0] : 0.0f), flags);
    }
    if (c == 0 && gr < 7 && r1 < N) {
        slm_store_out(out, r1, acc1 + (bias ? bias[r1] : 0.0f), flags);
    }
}

#ifndef SLM_B1S_EMU
__global__ void slm_mm_q6k_hmma_b1s(const half *x, const uint8_t *W, void *out, const float *bias,
                                    int K, int N, int B, int flags)
{
    __shared__ __align__(16) uint8_t b1s_smem[B1S_SMEM];
    b1s_body(x, W, out, bias, K, N, flags, threadIdx.x, blockIdx.x, b1s_smem);
}
#endif

#endif /* SLM_MM_B1S_CU */
