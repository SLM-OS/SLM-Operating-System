/*
 * mm_pf_bench.cu - the prefill matmuls of slm_mm_pf.cu against the kernels a
 * prompt step uses now, under JetPack (#1744), at 64 to 512 rows.
 *
 * "now" is what kernel/gpu/slm_prog.c launches at 64 rows (slm_mm_q4k_hmma_ahead,
 * slm_mm_q6k_hmma_bs16, and slm_mm_*_hmma_b8 split per x tile for N <= 256),
 * launched once per 64 rows. Every other column is one launch for all rows.
 *
 * Checks against the exact reference of mm_bs16_check.h run first; a kernel that
 * fails one is not timed. Then every shape and row count is timed with all
 * columns taking turns, the L2 scrubbed before each. At the end: the best column
 * per shape, and the matmul time of a prompt step per 64 rows, for "now" and for
 * the best columns, with the rule printed beside it (METHOD.md of the evidence).
 *
 *   ./mm_pf_bench now.cubin b8q4.cubin b8q6.cubin pf.cubin [--checks-only]
 *                 [--runs N] [--raw file.csv]
 * run-mm-pf-bench.sh builds and runs it.
 */
#include <cuda.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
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

struct Fn {
    CUfunction f;
    int smem; /* dynamic bytes, 0 for a static kernel */
};

static Fn get(CUmodule m, const char *base, int smem)
{
    const std::string name = "_Z" + std::to_string(strlen(base)) + base + "PK6__halfPKhPvPKfiiii";
    Fn k{nullptr, smem};
    CU(cuModuleGetFunction(&k.f, m, name.c_str()));
    int regs = 0, st = 0;
    CU(cuFuncGetAttribute(&regs, CU_FUNC_ATTRIBUTE_NUM_REGS, k.f));
    CU(cuFuncGetAttribute(&st, CU_FUNC_ATTRIBUTE_SHARED_SIZE_BYTES, k.f));
    if (smem) {
        CU(cuFuncSetAttribute(k.f, CU_FUNC_ATTRIBUTE_MAX_DYNAMIC_SHARED_SIZE_BYTES, smem));
    }
    printf("  %-26s regs %3d smem %d\n", base, regs, st + smem);
    return k;
}

/* One way to launch a matmul. */
struct Col {
    std::string name;
    bool q6;
    Fn k;
    int xt, nw;
    bool xfirst;
};
static std::vector<Col> g_cols;
static Fn g_now[2], g_b8[2];

static int up(int a, int b) { return (a + b - 1) / b; }

struct Dev {
    char *w = nullptr, *x = nullptr, *bias = nullptr, *out = nullptr;
};

static void call(const Fn &k, int gx, int gy, int nw, void *x, void *w, void *out, void *bias, int K,
                 int N, int B, int flags)
{
    void *args[] = {&x, &w, &out, &bias, &K, &N, &B, &flags};
    CU(cuLaunchKernel(k.f, gx, gy, 1, 32, nw, 1, k.smem, 0, args, nullptr));
}

static void launch_now(const BsCase &c, const Dev &d)
{
    const int f16 = c.f16 ? 1 : 0, esz = c.f16 ? 2 : 4;
    for (int b = 0; b < c.B; b += 64) {
        const int B = std::min(64, c.B - b);
        void *x = d.x + (size_t)b * c.K * 2, *out = d.out + (size_t)b * c.N * esz;
        if (c.N <= 256) {
            call(g_b8[c.q6], up(c.N, 15), up(B, 8), 1, x, d.w, out, d.bias, c.K, c.N, B, f16 | 4);
        } else {
            const int nw = bs16_nw(c.q6, c.N);
            call(g_now[c.q6], up(c.N, 16 * nw), 1, nw, x, d.w, out, d.bias, c.K, c.N, B,
                 f16 | (c.q6 ? nw << 8 : 0));
        }
    }
}

static void launch_col(const Col &k, const BsCase &c, const Dev &d, int told_nw = 0)
{
    const int gn = up(c.N, 16 * k.nw), gb = up(c.B, 8 * k.xt);
    const int flags = (c.f16 ? 1 : 0) | (told_nw ? told_nw : k.nw) << 8 | (k.xfirst ? 0x1000 : 0);
    call(k.k, k.xfirst ? gb : gn, k.xfirst ? gn : gb, k.nw, d.x, d.w, d.out, d.bias, c.K, c.N, c.B,
         flags);
}

