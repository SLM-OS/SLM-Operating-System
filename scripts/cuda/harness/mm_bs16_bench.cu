/*
 * mm_bs16_bench.cu - the prefill matmuls of slm_mm_bs16.cu ("new":
 * slm_mm_q4k_hmma_ahead and slm_mm_q6k_hmma_bs16) against slm_mm_*_hmma_bs under
 * JetPack (#1166): checks against the exact reference first, then time per
 * launch. Timing runs only if every check passed.
 *
 * With --old, slm_mm_bs16.cu as first committed (ab659873) runs as a third
 * kernel: slm_mm_*_hmma_bs16 for both types. Its sums lose precision for small
 * activations, so it must fail some check of each type: that shows that the
 * checks see what the current source fixes. Its Q4_K times are those of the
 * kernel that slm_mm_q4k_hmma_ahead replaced.
 *
 * Verdict, printed last, for the choice in kernel/gpu/slm_prog.c, which takes
 * new at every shape and row count timed here:
 *   STOP    a check failed for bs or new, or --old passed all of a type
 *   KEEP    everywhere, new has a median of at most RULE_TOL times that of bs
 *   CHANGE  it does not; the shapes are listed, and the choice has to follow the
 *           times before the kernels are used
 *
 * run-mm-bs16-bench.sh builds and runs it. By hand:
 *   nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -lcuda \
 *        mm_bs16_bench.cu -o mm_bs16_bench
 *   ./mm_bs16_bench bs.cubin new.cubin [--old old.cubin] [--checks-only]
 *                   [--runs N] [--raw file.csv] [--instr instr.txt]
 *
 * The kernels come from cubins, not from this file, so that the measured SASS
 * is the operator library's (nvcc 12.0) whatever toolkit the board has.
 *
 * Needs no model file: random weights (mm_bs16_check.h) in the shapes of
 * Qwen2.5-1.5B and Llama-3.2-1B. The L2 is scrubbed before every launch, as in
 * gqa_bench: in a prompt step a matmul's weights come from DRAM too.
 */
#include <cuda.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "mm_bs16_check.h"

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

__global__ void l2_scrub(const uint4 *buf, size_t n, uint32_t *sink)
{
    uint32_t acc = 0;
    for (size_t i = blockIdx.x * (size_t)blockDim.x + threadIdx.x; i < n;
         i += (size_t)gridDim.x * blockDim.x) {
        const uint4 v = buf[i];
        acc ^= v.x ^ v.y ^ v.z ^ v.w;
    }
    if (acc == 0x9E3779B9u) {
        *sink = acc;
    }
}

#define RULE_TOL 1.02

static const char *const KERNEL[3] = {"bs", "new", "old"};
static CUfunction g_fn[3][2]; /* [KERNEL][q4k, q6k] */

static void load(const char *path, int which)
{
    static const char *const names[3][2] = {
        {"_Z18slm_mm_q4k_hmma_bsPK6__halfPKhPvPKfiiii",
         "_Z18slm_mm_q6k_hmma_bsPK6__halfPKhPvPKfiiii"},
        {"_Z21slm_mm_q4k_hmma_aheadPK6__halfPKhPvPKfiiii",
         "_Z20slm_mm_q6k_hmma_bs16PK6__halfPKhPvPKfiiii"},
        {"_Z20slm_mm_q4k_hmma_bs16PK6__halfPKhPvPKfiiii",
         "_Z20slm_mm_q6k_hmma_bs16PK6__halfPKhPvPKfiiii"}};
    CUmodule m;
    CU(cuModuleLoad(&m, path));
    for (int f = 0; f < 2; f++) {
        const char *const name = names[which][f];
        CU(cuModuleGetFunction(&g_fn[which][f], m, name));
        int regs = 0, smem = 0;
        CU(cuFuncGetAttribute(&regs, CU_FUNC_ATTRIBUTE_NUM_REGS, g_fn[which][f]));
        CU(cuFuncGetAttribute(&smem, CU_FUNC_ATTRIBUTE_SHARED_SIZE_BYTES, g_fn[which][f]));
        printf("  %-4s %-46s regs %d smem %d\n", KERNEL[which], name, regs, smem);
    }
}

