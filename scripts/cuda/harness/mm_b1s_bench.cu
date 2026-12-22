/*
 * mm_b1s_bench.cu - slm_mm_q6k_hmma_b1s against slm_mm_q6k_hmma_b1 under
 * JetPack (#1488): checks against the exact reference first, then time per
 * launch and the decision. Nothing is timed unless every check passed.
 *
 * run-mm-b1s-bench.sh builds and runs it. By hand:
 *   nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -ldl \
 *        mm_b1s_bench.cu -o mm_b1s_bench
 *   ./mm_b1s_bench kernels.txt [--checks-only] [--runs N] [--raw file.csv]
 *                  [--watch file]...
 *   ./mm_b1s_bench --decide file.csv      the summary of an earlier run, no GPU
 *
 * The two kernels come from the cubins that kernels.txt names, not from this
 * file, so the measured SASS is the operator library's (nvcc 12.0) whatever
 * toolkit the board has. This file's own kernels are the L2 scrub and the
 * plain read.
 *
 * Needs no model file: weights are random Q6_K blocks (mm_b1s_check.h) in the
 * shapes of Llama-3.2-1B and Qwen2.5-1.5B. The L2 is scrubbed before every
 * launch, as in gqa_bench. --watch prints a file (a clock rate) after each
 * shape, while the GPU is still at its running clock.
 */
#include <cuda.h>
#include <dlfcn.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "mm_b1s_check.h"

#define CK(call)                                                              \
    do {                                                                      \
        cudaError_t _e = (call);                                              \
        if (_e != cudaSuccess) {                                              \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,                \
                    cudaGetErrorString(_e));                                  \
            exit(3);                                                          \
        }                                                                     \
    } while (0)
