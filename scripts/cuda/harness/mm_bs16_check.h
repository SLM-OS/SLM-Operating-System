/*
 * mm_bs16_check.h - cases, exact reference and pass rule for the prefill
 * matmuls with 16 weight rows per tile (#1166), shared by the host emulation
 * (mm_bs16_emu_test.cpp) and the board benchmark (mm_bs16_bench.cu).
 *
 * Weights are random Q4_K or Q6_K blocks: every bit pattern of the quantized
 * values and of the 6-bit (Q4_K) and int8 (Q6_K) scales can occur, which a
 * real tensor does not guarantee. The reference is the exact dot product of
 * decoded weights and FP16 x, in double.
 *
 * Pass rule, the one the current kernels are held to: slm_forward.cu's (error
 * within 1e-3 of the output's RMS) and `slm gpu opcheck`'s (0.002 |ref| +
 * 0.03), both. An FP16 output may also be off by its own rounding, which the
 * first rule was not written for.
 */
#ifndef MM_BS16_CHECK_H
#define MM_BS16_CHECK_H

#include <algorithm>
#include <random>
#include <string>
#include <vector>

#include "gguf_lite.h"

/* x of a case: plain random; random plus a constant, so that every sub-block
 * sum is large and the offsets matter most; or mostly small with a few values
 * near FP16's limit, as hidden states have, only larger. */
enum BsX { BSX_PLAIN, BSX_MEAN, BSX_SPIKE };

struct BsCase {
    bool q6;
    int K, N, B;
    BsX x;
    bool bias, f16; /* F32 bias; FP16 output */
};

struct BsData {
    std::vector<uint8_t> w;
    std::vector<uint16_t> x;
    std::vector<float> bias;
    std::vector<double> ref; /* [B][N] */
};

/* Warps per CTA and the grid, as kernel/gpu/slm_prog.c launches the kernels. */
static inline int bs16_nw(int N)
{
    return std::min(8, std::max(4, (N + 255) / 256));
}
static inline int bs16_grid(int N)
{
    return (N + 16 * bs16_nw(N) - 1) / (16 * bs16_nw(N));
}

static inline std::string bs_name(const BsCase &c)
{
    static const char *const xs[] = {"plain", "mean", "spike"};
    return std::string(c.q6 ? "q6k" : "q4k") + " K " + std::to_string(c.K) + " N " +
           std::to_string(c.N) + " B " + std::to_string(c.B) + " nw " +
           std::to_string(bs16_nw(c.N)) + " " + xs[c.x] + (c.bias ? " bias" : "") +
           (c.f16 ? " f16" : " f32");
}

static inline BsData bs_make(const BsCase &c, uint32_t seed)
{
    BsData d;
    std::mt19937 rng(seed);
    const size_t bytes = c.q6 ? 210 : 144, blocks = (size_t)c.K / 256 * c.N;
    d.w.resize(blocks * bytes);
    for (uint8_t &v : d.w) {
        v = (uint8_t)rng();
    }
    /* Weights of about +-0.04, as the models have. */
    std::uniform_real_distribution<float> u01(0.0f, 1.0f), ux(-2.0f, 2.0f);
    for (size_t b = 0; b < blocks; b++) {
        if (c.q6) {
            const uint16_t h = gg_f32_to_f16(4e-5f * (0.2f + 0.8f * u01(rng)));
            memcpy(&d.w[b * bytes + 208], &h, 2);
        } else {
            const uint16_t h[2] = {gg_f32_to_f16(1e-4f * (0.2f + 0.8f * u01(rng))),
                                   gg_f32_to_f16(8e-4f * (0.2f + 0.8f * u01(rng)))};
            memcpy(&d.w[b * bytes], h, 4);
        }
    }
    d.x.resize((size_t)c.B * c.K);
    for (int b = 0; b < c.B; b++) {
        for (int k = 0; k < c.K; k++) {
            float v = ux(rng);
            if (c.x == BSX_MEAN) {
                v += 3.0f + 0.1f * b;
            } else if (c.x == BSX_SPIKE) {
                v *= (k % 389 == 5 + b) ? 15000.0f : 0.5f;
            }
            d.x[(size_t)b * c.K + k] = gg_f32_to_f16(v);
        }
    }
    if (c.bias) {
        for (int r = 0; r < c.N; r++) {
            d.bias.push_back(ux(rng));
        }
    }
    GgufTensor t;
    t.dim0 = c.K;
    t.dim1 = c.N;
    t.type = c.q6 ? GGML_Q6_K : GGML_Q4_K;
    t.offset = 0;
    std::vector<double> fx(d.x.size());
    for (size_t i = 0; i < fx.size(); i++) {
        fx[i] = gg_f16_to_f32(d.x[i]);
    }
    d.ref.resize((size_t)c.B * c.N);
#pragma omp parallel for schedule(static)
    for (int r = 0; r < c.N; r++) {
        std::vector<float> row(c.K);
        gg_decode_row(d.w.data(), t, r, row.data());
        for (int b = 0; b < c.B; b++) {
            double s = c.bias ? d.bias[r] : 0.0;
            const double *xb = &fx[(size_t)b * c.K];
            for (int k = 0; k < c.K; k++) {
                s += (double)row[k] * xb[k];
            }
            d.ref[(size_t)b * c.N + r] = s;
        }
    }
    return d;
}