struct Dev {
    void *w = nullptr, *x = nullptr, *bias = nullptr, *out = nullptr;
};

static void *put(const void *p, size_t bytes)
{
    void *d;
    CK(cudaMalloc(&d, bytes));
    CK(cudaMemcpy(d, p, bytes, cudaMemcpyHostToDevice));
    return d;
}

static Dev upload(const BsCase &c, const BsData &m)
{
    Dev d;
    d.w = put(m.w.data(), m.w.size());
    d.x = put(m.x.data(), m.x.size() * 2);
    if (!m.bias.empty()) {
        d.bias = put(m.bias.data(), m.bias.size() * 4);
    }
    CK(cudaMalloc(&d.out, (size_t)c.N * c.B * 4));
    return d;
}

static void release(Dev &d)
{
    for (void *p : {d.w, d.x, d.bias, d.out}) {
        if (p) {
            CK(cudaFree(p));
        }
    }
}

/* flag_nw: warps told to the kernel, normally the block's own count. */
static void launch(int which, const BsCase &c, const Dev &d, int flag_nw = 0)
{
    /* slm_mm_*_hmma_bs16 take 4 to 8 warps, by N, and are told how many. */
    const bool has_nw = which == 2 || (which == 1 && c.q6);
    const int nw = has_nw ? bs16_nw(true, c.N) : 8;
    const int per_cta = which ? 16 * nw : 120, grid = (c.N + per_cta - 1) / per_cta;
    int K = c.K, N = c.N, B = c.B;
    int flags = (c.f16 ? 1 : 0) | (has_nw ? (flag_nw ? flag_nw : nw) << 8 : 0);
    void *w = d.w, *x = d.x, *bias = d.bias, *out = d.out;
    void *args[] = {&x, &w, &out, &bias, &K, &N, &B, &flags};
    CU(cuLaunchKernel(g_fn[which][c.q6], grid, 1, 1, 32, nw, 1, 0, 0, args, nullptr));
}

static bool check(int which, const BsCase &c, const BsData &m, const Dev &d, int flag_nw = 0)
{
    std::vector<uint8_t> got((size_t)c.N * c.B * 4);
    CK(cudaMemset(d.out, 0xFF, got.size())); /* NaN: unwritten outputs fail */
    launch(which, c, d, flag_nw);
    CK(cudaDeviceSynchronize());
    CK(cudaMemcpy(got.data(), d.out, got.size(), cudaMemcpyDeviceToHost));
    return bs_report(KERNEL[which], c, m, got.data());
}

struct Shape {
    bool q6;
    int K, N;
    int qwen, llama; /* launches per 64-row step of each model */
};
/* gate and up; q and out; ffn_down (half the layers Q4_K, half Q6_K); and
 * Llama's K and V, 512 rows. The Q6_K ones are in mm-bs16-instr.py too. */
static const Shape SHAPES[] = {
    {false, 1536, 8960, 56, 0}, {false, 1536, 1536, 56, 0}, {false, 8960, 1536, 14, 0},
    {true, 8960, 1536, 14, 0},  {false, 2048, 8192, 0, 32}, {false, 2048, 2048, 0, 32},
    {false, 8192, 2048, 0, 8},  {true, 8192, 2048, 0, 8},   {false, 2048, 512, 0, 24},
    {true, 2048, 512, 0, 8},
};