#define CU(call)                                                              \
    do {                                                                      \
        CUresult _r = (call);                                                 \
        if (_r != CUDA_SUCCESS) {                                             \
            fprintf(stderr, "%s:%d: CUresult %d\n", __FILE__, __LINE__, (int)_r); \
            exit(3);                                                          \
        }                                                                     \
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

/* chunks x 512 bytes once, each CTA a contiguous range, no arithmetic. */
__global__ void read_rows(const uint8_t *W, uint32_t *sink, size_t chunks)
{
    const size_t lo = blockIdx.x * chunks / gridDim.x, hi = (blockIdx.x + 1) * chunks / gridDim.x;
    uint32_t a = 0;
    for (size_t i = lo; i < hi; i++) {
        const uint4 v = *reinterpret_cast<const uint4 *>(W + 512 * i + 16 * threadIdx.x);
        a ^= v.x ^ v.y ^ v.z ^ v.w;
    }
    if (a == 0x9E3779B9u) {
        *sink = a;
    }
}

/* ---- The kernels under test ---- */

/* Opened at run time, as libcudart does: JetPack keeps libcuda outside the
 * default link path. */
static struct {
    decltype(&::cuModuleLoad) load;
    decltype(&::cuModuleGetFunction) get;
    decltype(&::cuFuncGetAttribute) attr;
    decltype(&::cuLaunchKernel) launch;
} g_cu;

static CUfunction g_fn[2]; /* b1, b1s */

template <typename F> static void sym(void *h, const char *name, F *f)
{
    *f = reinterpret_cast<F>(dlsym(h, name));
    if (!*f) {
        fprintf(stderr, "libcuda has no %s\n", name);
        exit(3);
    }
}

/* kernels.txt lines: cubin mangled-name regs smem sha256, b1 then b1s. */
static void load_kernels(const char *list)
{
    void *h = dlopen("libcuda.so.1", RTLD_NOW);
    if (!h) {
        fprintf(stderr, "%s\n", dlerror());
        exit(3);
    }
    sym(h, "cuModuleLoad", &g_cu.load);
    sym(h, "cuModuleGetFunction", &g_cu.get);
    sym(h, "cuFuncGetAttribute", &g_cu.attr);
    sym(h, "cuLaunchKernel", &g_cu.launch);
    FILE *f = fopen(list, "r");
    if (!f) {
        perror(list);
        exit(2);
    }
    static const char *const want[2] = {"slm_mm_q6k_hmma_b1P", "slm_mm_q6k_hmma_b1sP"};
    for (int k = 0; k < 2; k++) {
        char cubin[256], name[256], sha[80];
        int regs, smem, r = 0, s = 0;
        if (fscanf(f, "%255s %255s %d %d %79s", cubin, name, &regs, &smem, sha) != 5 ||
            !strstr(name, want[k])) {
            fprintf(stderr, "%s: line %d is not the %s kernel\n", list, k + 1, k ? "b1s" : "b1");
            exit(2);
        }
        CUmodule m;
        CU(g_cu.load(&m, cubin));
        CU(g_cu.get(&g_fn[k], m, name));
        CU(g_cu.attr(&r, CU_FUNC_ATTRIBUTE_NUM_REGS, g_fn[k]));
        CU(g_cu.attr(&s, CU_FUNC_ATTRIBUTE_SHARED_SIZE_BYTES, g_fn[k]));
        printf("  %-4s %s: driver says regs %d smem %d, manifest %d %d, code sha256 %.16s\n",
               k ? "b1s" : "b1", cubin, r, s, regs, smem, sha);
    }
    fclose(f);
}

/* As slm_prog.c's mm_nw. */
static int mm_nw(int K, int N)
{
    const int grid = (N + 14) / 15, want = (200 + grid - 1) / grid;
    return std::max(1, std::min(std::min(8, K / 256), want));
}

struct Dev {
    uint8_t *w = nullptr;
    void *x = nullptr, *bias = nullptr, *out = nullptr;
};

/* told_K: the K the kernel is given, normally the case's own. */
static void launch(int k, const MmCase &c, const Dev &d, int told_K = 0)
{
    const int nw = k ? 1 : mm_nw(c.K, c.N);
    int K = told_K ? told_K : c.K, N = c.N, B = 1;
    int flags = (c.f16 ? 1 : 0) | nw << 8;
    void *w = d.w + c.wlead, *x = d.x, *bias = d.bias, *out = d.out;
    void *args[] = {&x, &w, &out, &bias, &K, &N, &B, &flags};
    CU(g_cu.launch(g_fn[k], (c.N + 14) / 15, 1, 1, 32, nw, 1, 0, 0, args, nullptr));
}

static void *put(const void *p, size_t bytes)
{
    void *d;
    CK(cudaMalloc(&d, bytes));
    CK(cudaMemcpy(d, p, bytes, cudaMemcpyHostToDevice));
    return d;
}

static Dev upload(const MmCase &c, const MmData &m)
{
    Dev d;
    d.w = (uint8_t *)put(m.w.data(), m.w.size());
    d.x = put(m.x.data(), m.x.size() * 2);
    if (!m.bias.empty()) {
        d.bias = put(m.bias.data(), m.bias.size() * 4);
    }
    CK(cudaMalloc(&d.out, (size_t)c.N * 4));
    return d;
}

static void release(Dev &d)
{
    for (void *p : {(void *)d.w, d.x, d.bias, d.out}) {
        if (p) {
            CK(cudaFree(p));
        }
    }
}

static bool check(int k, const MmCase &c, const MmData &m, const Dev &d, int told_K = 0)
{
    std::vector<uint8_t> got((size_t)c.N * 4);
    CK(cudaMemset(d.out, 0xFF, got.size())); /* NaN: unwritten rows fail */
    launch(k, c, d, told_K);
    CK(cudaDeviceSynchronize());
    CK(cudaMemcpy(got.data(), d.out, got.size(), cudaMemcpyDeviceToHost));
    return mm_report(k ? "b1s" : "b1", c, m, got.data());
}

/* ---- Shapes, summary and decision ---- */

struct Shape {
    int K, N;
    bool bias, f16;
    int llama, qwen; /* Q6_K launches per token of each model */
    const char *what;
};
static const Shape SHAPES[] = {
    {2048, 128256, false, false, 1, 0, "Llama LM head"},
    {1536, 151936, false, false, 0, 1, "Qwen LM head"},
    {8192, 2048, false, true, 8, 0, "Llama ffn_down"},
    {8960, 1536, false, true, 0, 14, "Qwen ffn_down"},
    {2048, 1024, false, true, 0, 0, "smallest N on b1s"},
    {2048, 512, false, true, 0, 0, "Llama attn_v, on b1"},
    {1536, 256, true, true, 0, 0, "Qwen attn_v, on b1"},
};
static const int NSHAPES = sizeof(SHAPES) / sizeof(SHAPES[0]);
static const char *const KNAME[3] = {"b1", "b1s", "read"};

struct Times {
    std::vector<double> t[NSHAPES][3];
};

static double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

/* The rule, fixed before any measurement: b1s has to be at least 5 % faster on
 * both LM heads and no slower on both ffn_down. N = 1024 only decides where the
 * selection starts. Returns false when the times are incomplete. */
static bool summarise(const Times &T)
{
    double med[NSHAPES][3], tok[2][2] = {{0, 0}, {0, 0}};
    printf("\nsummary, median us per launch (min..max):\n");
    for (int s = 0; s < NSHAPES; s++) {
        const Shape &h = SHAPES[s];
        const double bytes = (double)h.K / 256 * 210 * h.N;
        printf("  K=%-5d N=%-6d %-20s", h.K, h.N, h.what);
        for (int k = 0; k < 3; k++) {
            if (T.t[s][k].empty()) {
                printf("\nmm_b1s_bench: no times for %s\n", KNAME[k]);
                return false;
            }
            med[s][k] = median(T.t[s][k]);
            printf("  %s %.1f (%.1f..%.1f) %.1f GB/s", KNAME[k], med[s][k],
                   *std::min_element(T.t[s][k].begin(), T.t[s][k].end()),
                   *std::max_element(T.t[s][k].begin(), T.t[s][k].end()), bytes / med[s][k] / 1e3);
        }
        printf("  b1s/b1 %.3f\n", med[s][1] / med[s][0]);
        for (int k = 0; k < 2; k++) {
            tok[0][k] += med[s][k] * h.llama / 1e3;
            tok[1][k] += med[s][k] * h.qwen / 1e3;
        }
    }
    for (int i = 0; i < 2; i++) {
        printf("  %s, LM head and Q6_K ffn_down per token: b1 %.2f ms, b1s %.2f ms, saves %.2f ms\n",
               i ? "Qwen2.5-1.5B" : "Llama-3.2-1B", tok[i][0], tok[i][1], tok[i][0] - tok[i][1]);
    }
    double r[NSHAPES];
    for (int s = 0; s < NSHAPES; s++) {
        r[s] = med[s][1] / med[s][0];
    }
    printf("threshold: N=1024 b1s/b1 %.3f: %s\n", r[4],
           r[4] <= 1.0 ? "MM_B1S_MIN_N 1024 stands" : "raise MM_B1S_MIN_N to 1536");
    const bool heads = r[0] <= 0.95 && r[1] <= 0.95, down = r[2] <= 1.0 && r[3] <= 1.0;
    printf("DECISION: %s (b1s/b1: heads %.3f %.3f, limit 0.950; ffn_down %.3f %.3f, limit 1.000)\n",
           heads && down ? "MERGE, once the SLM-OS checks pass" : "NO MERGE", r[0], r[1], r[2], r[3]);
    return true;
}

static int decide(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return 2;
    }
    Times T;
    char line[128], name[16];
    int K, N, run;
    double us;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%d,%d,%15[^,],%d,%lf", &K, &N, name, &run, &us) != 5) {
            continue; /* the header */
        }
        for (int s = 0; s < NSHAPES; s++) {
            for (int k = 0; k < 3; k++) {
                if (SHAPES[s].K == K && SHAPES[s].N == N && !strcmp(name, KNAME[k])) {
                    T.t[s][k].push_back(us);
                }
            }
        }
    }
    fclose(f);
    return summarise(T) ? 0 : 2;
}

