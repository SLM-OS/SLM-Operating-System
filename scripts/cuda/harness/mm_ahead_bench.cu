/*
 * mm_ahead_bench.cu - trial: Q4_K prefill matmuls that load ahead with cp.async
 * (trial_mm_ahead.cu) against slm_mm_q4k_hmma_bs and _bs16 (#1166). Checks
 * against the exact reference first; no timing unless all of them pass.
 *
 * run-mm-ahead-bench.sh builds and runs it, and holds the decision rule's text.
 *   ./mm_ahead_bench bs.cubin bs16.cubin ahead.cubin [--checks-only] [--runs N]
 *                    [--raw file.csv] [--profile <kernel>]
 * --profile launches one kernel twice at K 1536, N 8960, B 64 with no checks,
 * for ncu to wrap.
 */
#include <cuda.h>

#include <algorithm>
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

struct Kern {
    const char *name, *symbol;
    int file, rows; /* cubin argument; weight rows per warp, 0 for bs16's nw rule */
    CUfunction fn;
};
static Kern g_k[] = {
    {"bs", "_Z18slm_mm_q4k_hmma_bsPK6__halfPKhPvPKfiiii", 0, 15, nullptr},
    {"bs16", "_Z20slm_mm_q4k_hmma_bs16PK6__halfPKhPvPKfiiii", 1, 0, nullptr},
    {"a0", "trial_q4k_a0", 2, 15, nullptr},
    {"a1", "trial_q4k_a1", 2, 15, nullptr},
    {"a2", "trial_q4k_a2", 2, 15, nullptr},
    {"a1r16", "trial_q4k_a1r16", 2, 16, nullptr},
    {"a2r16", "trial_q4k_a2r16", 2, 16, nullptr},
};
enum { NK = 7, K_BS = 0, K_BS16 = 1, K_A0 = 2, K_A1 = 3 };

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

/* short_n: launch one CTA short, which must fail the check. */
static void launch(int k, const BsCase &c, const Dev &d, bool short_n = false)
{
    const int nw = g_k[k].rows ? 8 : bs16_nw(c.N);
    const int per = nw * (g_k[k].rows ? g_k[k].rows : 16);
    int K = c.K, N = c.N, B = c.B;
    int flags = (c.f16 ? 1 : 0) | (g_k[k].rows ? 0 : nw << 8);
    const int grid = (N + per - 1) / per - (short_n ? 1 : 0);
    void *w = d.w, *x = d.x, *bias = d.bias, *out = d.out;
    void *args[] = {&x, &w, &out, &bias, &K, &N, &B, &flags};
    CU(cuLaunchKernel(g_k[k].fn, grid, 1, 1, 32, nw, 1, 0, 0, args, nullptr));
}

static bool check(int k, const BsCase &c, const BsData &m, const Dev &d, bool short_n = false)
{
    std::vector<uint8_t> got((size_t)c.N * c.B * 4);
    CK(cudaMemset(d.out, 0xFF, got.size())); /* NaN: unwritten outputs fail */
    launch(k, c, d, short_n);
    CK(cudaDeviceSynchronize());
    CK(cudaMemcpy(got.data(), d.out, got.size(), cudaMemcpyDeviceToHost));
    return bs_report(g_k[k].name, c, m, got.data());
}

struct Shape {
    int K, N, qwen, llama; /* Q4_K launches per 64-row step */
};
static const Shape SHAPES[] = {
    {1536, 8960, 56, 0}, {1536, 1536, 56, 0}, {8960, 1536, 14, 0}, {2048, 8192, 0, 32},
    {2048, 2048, 0, 32}, {8192, 2048, 0, 8},  {2048, 512, 0, 24},
};
enum { NS = 7 };

/* What PR #1715 picks today: bs16 where it needs fewer rounds of 16 CTAs. */
static int current(int N)
{
    auto rounds = [N](int per) { return ((N + per - 1) / per + 15) / 16; };
    return rounds(16 * bs16_nw(N)) < rounds(120) ? K_BS16 : K_BS;
}

