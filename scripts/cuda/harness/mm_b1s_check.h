/*
 * mm_b1s_check.h - cases, exact reference and pass rule for the one-row Q6_K
 * matmuls (#1488), shared by the host emulation (mm_b1s_emu_test.cpp) and the
 * board benchmark (mm_b1s_bench.cu).
 *
 * Weights are random Q6_K blocks: every bit pattern of ql, qh and the int8
 * scales can occur, which a real tensor does not guarantee. The reference is
 * the exact dot product of decoded weights and FP16 x, in double.
 *
 * Pass rule: the harness's (error within 1e-3 of the output RMS) and the
 * absolute rule of `slm gpu opcheck` (0.002 |ref| + 0.03), both.
 */
#ifndef MM_B1S_CHECK_H
#define MM_B1S_CHECK_H

#include <algorithm>
#include <random>

#include "gguf_lite.h"

struct MmCase {
    int K, N;
    int wlead;      /* W's offset from 16-byte alignment; GGUF tensors have 0 */
    bool bias, f16; /* F32 bias; FP16 output */
};

struct MmData {
    std::vector<uint8_t> w; /* wlead bytes, then N rows */
    std::vector<uint16_t> x;
    std::vector<float> bias;
    std::vector<double> ref;
};

static inline MmData mm_make(const MmCase &c, uint32_t seed)
{
    MmData d;
    std::mt19937 rng(seed);
    const size_t nb = (size_t)c.K / 256, blocks = nb * c.N;
    /* Rounded up to 16 bytes past wlead, as a padded tensor. */
    d.w.assign((c.wlead + blocks * 210 + 15) / 16 * 16, 0);
    for (size_t i = 0; i < d.w.size(); i++) {
        d.w[i] = (uint8_t)rng();
    }
    std::uniform_real_distribution<float> ud(-4e-5f, 4e-5f), ux(-2.0f, 2.0f);
    for (size_t b = 0; b < blocks; b++) {
        const uint16_t h = gg_f32_to_f16(ud(rng));
        memcpy(&d.w[c.wlead + b * 210 + 208], &h, 2);
    }
    d.x.resize(c.K);
    for (int k = 0; k < c.K; k++) {
        /* A few large activations, as real hidden states have. */
        d.x[k] = gg_f32_to_f16(ux(rng) * (k % 97 == 5 ? 60.0f : 1.0f));
    }
    if (c.bias) {
        for (int r = 0; r < c.N; r++) {
            d.bias.push_back(ux(rng));
        }
    }
    GgufTensor t;
    t.dim0 = c.K, t.dim1 = c.N, t.type = GGML_Q6_K, t.offset = c.wlead;
    d.ref.resize(c.N);
#pragma omp parallel for schedule(static)
    for (int r = 0; r < c.N; r++) {
        std::vector<float> row(c.K);
        gg_decode_row(d.w.data(), t, r, row.data());
        double s = c.bias ? d.bias[r] : 0.0;
        for (int k = 0; k < c.K; k++) {
            s += (double)row[k] * (double)gg_f16_to_f32(d.x[k]);
        }
        d.ref[r] = s;
    }
    return d;
}

/* out: N FP32 values, or N FP16 values when c.f16. */
static inline bool mm_report(const char *name, const MmCase &c, const MmData &d, const void *out)
{
    double worst = 0, sq = 0;
    int over = 0, at = -1;
    for (int r = 0; r < c.N; r++) {
        sq += d.ref[r] * d.ref[r];
    }
    const double rms = sqrt(sq / c.N);
    for (int r = 0; r < c.N; r++) {
        const double g = c.f16 ? gg_f16_to_f32(((const uint16_t *)out)[r]) : ((const float *)out)[r];
        const double e = fabs(g - d.ref[r]);
        /* An FP16 result may also be off by its own rounding. */
        const double ulp = c.f16 ? fabs(d.ref[r]) / 1024.0 : 0.0;
        if (!(e <= 1e-3 * rms + ulp) || !(e <= 0.002 * fabs(d.ref[r]) + 0.03)) {
            over++;
        }
        if (!(e <= worst)) {
            worst = e;
            at = r;
        }
    }
    printf("  %-9s K=%-5d N=%-6d lead %-2d %s %s max_err %.2e at %d (%.1e of rms), %d over: %s\n",
           name, c.K, c.N, c.wlead, c.bias ? "bias" : "    ", c.f16 ? "f16" : "f32", worst, at,
           worst / rms, over, over ? "FAIL" : "PASS");
    return over == 0;
}

/* Rows: a full tile and every way a tile can be short. Blocks per row: odd and
 * even counts, 6 and 8 (the two LM heads), 32 and 35 (the two ffn_down). */
static inline std::vector<MmCase> mm_cases()
{
    std::vector<MmCase> v;
    for (int nb : {1, 2, 3, 5, 6, 7, 8}) {
        for (int n : {1, 7, 8, 9, 14, 15, 16, 23, 31, 45}) {
            v.push_back({256 * nb, n, 0, (n & 1) != 0, (nb & 1) != 0});
        }
    }
    v.push_back({256 * 32, 46, 0, false, true});
    v.push_back({256 * 35, 46, 0, false, true});
    v.push_back({256 * 6, 46, 2, false, false});
    v.push_back({256 * 5, 46, 6, true, false});
    v.push_back({256 * 8, 46, 14, false, false});
    return v;
}

#endif /* MM_B1S_CHECK_H */