int main(int argc, char **argv)
{
    bool timing = true;
    int runs = 21;
    std::string raw = "mm_b1s_bench_raw.csv";
    std::vector<std::string> watch;
    if (argc == 3 && !strcmp(argv[1], "--decide")) {
        return decide(argv[2]);
    }
    if (argc < 2 || argv[1][0] == '-') {
        fprintf(stderr, "usage: %s kernels.txt [--checks-only] [--runs N] [--raw file] "
                        "[--watch file]... | --decide file.csv\n", argv[0]);
        return 2;
    }
    for (int i = 2; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--checks-only") {
            timing = false;
        } else if (a == "--runs" && i + 1 < argc) {
            runs = std::max(1, atoi(argv[++i]));
        } else if (a == "--raw" && i + 1 < argc) {
            raw = argv[++i];
        } else if (a == "--watch" && i + 1 < argc) {
            watch.push_back(argv[++i]);
        } else {
            fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    cudaDeviceProp prop;
    CK(cudaGetDeviceProperties(&prop, 0));
    CK(cudaSetDevice(0));
    CK(cudaDeviceSynchronize()); /* creates the context cuModuleLoad needs */
    printf("mm_b1s_bench: %s, %d SMs, L2 %d KB, CUDA %d\n", prop.name, prop.multiProcessorCount,
           (int)(prop.l2CacheSize / 1024), CUDART_VERSION);
    load_kernels(argv[1]);

    int fails[2] = {0, 0}, checks[2] = {0, 0}; /* b1, b1s */
    uint32_t seed = 1;
    printf("\nchecks against the exact reference:\n");
    for (const MmCase &c : mm_cases()) {
        const MmData m = mm_make(c, seed++);
        Dev d = upload(c, m);
        for (int k = 0; k < 2; k++) {
            if (k == 0 && c.wlead % 16 != 0) {
                continue; /* same contract, but nothing launches b1 that way */
            }
            fails[k] += !check(k, c, m, d);
            checks[k]++;
        }
        release(d);
    }
    /* The shapes that are timed, kept for the timing. */
    std::vector<MmCase> cs;
    std::vector<MmData> ms;
    std::vector<Dev> ds;
    for (const Shape &s : SHAPES) {
        cs.push_back({s.K, s.N, 0, s.bias, s.f16});
        ms.push_back(mm_make(cs.back(), 7));
        ds.push_back(upload(cs.back(), ms.back()));
        for (int k = 0; k < 2; k++) {
            fails[k] += !check(k, cs.back(), ms.back(), ds.back());
            checks[k]++;
        }
        fflush(stdout);
    }
    /* The checks must be able to fail: b1s told a K one block too short, so it
     * reads inside the buffers but from the wrong places. */
    printf("must fail (K one block short):\n");
    const bool blind = check(1, cs[4], ms[4], ds[4], cs[4].K - 256);
    printf("checks: b1s failed %d of %d, b1 failed %d of %d, the wrong launch %s\n", fails[1],
           checks[1], fails[0], checks[0], blind ? "PASSED" : "failed as it must");
    if (fails[1]) {
        printf("DECISION: NO MERGE (b1s is wrong; nothing was timed)\n");
    } else if (fails[0] || blind) {
        printf("DECISION: NONE, the benchmark is at fault (%s); nothing was timed\n",
               blind ? "its checks accept a wrong launch" : "the current kernel b1 fails its checks");
    }
    fflush(stdout);
    if (fails[0] || fails[1] || blind) {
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
    fprintf(csv, "K,N,kernel,run,us\n");
    cudaEvent_t e0, e1;
    CK(cudaEventCreate(&e0));
    CK(cudaEventCreate(&e1));
    printf("\ntiming: 3 warm-up runs, %d runs, b1 and b1s alternating, L2 scrubbed before each launch\n",
           runs);
    Times T;
    for (int s = 0; s < NSHAPES; s++) {
        const size_t chunks = (size_t)cs[s].K / 256 * 210 * cs[s].N / 512;
        /* Wake the clocks: the checks left the GPU idle in between. */
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) {
            l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
            CK(cudaDeviceSynchronize());
        }
        for (int r = -3; r < runs; r++) {
            const int first = (r + 4) % 2; /* b1 b1s read, then b1s b1 read */
            for (int k : {first, 1 - first, 2}) {
                l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                CK(cudaEventRecord(e0));
                if (k == 2) {
                    read_rows<<<256, 32>>>(ds[s].w, sink, chunks);
                } else {
                    launch(k, cs[s], ds[s]);
                }
                CK(cudaEventRecord(e1));
                CK(cudaEventSynchronize(e1));
                float ms_;
                CK(cudaEventElapsedTime(&ms_, e0, e1));
                if (r >= 0) {
                    T.t[s][k].push_back(1000.0 * ms_);
                    fprintf(csv, "%d,%d,%s,%d,%.3f\n", cs[s].K, cs[s].N, KNAME[k], r, 1000.0 * ms_);
                }
            }
        }
        printf("  K=%d N=%d timed;", cs[s].K, cs[s].N);
        for (const std::string &w : watch) {
            char v[64] = "unreadable\n";
            FILE *f = fopen(w.c_str(), "r");
            if (f) {
                if (!fgets(v, sizeof(v), f)) {
                    strcpy(v, "empty");
                }
                fclose(f);
            }
            v[strcspn(v, "\n")] = 0;
            printf(" %s=%s", w.c_str(), v);
        }
        printf("\n");
        fflush(stdout);
    }
    fclose(csv);
    int bad = 0;
    printf("\nthe timed shapes again, after the timing:\n");
    for (int s = 0; s < NSHAPES; s++) {
        for (int k = 0; k < 2; k++) {
            bad += !check(k, cs[s], ms[s], ds[s]);
        }
        release(ds[s]);
    }
    if (bad) {
        printf("DECISION: NO MERGE (%d checks failed after the timing)\n", bad);
        return 1;
    }
    return summarise(T) ? 0 : 2;
}
