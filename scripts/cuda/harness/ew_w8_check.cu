/*
 * ew_w8_check.cu - slm_add_w8 and slm_swiglu_w8 on the board, under JetPack
 * (#1166), as compiled for the operator library. run-ew-w8-check.sh builds and
 * runs it.
 *
 *   ew_w8_check <ops.cubin> [--mutant] [--no-timing]
 *
 * Every output is filled with NaN before each launch, and so is a guard behind
 * it. A case passes when every element is written, none of the guard is, the
 * values are within the harness's tolerances of the CPU reference (1 ULP for
 * the add, 2 for the SwiGLU), and they are bit for bit those of the one-warp
 * kernel each replaces. --mutant: exit 0 only if both kernels fail a case.
 * The timing at the end compares old and new and decides nothing.
 */
#include <cuda.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "gguf_lite.h"
#include "slm_chunks.h"
#include "slm_cpu_ref.h"

#define CK(call)                                                                                  \
    do {                                                                                          \
        cudaError_t _e = (call);                                                                  \
        if (_e != cudaSuccess) {                                                                  \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, cudaGetErrorString(_e));           \
            exit(3);                                                                              \
        }                                                                                         \
    } while (0)
#define CU(call)                                                                                  \
    do {                                                                                          \
        CUresult _r = (call);                                                                     \
        if (_r != CUDA_SUCCESS) {                                                                 \
            fprintf(stderr, "%s:%d: CUresult %d\n", __FILE__, __LINE__, (int)_r);                 \
            exit(3);                                                                              \
        }                                                                                         \
    } while (0)

enum { GUARD = 4096, NMAX = 64 * 8960 };

struct Op {
    const char *name, *old_sym, *new_sym;
    double tol;
    CUfunction old_fn, new_fn;
};
static Op g_ops[] = {
    {"add", "_Z7slm_addPK6__halfS1_PS_i", "_Z10slm_add_w8PK6__halfS1_PS_ii", 1.0, nullptr, nullptr},
    {"swiglu", "_Z10slm_swigluPK6__halfS1_PS_i", "_Z13slm_swiglu_w8PK6__halfS1_PS_ii", 2.0, nullptr,
     nullptr},
};

static void *g_a, *g_b, *g_out;

static void launch(const Op &op, bool wide, int total)
{
    int span = (int)SLM_SPAN_OF(total);
    void *args[] = {&g_a, &g_b, &g_out, &total, &span}; /* the old kernels take four */
    if (wide) {
        CU(cuLaunchKernel(op.new_fn, SLM_SPAN_GRID(total), 1, 1, 32, 8, 1, 0, 0, args, nullptr));
    } else {
        CU(cuLaunchKernel(op.old_fn, (total + 31) / 32, 1, 1, 32, 1, 1, 0, 0, args, nullptr));
    }
}

static std::vector<uint16_t> run(const Op &op, bool wide, int total)
{
    std::vector<uint16_t> got((size_t)total + GUARD);
    CK(cudaMemset(g_out, 0xFF, got.size() * 2));
    launch(op, wide, total);
    CK(cudaDeviceSynchronize());
    CK(cudaMemcpy(got.data(), g_out, got.size() * 2, cudaMemcpyDeviceToHost));
    return got;
}

static double ulp_err(uint16_t got, uint16_t want)
{
    const float g = gg_f16_to_f32(got), w = gg_f16_to_f32(want), a = fabsf(w);
    int e;
    frexpf(a < 6.103515625e-05f ? 6.103515625e-05f : a, &e);
    return fabsf(g - w) / ldexpf(1.0f, e - 11);
}

static bool check(const Op &op, int total, const std::vector<uint16_t> &a,
                  const std::vector<uint16_t> &b)
{
    std::vector<uint16_t> want(total);
    if (&op == &g_ops[0]) {
        ref_add(a.data(), b.data(), total, want.data());
    } else {
        ref_swiglu(a.data(), b.data(), total, want.data());
    }
    const std::vector<uint16_t> old = run(op, false, total), got = run(op, true, total);
    size_t unwritten = 0, past = 0, differ = 0, over = 0, old_over = 0;
    double worst = 0;
    for (int i = 0; i < total; i++) {
        unwritten += got[i] == 0xFFFF;
        differ += got[i] != old[i];
        const double e = ulp_err(got[i], want[i]);
        over += !(e <= op.tol); /* NaN counts */
        old_over += !(ulp_err(old[i], want[i]) <= op.tol);
        worst = e > worst ? e : worst;
    }
    for (int i = total; i < total + GUARD; i++) {
        past += got[i] != 0xFFFF;
    }
    const bool ok = !unwritten && !past && !differ && !over && !old_over;
    printf("  %-6s total %6d grid %2u span %2u: unwritten %zu, past the end %zu, over tolerance %zu "
           "(worst %.2f ULP), differ from the old kernel %zu, old over %zu: %s\n",
           op.name, total, SLM_SPAN_GRID(total), SLM_SPAN_OF(total), unwritten, past, over, worst,
           differ, old_over, ok ? "PASS" : "FAIL");
    return ok;
}