int main(int argc, char **argv)
{
    bool timing = true;
    int runs = 21;
    std::string raw = "mm_ahead_bench_raw.csv", profile;
    if (argc < 4) {
        fprintf(stderr, "usage: %s bs.cubin bs16.cubin ahead.cubin [--checks-only] [--runs N] "
                        "[--raw file] [--profile kernel]\n", argv[0]);
        return 2;
    }
    for (int i = 4; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--checks-only") {
            timing = false;
        } else if (a == "--runs" && i + 1 < argc) {
            runs = std::max(1, atoi(argv[++i]));
        } else if (a == "--raw" && i + 1 < argc) {
            raw = argv[++i];
        } else if (a == "--profile" && i + 1 < argc) {
            profile = argv[++i];
        } else {
            fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    cudaDeviceProp prop;
    CK(cudaGetDeviceProperties(&prop, 0));
    CK(cudaSetDevice(0));
    CK(cudaDeviceSynchronize()); /* creates the context cuModuleLoad needs */
    printf("mm_ahead_bench: %s, %d SMs, L2 %d KB, CUDA %d\n", prop.name, prop.multiProcessorCount,
           (int)(prop.l2CacheSize / 1024), CUDART_VERSION);
    printf("shared memory per SM %zu, largest per CTA %zu, registers per SM %d\n",
           prop.sharedMemPerMultiprocessor, prop.sharedMemPerBlock, prop.regsPerMultiprocessor);
    CUmodule mod[3];
    for (int i = 0; i < 3; i++) {
        CU(cuModuleLoad(&mod[i], argv[1 + i]));
    }
    for (Kern &k : g_k) {
        CU(cuModuleGetFunction(&k.fn, mod[k.file], k.symbol));
        int regs = 0, smem = 0;
        CU(cuFuncGetAttribute(&regs, CU_FUNC_ATTRIBUTE_NUM_REGS, k.fn));
        CU(cuFuncGetAttribute(&smem, CU_FUNC_ATTRIBUTE_SHARED_SIZE_BYTES, k.fn));
        /* 2048 warp-registers of 32 lanes per SM, allocated in eights. */
        const size_t by_reg = 2048 / ((regs + 7) / 8 * 8) / 8;
        const size_t by_smem = smem ? prop.sharedMemPerMultiprocessor / smem : 99;
        printf("  %-6s regs %3d smem %5d: %zu CTAs per SM\n", k.name, regs, smem,
               std::min(by_reg, by_smem));
    }

    if (!profile.empty()) {
        const BsCase c{false, 1536, 8960, 64, BSX_PLAIN, false, true};
        BsCase tiny = c;
        tiny.N = 16; /* the reference is not used here */
        BsData m = bs_make(tiny, 7);
        std::vector<uint8_t> w;
        while (w.size() < (size_t)c.N * (c.K / 256) * 144) {
            w.insert(w.end(), m.w.begin(), m.w.end());
        }
        m.w = w;
        Dev d = upload(c, m);
        for (int k = 0; k < NK; k++) {
            if (profile == g_k[k].name) {
                launch(k, c, d);
                CK(cudaDeviceSynchronize());
                launch(k, c, d);
                CK(cudaDeviceSynchronize());
                printf("profiled %s\n", g_k[k].name);
                return 0;
            }
        }
        return 2;
    }

    int fails = 0, checks = 0;
    uint32_t seed = 1;
    printf("\nchecks against the exact reference:\n");
    for (const BsCase &c : bs_cases(true)) {
        seed++;
        if (c.q6) {
            continue;
        }
        const BsData m = bs_make(c, seed);
        Dev d = upload(c, m);
        for (int k = 0; k < NK; k++) {
            fails += !check(k, c, m, d);
            checks++;
        }
        release(d);
    }
    {
        const BsCase c{false, 512, 1536, 64, BSX_PLAIN, false, false};
        const BsData m = bs_make(c, 5);
        Dev d = upload(c, m);
        printf("must fail (one CTA short):\n");
        if (check(K_A1, c, m, d, true)) {
            printf("  the wrong launch PASSED: the checks prove nothing\n");
            fails++;
        }
        release(d);
    }
    printf("checks: %d failed of %d\n", fails, checks);
    fflush(stdout);
    if (fails) {
        printf("DECISION: STOP, a kernel is wrong; no timing\n");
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
    fprintf(csv, "K,N,B,kernel,run,us\n");
    cudaEvent_t e0, e1;
    CK(cudaEventCreate(&e0));
    CK(cudaEventCreate(&e1));
    printf("\ntiming: 3 warm-up rounds, %d rounds, all kernels in every round in rotating order, L2\n"
           "scrubbed before each launch; median us (min..max), then the ratio to bs\n", runs);
    int bad = 0;
    double med[2][NS][NK];
    for (int bi = 0; bi < 2; bi++) {
        const int B = bi ? 40 : 64;
        for (int si = 0; si < NS; si++) {
            const Shape &s = SHAPES[si];
            const BsCase c{false, s.K, s.N, B, BSX_PLAIN, false, true};
            const BsData m = bs_make(c, 7);
            Dev d = upload(c, m);
            /* Wake the clocks again: building the data left the GPU idle. */
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) {
                l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                CK(cudaDeviceSynchronize());
            }
            std::vector<double> t[NK];
            for (int r = -3; r < runs; r++) {
                for (int j = 0; j < NK; j++) {
                    const int k = (j + r + NK) % NK;
                    l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                    CK(cudaEventRecord(e0));
                    launch(k, c, d);
                    CK(cudaEventRecord(e1));
                    CK(cudaEventSynchronize(e1));
                    float ms;
                    CK(cudaEventElapsedTime(&ms, e0, e1));
                    if (r >= 0) {
                        t[k].push_back(1000.0 * ms);
                        fprintf(csv, "%d,%d,%d,%s,%d,%.3f\n", s.K, s.N, B, g_k[k].name, r,
                                1000.0 * ms);
                    }
                }
            }
            printf("K=%d N=%d B=%d\n", s.K, s.N, B);
            for (int k = 0; k < NK; k++) {
                bad += !check(k, c, m, d); /* the shape that was timed is right too */
                std::sort(t[k].begin(), t[k].end());
                med[bi][si][k] = t[k][t[k].size() / 2];
                printf("  %-6s %8.1f (%.1f..%.1f)  %.3f%s\n", g_k[k].name, med[bi][si][k],
                       t[k].front(), t[k].back(), med[bi][si][k] / med[bi][si][K_BS],
                       k == current(s.N) ? "  <- PR #1715" : "");
            }
            fflush(stdout);
            release(d);
        }
    }
    fclose(csv);

    /* The rule, fixed before the run; run-mm-ahead-bench.sh has it in words. */
    double cur[2] = {0, 0}, step[2][NK] = {};
    int best = K_A1;
    for (int k = 0; k < NK; k++) {
        for (int si = 0; si < NS; si++) {
            step[0][k] += med[0][si][k] * SHAPES[si].qwen / 1e3;
            step[1][k] += med[0][si][k] * SHAPES[si].llama / 1e3;
        }
    }
    for (int si = 0; si < NS; si++) {
        cur[0] += med[0][si][current(SHAPES[si].N)] * SHAPES[si].qwen / 1e3;
        cur[1] += med[0][si][current(SHAPES[si].N)] * SHAPES[si].llama / 1e3;
    }
    printf("\nQ4_K matmuls per 64-row step, ms (medians times launches per step)\n");
    printf("  %-14s Qwen2.5-1.5B %6.1f  Llama-3.2-1B %6.1f\n", "PR #1715", cur[0], cur[1]);
    for (int k = 0; k < NK; k++) {
        printf("  %-14s Qwen2.5-1.5B %6.1f  Llama-3.2-1B %6.1f\n", g_k[k].name, step[0][k],
               step[1][k]);
        if (k >= K_A1 && step[0][k] < step[0][best]) {
            best = k;
        }
    }
    const double big = med[0][0][best] / med[0][0][current(SHAPES[0].N)], all = step[0][best] / cur[0];
    const double ahead = med[0][0][K_A1] / med[0][0][K_A0];
    printf("shapes where %s is below 0.97 of PR #1715's choice at 64 and at 40 rows:", g_k[best].name);
    for (int si = 0; si < NS; si++) {
        const int c = current(SHAPES[si].N);
        if (med[0][si][best] < 0.97 * med[0][si][c] && med[1][si][best] < 0.97 * med[1][si][c]) {
            printf(" %dx%d", SHAPES[si].K, SHAPES[si].N);
        }
    }
    printf("\nload-ahead: a1/a0 at 1536x8960 %.3f: %s\n", ahead,
           ahead <= 0.90 ? "waiting for loads was a real cost" : "the wait for loads is NOT the cost");
    printf("DECISION: %s (best %s: 1536x8960 %.3f, Qwen Q4_K step %.3f, limit 0.900 for both; "
           "%d failed checks after timing)\n",
           bad ? "STOP" : big <= 0.90 && all <= 0.90 ? "GO" : "NO-GO", g_k[best].name, big, all, bad);
    return bad ? 1 : 0;
}