static char *put(const void *p, size_t bytes)
{
    void *d;
    CK(cudaMalloc(&d, bytes));
    CK(cudaMemcpy(d, p, bytes, cudaMemcpyHostToDevice));
    return (char *)d;
}

static Dev upload(const BsCase &c, const BsData &m)
{
    Dev d;
    d.w = put(m.w.data(), m.w.size());
    d.x = put(m.x.data(), m.x.size() * 2);
    if (!m.bias.empty()) {
        d.bias = put(m.bias.data(), m.bias.size() * 4);
    }
    CK(cudaMalloc((void **)&d.out, (size_t)c.N * c.B * 4));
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

template <class F>
static bool check(const std::string &name, const BsCase &c, const BsData &m, const Dev &d, F go)
{
    std::vector<uint8_t> got((size_t)c.N * c.B * 4);
    CK(cudaMemset(d.out, 0xFF, got.size())); /* NaN: unwritten outputs fail */
    go();
    CK(cudaDeviceSynchronize());
    CK(cudaMemcpy(got.data(), d.out, got.size(), cudaMemcpyDeviceToHost));
    return bs_report(name.c_str(), c, m, got.data());
}

/* Weights and x for timing: no reference, since computing one takes far longer
 * than the runs. Valid scales, so that no output is NaN. */
static BsData make_timed(const BsCase &c)
{
    BsData d;
    std::mt19937 rng(7);
    const size_t bytes = c.q6 ? 210 : 144, blocks = (size_t)c.K / 256 * c.N;
    d.w.resize(blocks * bytes);
    for (size_t i = 0; i + 4 <= d.w.size(); i += 4) {
        const uint32_t v = rng();
        memcpy(&d.w[i], &v, 4);
    }
    const uint16_t h[2] = {gg_f32_to_f16(c.q6 ? 3e-5f : 6e-5f), gg_f32_to_f16(5e-4f)};
    for (size_t b = 0; b < blocks; b++) {
        memcpy(&d.w[b * bytes + (c.q6 ? 208 : 0)], h, c.q6 ? 2 : 4);
    }
    d.x.resize((size_t)c.B * c.K);
    for (uint16_t &v : d.x) {
        v = (uint16_t)((rng() & 0x83FF) | 0x3800); /* +-0.5 to 1 */
    }
    return d;
}

struct Shape {
    const char *what;
    bool q6;
    int K, N;
    int qwen, llama; /* launches per prompt step */
};
static const Shape SHAPES[] = {
    {"gate, up", false, 1536, 8960, 56, 0}, {"q, o", false, 1536, 1536, 56, 0},
    {"down", false, 8960, 1536, 14, 0},     {"down", true, 8960, 1536, 14, 0},
    {"k, v", false, 1536, 256, 42, 0},      {"v", true, 1536, 256, 14, 0},
    {"gate, up", false, 2048, 8192, 0, 32}, {"q, o", false, 2048, 2048, 0, 32},
    {"down", false, 8192, 2048, 0, 8},      {"down", true, 8192, 2048, 0, 8},
    {"k, v", false, 2048, 512, 0, 24},      {"v", true, 2048, 512, 0, 8},
};

int main(int argc, char **argv)
{
    bool timing = true;
    int runs = 9;
    std::string raw = "mm_pf_bench_raw.csv";
    if (argc < 5) {
        fprintf(stderr, "usage: %s now.cubin b8q4.cubin b8q6.cubin pf.cubin [--checks-only] "
                        "[--runs N] [--raw file]\n", argv[0]);
        return 2;
    }
    for (int i = 5; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--checks-only") {
            timing = false;
        } else if (a == "--runs" && i + 1 < argc) {
            runs = std::max(1, atoi(argv[++i]));
        } else if (a == "--raw" && i + 1 < argc) {
            raw = argv[++i];
        } else {
            fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    cudaDeviceProp prop;
    CK(cudaGetDeviceProperties(&prop, 0));
    CK(cudaSetDevice(0));
    CK(cudaDeviceSynchronize()); /* creates the context cuModuleLoad needs */
    printf("mm_pf_bench: %s, %d SMs, L2 %d KB, CUDA %d\n", prop.name, prop.multiProcessorCount,
           (int)(prop.l2CacheSize / 1024), CUDART_VERSION);
    CUmodule m[4];
    for (int i = 0; i < 4; i++) {
        CU(cuModuleLoad(&m[i], argv[1 + i]));
    }
    g_now[0] = get(m[0], "slm_mm_q4k_hmma_ahead", 0);
    g_now[1] = get(m[0], "slm_mm_q6k_hmma_bs16", 0);
    g_b8[0] = get(m[1], "slm_mm_q4k_hmma_b8", 0);
    g_b8[1] = get(m[2], "slm_mm_q6k_hmma_b8", 0);
    /* Shared memory: PF_SMEM_* of slm_mm_pf.cu. */
    const Fn q4_8 = get(m[3], "slm_mm_q4k_hmma_pf8", 45056);
    const Fn q4_16 = get(m[3], "slm_mm_q4k_hmma_pf16", 69632);
    const Fn q6_8 = get(m[3], "slm_mm_q6k_hmma_pf8", 65536);
    const Fn q6_8s = get(m[3], "slm_mm_q6k_hmma_pf8s", 65536);
    const Fn q6_16 = get(m[3], "slm_mm_q6k_hmma_pf16", 79872);
    const Fn q6_16s = get(m[3], "slm_mm_q6k_hmma_pf16s", 79872);
    for (bool xf : {false, true}) {
        const std::string o = xf ? "x" : "w"; /* which CTAs are neighbours */
        for (int nw : {8, 6, 4}) {
            const std::string n = "/" + std::to_string(nw) + o;
            g_cols.push_back({"pf8" + n, false, q4_8, 8, nw, xf});
            g_cols.push_back({"pf8" + n, true, q6_8, 8, nw, xf});
            g_cols.push_back({"pf8s" + n, true, q6_8s, 8, nw, xf});
            if (nw <= 6) {
                g_cols.push_back({"pf16" + n, false, q4_16, 16, nw, xf});
                g_cols.push_back({"pf16" + n, true, q6_16, 16, nw, xf});
                g_cols.push_back({"pf16s" + n, true, q6_16s, 16, nw, xf});
            }
        }
    }

    printf("\nchecks against the exact reference:\n");
    std::map<std::string, int> bad; /* q4k/q6k + kernel name */
    int checks = 0, fails = 0;
    uint32_t seed = 1;
    const auto key = [](const Col &k) {
        return std::string(k.q6 ? "q6k " : "q4k ") + k.name.substr(0, k.name.find('/'));
    };
    std::vector<BsCase> cs;
    for (bool q6 : {false, true}) {
        for (int n : {1, 15, 17, 65, 130}) {
            cs.push_back({q6, 256 * (1 + n % 3), n, n % 2 ? 64 : 73, BSX_PLAIN, n % 2 == 1, n % 3 == 0});
        }
        for (int b : {9, 65, 127, 129, 200, 257}) {
            cs.push_back({q6, 768, 40, b, BSX_PLAIN, b % 2 == 0, false});
        }
        for (BsX x : {BSX_MEAN, BSX_SPIKE, BSX_6EM4, BSX_2EM4, BSX_2EM5, BSX_POS, BSX_MIX, BSX_BIG,
                      BSX_BIGPOS}) {
            cs.push_back({q6, 1536, 64, 130, x, false, false});
        }
        cs.push_back({q6, 8960, 1536, 128, BSX_PLAIN, false, true});
        cs.push_back({q6, 1536, 256, 512, BSX_MEAN, true, true});
    }
    for (const BsCase &c : cs) {
        const BsData dt = bs_make(c, ++seed);
        Dev d = upload(c, dt);
        fails += !check("now", c, dt, d, [&] { launch_now(c, d); });
        checks++;
        for (const Col &k : g_cols) {
            if (k.q6 == c.q6) {
                const bool ok = check(k.name, c, dt, d, [&] { launch_col(k, c, d); });
                checks++;
                fails += !ok;
                bad[key(k)] += !ok;
            }
        }
        release(d);
    }
    { /* The checks must be able to fail. */
        const BsCase c{true, 512, 1536, 64, BSX_PLAIN, false, false};
        const BsData dt = bs_make(c, 5);
        Dev d = upload(c, dt);
        const Col k{"pf8/6", true, q6_8, 8, 6, false};
        printf("must fail (6 warps told they are 8):\n");
        if (check(k.name, c, dt, d, [&] { launch_col(k, c, d, 8); })) {
            printf("  the wrong launch PASSED: the checks prove nothing\n");
            return 1;
        }
        release(d);
    }
    printf("checks: %d of %d failed\n", fails, checks);
    for (const auto &b : bad) {
        printf("  %-12s %s\n", b.first.c_str(), b.second ? "FAILED, not timed" : "passed all");
    }
    fflush(stdout);
    if (!timing) {
        return fails ? 1 : 0;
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
    fprintf(csv, "q6,K,N,B,col,run,us\n");
    cudaEvent_t e0, e1;
    CK(cudaEventCreate(&e0));
    CK(cudaEventCreate(&e1));
    printf("\ntiming: 2 warm-up runs, %d runs, L2 scrubbed before each; median us per launch and,\n"
           "in brackets, per 64 rows; every column launches all rows\n", runs);
    const int BS[] = {64, 128, 256, 512, 65, 100, 129, 200};
    std::map<int, double> sum[2][2]; /* [model][now, best], ms per step */
    std::map<int, std::map<std::string, double>> by[2]; /* one kernel and order everywhere */
    for (const Shape &s : SHAPES) {
        BsCase big{s.q6, s.K, s.N, 512, BSX_PLAIN, false, true};
        const BsData dt = make_timed(big);
        Dev d = upload(big, dt);
        for (int B : BS) {
            const BsCase c{s.q6, s.K, s.N, B, BSX_PLAIN, false, true};
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(200)) {
                l2_scrub<<<64, 256>>>(scrub, scrub_n, sink); /* wake the clocks */
                CK(cudaDeviceSynchronize());
            }
            std::vector<const Col *> cols{nullptr};
            for (const Col &k : g_cols) {
                if (k.q6 == s.q6 && !bad[key(k)]) {
                    cols.push_back(&k);
                }
            }
            const int nc = (int)cols.size();
            std::vector<std::vector<double>> t(nc);
            for (int r = -2; r < runs; r++) {
                for (int j = 0; j < nc; j++) {
                    const int i = (j + r + 2) % nc;
                    l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                    CK(cudaEventRecord(e0));
                    if (i == 0) {
                        launch_now(c, d);
                    } else {
                        launch_col(*cols[i], c, d);
                    }
                    CK(cudaEventRecord(e1));
                    CK(cudaEventSynchronize(e1));
                    float ms;
                    CK(cudaEventElapsedTime(&ms, e0, e1));
                    if (r >= 0) {
                        t[i].push_back(1000.0 * ms);
                        fprintf(csv, "%d,%d,%d,%d,%s,%d,%.3f\n", s.q6, s.K, s.N, B,
                                i ? cols[i]->name.c_str() : "now", r, 1000.0 * ms);
                    }
                }
            }
            printf("%s %-8s K=%-5d N=%-5d B=%-4d", s.q6 ? "q6k" : "q4k", s.what, s.K, s.N, B);
            double now = 0, best = 1e30;
            std::string bname;
            for (int i = 0; i < nc; i++) {
                std::sort(t[i].begin(), t[i].end());
                const double med = t[i][t[i].size() / 2];
                const std::string n = i ? cols[i]->name : "now";
                printf(" %s %.0f (%.1f)", n.c_str(), med, med * 64 / B);
                if (i == 0) {
                    now = med;
                } else if (med < best) {
                    best = med;
                    bname = n;
                }
            }
            printf(" | best %s %.3f of now\n", bname.c_str(), best / now);
            fflush(stdout);
            for (int md = 0; md < 2; md++) {
                const int n = md ? s.llama : s.qwen;
                sum[md][0][B] += now * n / 1e3;
                sum[md][1][B] += best * n / 1e3;
            }
        }
        release(d);
    }
    fclose(csv);
    printf("\nmatmuls of a prompt step without the LM head, ms (per 64 rows):\n");
    for (int md = 0; md < 2; md++) {
        for (int B : BS) {
            const double f = 64.0 / B;
            printf("  %-14s B=%-4d now %.2f (%.2f)  best %.2f (%.2f)\n",
                   md ? "Llama-3.2-1B" : "Qwen2.5-1.5B", B, sum[md][0][B], sum[md][0][B] * f,
                   sum[md][1][B], sum[md][1][B] * f);
        }
    }
    return 0;
}