int main(int argc, char **argv)
{
    bool mutant = false, timing = true;
    for (int i = 2; i < argc; i++) {
        mutant |= std::string(argv[i]) == "--mutant";
        timing &= std::string(argv[i]) != "--no-timing";
    }
    if (argc < 2) {
        fprintf(stderr, "usage: %s <ops.cubin> [--mutant] [--no-timing]\n", argv[0]);
        return 2;
    }
    CK(cudaSetDevice(0));
    CK(cudaDeviceSynchronize()); /* creates the context cuModuleLoad needs */
    CUmodule mod;
    CU(cuModuleLoad(&mod, argv[1]));
    for (Op &op : g_ops) {
        CU(cuModuleGetFunction(&op.old_fn, mod, op.old_sym));
        CU(cuModuleGetFunction(&op.new_fn, mod, op.new_sym));
    }
    std::mt19937 rng(1166);
    std::normal_distribution<float> nd(0.0f, 2.0f);
    std::vector<uint16_t> a(NMAX), b(NMAX);
    for (int i = 0; i < NMAX; i++) {
        a[i] = gg_f32_to_f16(nd(rng));
        b[i] = gg_f32_to_f16(nd(rng));
    }
    CK(cudaMalloc(&g_a, NMAX * 2));
    CK(cudaMalloc(&g_b, NMAX * 2));
    CK(cudaMalloc(&g_out, (NMAX + GUARD) * 2));
    CK(cudaMemcpy(g_a, a.data(), NMAX * 2, cudaMemcpyHostToDevice));
    CK(cudaMemcpy(g_b, b.data(), NMAX * 2, cudaMemcpyHostToDevice));

    /* One row, few rows and 64 rows of Qwen2.5-1.5B (1536, 8960) and
     * Llama-3.2-1B (2048, 8192), a partial last chunk, odd totals, and both
     * sides of where the span becomes 2. */
    const int totals[] = {1, 2, 511, 513, 1536, 2048, 4608, 8192, 8960, 3 * 8960, 9 * 1536 + 1,
                          32767, 32768, 32769, 64 * 1536, 64 * 2048, 64 * 8192, 64 * 8960 - 255,
                          64 * 8960};
    int fails[2] = {0, 0}, checks = 0;
    for (int o = 0; o < 2; o++) {
        for (const int total : totals) {
            fails[o] += !check(g_ops[o], total, a, b);
            checks++;
        }
    }
    printf("ew_w8_check: %d of %d checks failed (add %d, swiglu %d)\n", fails[0] + fails[1], checks,
           fails[0], fails[1]);
    if (mutant) {
        const bool caught = fails[0] && fails[1];
        printf("mutant: %s\n", caught ? "caught for both kernels" : "NOT CAUGHT: the checks prove nothing");
        return caught ? 0 : 1;
    }
    if (fails[0] + fails[1]) {
        return 1;
    }
    if (!timing) {
        return 0;
    }
    printf("\ntime per launch, us, median of 41 (min..max), old and new alternating, 3 warm-up rounds "
           "dropped\n");
    cudaEvent_t e0, e1;
    CK(cudaEventCreate(&e0));
    CK(cudaEventCreate(&e1));
    const int sizes[2][4] = {{1536, 2048, 64 * 1536, 64 * 2048}, {8960, 8192, 64 * 8960, 64 * 8192}};
    for (int o = 0; o < 2; o++) {
        for (const int total : sizes[o]) {
            std::vector<double> t[2];
            for (int r = -3; r < 41; r++) {
                for (int j = 0; j < 2; j++) {
                    const int wide = (r + 3 + j) & 1;
                    CK(cudaEventRecord(e0));
                    launch(g_ops[o], wide != 0, total);
                    CK(cudaEventRecord(e1));
                    CK(cudaEventSynchronize(e1));
                    float ms;
                    CK(cudaEventElapsedTime(&ms, e0, e1));
                    if (r >= 0) {
                        t[wide].push_back(1000.0 * ms);
                    }
                }
            }
            for (auto &v : t) {
                std::sort(v.begin(), v.end());
            }
            printf("  %-6s total %6d: old %7.1f (%.1f..%.1f), new %7.1f (%.1f..%.1f), ratio %.2f\n",
                   g_ops[o].name, total, t[0][20], t[0].front(), t[0].back(), t[1][20], t[1].front(),
                   t[1].back(), t[1][20] / t[0][20]);
        }
    }
    return 0;
}