/* out: [B][N] FP32, or FP16 when c.f16. Prints one line, returns the verdict. */
static inline bool bs_report(const char *kernel, const BsCase &c, const BsData &d, const void *out)
{
    double sq = 0, worst = 0;
    for (double v : d.ref) {
        sq += v * v;
    }
    const double rms = sqrt(sq / d.ref.size());
    size_t over = 0, at = 0;
    for (size_t i = 0; i < d.ref.size(); i++) {
        const double g = c.f16 ? gg_f16_to_f32(((const uint16_t *)out)[i]) : ((const float *)out)[i];
        const double e = fabs(g - d.ref[i]), a = fabs(d.ref[i]);
        if (!(e <= 1e-3 * rms + (c.f16 ? a / 1024.0 : 0.0)) || !(e <= 0.002 * a + 0.03)) {
            over++;
        }
        if (!(e <= worst)) {
            worst = e;
            at = i;
        }
    }
    printf("  %-8s %-46s max_err %.2e (%.1e of rms) at b %zu n %zu, %zu over: %s\n", kernel,
           bs_name(c).c_str(), worst, worst / rms, at / c.N, at % c.N, over, over ? "FAIL" : "PASS");
    return over == 0;
}

/* Both formats. N: one row, every way the last tile and the last CTA can be
 * short, and 1536, where 6 warps fill 16 CTAs exactly. B: the kernels' limits,
 * a short last x tile, and more than 8 nw rows, where the tiles past the warp
 * count come from a warp's second load. */
static inline std::vector<BsCase> bs_cases(bool full)
{
    std::vector<BsCase> v;
    for (bool q6 : {false, true}) {
        for (int n : {1, 7, 8, 9, 15, 16, 17, 31, 63, 64, 65, 130}) {
            v.push_back({q6, 256 * (1 + n % 3), n, n % 2 ? 64 : 41, BSX_PLAIN, n % 2 == 1, n % 3 == 0});
        }
        for (int b : {9, 16, 17, 31, 32, 33, 47, 48, 49, 63, 64}) {
            v.push_back({q6, 768, 40, b, BSX_PLAIN, false, false});
        }
        v.push_back({q6, 1536, 64, 64, BSX_MEAN, false, false});
        v.push_back({q6, 1536, 64, 64, BSX_SPIKE, false, false});
        v.push_back({q6, 2048, 48, 64, BSX_MEAN, true, true});
        v.push_back({q6, 256 * 35, 32, 64, BSX_PLAIN, false, false});
        v.push_back({q6, 256, 1300, 64, BSX_PLAIN, false, false}); /* 6 warps, last CTA short */
        v.push_back({q6, 512, 1530, 64, BSX_PLAIN, false, false}); /* 6 warps, last tile short */
        v.push_back({q6, 512, 1536, 64, BSX_MEAN, true, true});    /* 6 warps, 16 full CTAs */
        v.push_back({q6, 256, 1700, 50, BSX_PLAIN, false, false}); /* 7 warps */
        v.push_back({q6, 256, 2048, 64, BSX_PLAIN, false, false}); /* 8 warps, 16 full CTAs */
        v.push_back({q6, 256, 2057, 64, BSX_PLAIN, false, false}); /* 8 warps, one row over */
    }
    if (full) {
        v.push_back({false, 1536, 1536, 64, BSX_PLAIN, false, true});
        v.push_back({true, 8960, 1536, 64, BSX_PLAIN, false, true});
        v.push_back({true, 8960, 1536, 40, BSX_MEAN, false, false});
    }
    return v;
}

#endif /* MM_BS16_CHECK_H */