/* new over bs instructions for a shape, from mm-bs16-instr.py; 0 if unknown. */
static double instr_ratio(const std::string &path, const Shape &s)
{
    FILE *f = path.empty() ? nullptr : fopen(path.c_str(), "r");
    if (!f) {
        return 0;
    }
    int q6, K, N;
    double a, b, r = 0;
    while (fscanf(f, "%d %d %d %lf %lf", &q6, &K, &N, &a, &b) == 5) {
        if (q6 == (int)s.q6 && K == s.K && N == s.N) {
            r = b / a;
        }
    }
    fclose(f);
    return r;
}

int main(int argc, char **argv)
{
    bool timing = true;
    int runs = 21;
    std::string raw = "mm_bs16_bench_raw.csv", instr, old;
    if (argc < 3) {
        fprintf(stderr, "usage: %s bs.cubin new.cubin [--old old.cubin] [--checks-only] [--runs N] "
                        "[--raw file] [--instr file]\n", argv[0]);
        return 2;
    }
    for (int i = 3; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--checks-only") {
            timing = false;
        } else if (a == "--runs" && i + 1 < argc) {
            runs = std::max(1, atoi(argv[++i]));
        } else if (a == "--raw" && i + 1 < argc) {
            raw = argv[++i];
        } else if (a == "--instr" && i + 1 < argc) {
            instr = argv[++i];
        } else if (a == "--old" && i + 1 < argc) {
            old = argv[++i];
        } else {
            fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    cudaDeviceProp prop;
    CK(cudaGetDeviceProperties(&prop, 0));
    CK(cudaSetDevice(0));
    CK(cudaDeviceSynchronize()); /* creates the context cuModuleLoad needs */
    printf("mm_bs16_bench: %s, %d SMs, L2 %d KB, CUDA %d\n", prop.name, prop.multiProcessorCount,
           (int)(prop.l2CacheSize / 1024), CUDART_VERSION);
    load(argv[1], 0);
    load(argv[2], 1);
    const int nk = old.empty() ? 2 : 3;
    if (nk == 3) {
        load(old.c_str(), 2);
    }

    int fails[3] = {0, 0, 0}, checks = 0;
    int old_fails[2] = {0, 0}; /* q4k, q6k */
    uint32_t seed = 1;
    printf("\nchecks against the exact reference:\n");
    for (const BsCase &c : bs_cases(true)) {
        const BsData m = bs_make(c, ++seed);
        Dev d = upload(c, m);
        for (int k = 0; k < nk; k++) {
            const bool ok = check(k, c, m, d);
            fails[k] += !ok;
            old_fails[c.q6] += k == 2 && !ok;
        }
        checks++;
        release(d);
    }
    /* The checks must be able to fail: a launch of 6 warps told it has 8. */
    {
        const BsCase c{true, 512, 1536, 64, BSX_PLAIN, false, false};
        const BsData m = bs_make(c, 5);
        Dev d = upload(c, m);
        printf("must fail (wrong warp count):\n");
        if (check(1, c, m, d, 8)) {
            printf("  the wrong launch PASSED: the checks prove nothing\n");
            fails[1]++;
        }
        release(d);
    }
    printf("checks: new failed %d of %d, bs failed %d of %d\n", fails[1], checks, fails[0], checks);
    if (nk == 3) {
        printf("checks: old failed %d of %d, q4k %d, q6k %d (it must fail some of each)\n", fails[2],
               checks, old_fails[0], old_fails[1]);
    }
    fflush(stdout);
    if (fails[0] || fails[1] || (nk == 3 && (!old_fails[0] || !old_fails[1]))) {
        printf("verdict: STOP, no timing\n");
        return 1;
    }
    if (!timing) {
        return 0;
    }

    const size_t scrub_n = (16u << 20) / 16;
    uint4 *scrub;
    uint32_t *sink;
    CK(cudaMalloc(&scrub, scrub_n * 16));
    CK(cudaMemset(scrub, 1, scrub_n * 16));
    CK(cudaMalloc(&sink, 4));
    FILE *csv = fopen(raw.c_str(), "w");
    if (!csv) {
        perror(raw.c_str());
        return 2;
    }
    fprintf(csv, "q6,K,N,B,kernel,run,us\n");
    cudaEvent_t e0, e1;
    CK(cudaEventCreate(&e0));
    CK(cudaEventCreate(&e1));
    printf("\ntiming: 3 warm-up runs, %d runs, L2 scrubbed before each launch, us per launch\n"
           "time and instr (q6k) are new over bs. If stalls do not shrink with the instruction\n"
           "count, time stays above instr.\n", runs);
    int bad = 0;
    std::string broken;
    double step[2][3] = {{0}, {0}}; /* [model][KERNEL] ms at 64 rows */
    for (int B : {64, 40, 24, 16, 9}) {
        for (const Shape &s : SHAPES) {
            const BsCase c{s.q6, s.K, s.N, B, BSX_PLAIN, false, true};
            const BsData m = bs_make(c, 7);
            Dev d = upload(c, m);
            /* Wake the clocks again: building the data left the GPU idle. */
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) {
                l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                CK(cudaDeviceSynchronize());
            }
            std::vector<double> t[3];
            for (int r = -3; r < runs; r++) {
                for (int j = 0; j < nk; j++) {
                    const int k = (j + r + 3) % nk;
                    l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                    CK(cudaEventRecord(e0));
                    launch(k, c, d);
                    CK(cudaEventRecord(e1));
                    CK(cudaEventSynchronize(e1));
                    float ms;
                    CK(cudaEventElapsedTime(&ms, e0, e1));
                    if (r >= 0) {
                        t[k].push_back(1000.0 * ms);
                        fprintf(csv, "%d,%d,%d,%d,%s,%d,%.3f\n", s.q6, s.K, s.N, B,
                                KERNEL[k], r, 1000.0 * ms);
                    }
                }
            }
            bad += !check(1, c, m, d); /* the shape that was timed is right too */
            double med[3] = {0, 0, 0};
            printf("  %s K=%-5d N=%-5d B=%-2d", s.q6 ? "q6k" : "q4k", s.K, s.N, B);
            for (int k = 0; k < nk; k++) {
                std::sort(t[k].begin(), t[k].end());
                med[k] = t[k][t[k].size() / 2];
                printf("  %s %8.1f (%.1f..%.1f)", KERNEL[k], med[k], t[k].front(), t[k].back());
            }
            for (int k = 0; k < nk && B == 64; k++) {
                step[0][k] += med[k] * s.qwen / 1e3;
                step[1][k] += med[k] * s.llama / 1e3;
            }
            printf("  time %.3f", med[1] / med[0]);
            const double ir = instr_ratio(instr, s);
            if (B == 64 && ir > 0) {
                printf(" instr %.3f", ir); /* counted at 64 rows */
            }
            if (nk == 3) {
                printf(" new/old %.3f", med[1] / med[2]);
            }
            if (med[1] > RULE_TOL * med[0]) {
                char line[96];
                snprintf(line, sizeof(line), "  %s K=%d N=%d B=%d: new takes %.3f of bs\n",
                         s.q6 ? "q6k" : "q4k", s.K, s.N, B, med[1] / med[0]);
                broken += line;
            }
            printf("\n");
            fflush(stdout);
            release(d);
        }
    }
    fclose(csv);
    printf("\nper 64-row step, these matmuls only (medians times launches per step):\n");
    for (int i = 0; i < 2; i++) {
        printf("  %-14s bs %.1f ms, new %.1f ms, old %.1f ms: new saves %.1f ms (%.3f)\n",
               i ? "Llama-3.2-1B" : "Qwen2.5-1.5B", step[i][0], step[i][1], step[i][2],
               step[i][0] - step[i][1], step[i][1] / step[i][0]);
    }
    printf("mm_bs16_bench: %d failed checks after timing\n%s", bad, broken.c_str());
    printf("verdict: %s\n", bad ? "STOP" : broken.empty() ? "KEEP" : "CHANGE");
    return bad ? 1 : 0;
}
