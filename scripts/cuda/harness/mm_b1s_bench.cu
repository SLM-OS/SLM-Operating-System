/*
 * mm_b1s_bench.cu - slm_mm_q6k_hmma_b1s against slm_mm_q6k_hmma_b1 under
 * JetPack (#1488): checks against the exact reference, then time per launch.
 *
 *   nvcc -O3 -std=c++17 -arch=sm_87 -Xcompiler -fopenmp -lgomp -I../slm \
 *        mm_b1s_bench.cu -o mm_b1s_bench
 *   ./mm_b1s_bench [--checks-only | --no-checks] [--runs N] [--raw file.csv]
 *
 * Needs no model file: weights are random Q6_K blocks (mm_b1s_check.h) in the
 * shapes of the two models. The L2 is scrubbed before every launch, as in
 * gqa_bench. slm_bw's rows give the read ceiling on the same bytes, once in
 * the tile shape of the b1 kernel and once in whole rows.
 */
#include <cstdio>
#include <string>

#include "../slm/slm_mm_b1.cu"
#include "../slm/slm_mm_b1s.cu"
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

/* Every byte of W once, 512 contiguous bytes per load, no arithmetic. */
__global__ void read_rows(const uint8_t *W, uint32_t *sink, size_t bytes)
{
    const size_t per = (bytes / gridDim.x) & ~(size_t)511;
    const uint8_t *p = W + blockIdx.x * per + 16 * threadIdx.x;
    uint32_t a = 0;
    for (size_t o = 0; o < per; o += 512) {
        const slm_x16 v = *reinterpret_cast<const slm_x16 *>(p + o);
        a ^= v.w0 ^ v.w1 ^ v.w2 ^ v.w3;
    }
    if (a == 0x9E3779B9u) {
        *sink = a;
    }
}

/* As slm_prog.c's mm_nw. */
static int mm_nw(int K, int N)
{
    const int grid = (N + 14) / 15, want = (200 + grid - 1) / grid;
    return std::max(1, std::min(std::min(8, K / 256), want));
}

struct Dev {
    uint8_t *w;
    half *x;
    float *bias;
    void *out;
};

static void launch(bool staged, const MmCase &c, const Dev &d)
{
    const uint8_t *w = d.w + c.wlead;
    const int B = 1, grid = (c.N + 14) / 15, nw = staged ? 1 : mm_nw(c.K, c.N);
    int flags = (c.f16 ? SLM_MM_OUT_F16 : 0) | nw << 8;
    void *args[] = {(void *)&d.x, (void *)&w, (void *)&d.out, (void *)&d.bias,
                    (void *)&c.K, (void *)&c.N, (void *)&B, (void *)&flags};
    CK(cudaLaunchKernel(staged ? (void *)slm_mm_q6k_hmma_b1s : (void *)slm_mm_q6k_hmma_b1,
                        dim3(grid), dim3(32, nw, 1), args, 0, nullptr));
}

static Dev upload(const MmCase &c, const MmData &m)
{
    Dev d;
    CK(cudaMalloc(&d.w, m.w.size()));
    CK(cudaMemcpy(d.w, m.w.data(), m.w.size(), cudaMemcpyHostToDevice));
    CK(cudaMalloc(&d.x, m.x.size() * 2));
    CK(cudaMemcpy(d.x, m.x.data(), m.x.size() * 2, cudaMemcpyHostToDevice));
    d.bias = nullptr;
    if (!m.bias.empty()) {
        CK(cudaMalloc(&d.bias, m.bias.size() * 4));
        CK(cudaMemcpy(d.bias, m.bias.data(), m.bias.size() * 4, cudaMemcpyHostToDevice));
    }
    CK(cudaMalloc(&d.out, (size_t)c.N * 4));
    return d;
}

static void release(Dev &d)
{
    CK(cudaFree(d.w));
    CK(cudaFree(d.x));
    if (d.bias) {
        CK(cudaFree(d.bias));
    }
    CK(cudaFree(d.out));
}

static int check(const MmCase &c, const MmData &m, const Dev &d)
{
    int fails = 0;
    for (int staged = 0; staged < 2; staged++) {
        if (!staged && c.wlead % 16 != 0) {
            continue; /* same contract, but nothing launches b1 that way */
        }
        CK(cudaMemset(d.out, 0xFF, (size_t)c.N * 4)); /* NaN: unwritten rows fail */
        launch(staged != 0, c, d);
        CK(cudaDeviceSynchronize());
        std::vector<uint8_t> got((size_t)c.N * 4);
        CK(cudaMemcpy(got.data(), d.out, got.size(), cudaMemcpyDeviceToHost));
        fails += !mm_report(staged ? "b1s" : "b1", c, m, got.data());
    }
    return fails;
}

int main(int argc, char **argv)
{
    bool checks = true, timing = true;
    int runs = 21;
    std::string raw = "mm_b1s_bench_raw.csv";
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--checks-only") {
            timing = false;
        } else if (a == "--no-checks") {
            checks = false;
        } else if (a == "--runs" && i + 1 < argc) {
            runs = atoi(argv[++i]);
        } else if (a == "--raw" && i + 1 < argc) {
            raw = argv[++i];
        } else {
            fprintf(stderr, "usage: %s [--checks-only|--no-checks] [--runs N] [--raw file]\n", argv[0]);
            return 2;
        }
    }
    cudaDeviceProp prop;
    CK(cudaGetDeviceProperties(&prop, 0));
    printf("mm_b1s_bench: %s, %d SMs, L2 %d KB, CUDA %d\n", prop.name, prop.multiProcessorCount,
           (int)(prop.l2CacheSize / 1024), CUDART_VERSION);
    int fails = 0;
    if (checks) {
        uint32_t seed = 1;
        for (const MmCase &c : mm_cases()) {
            const MmData m = mm_make(c, seed++);
            Dev d = upload(c, m);
            fails += check(c, m, d);
            release(d);
        }
        printf("checks: %d failed\n", fails);
        fflush(stdout);
    }
    if (!timing) {
        return fails ? 1 : 0;
    }

    const size_t scrub_n = (16u << 20) / 16;
    uint4 *scrub;
    uint32_t *sink;
    CK(cudaMalloc(&scrub, scrub_n * 16));
    CK(cudaMemset(scrub, 1, scrub_n * 16));
    CK(cudaMalloc(&sink, 4));
    for (int i = 0; i < 400; i++) {
        l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
    }
    CK(cudaDeviceSynchronize());
    FILE *csv = fopen(raw.c_str(), "w");
    if (!csv) {
        perror(raw.c_str());
        return 2;
    }
    fprintf(csv, "K,N,kernel,run,us\n");
    cudaEvent_t e0, e1;
    CK(cudaEventCreate(&e0));
    CK(cudaEventCreate(&e1));

    /* The LM heads and ffn_down of both models, attn_v of both (which stay on
     * b1), and N = 1024, the smallest N that selects b1s. */
    const MmCase shapes[] = {
        {2048, 128256, 0, false, false}, {1536, 151936, 0, false, false},
        {8192, 2048, 0, false, true},    {8960, 1536, 0, false, true},
        {2048, 1024, 0, false, true},    {2048, 512, 0, false, true},
        {1536, 256, 0, true, true},
    };
    const char *names[] = {"b1", "b1s", "read"};
    printf("\ntiming: 3 warm-up runs, %d runs, L2 scrubbed before each launch\n", runs);
    for (const MmCase &c : shapes) {
        const MmData m = mm_make(c, 7);
        Dev d = upload(c, m);
        fails += check(c, m, d);
        const double bytes = (double)c.K / 256 * 210 * c.N;
        std::vector<double> t[3];
        for (int r = -3; r < runs; r++) {
            for (int j = 0; j < 3; j++) {
                const int k = (j + r + 3) % 3;
                l2_scrub<<<64, 256>>>(scrub, scrub_n, sink);
                CK(cudaEventRecord(e0));
                if (k == 2) {
                    read_rows<<<256, 32>>>(d.w, sink, (size_t)bytes);
                } else {
                    launch(k == 1, c, d);
                }
                CK(cudaEventRecord(e1));
                CK(cudaEventSynchronize(e1));
                float ms;
                CK(cudaEventElapsedTime(&ms, e0, e1));
                if (r >= 0) {
                    t[k].push_back(1000.0 * ms);
                    fprintf(csv, "%d,%d,%s,%d,%.3f\n", c.K, c.N, names[k], r, 1000.0 * ms);
                }
            }
        }
        for (int k = 0; k < 3; k++) {
            std::sort(t[k].begin(), t[k].end());
            const double med = t[k][t[k].size() / 2];
            printf("  K=%-5d N=%-6d %-5s med %9.2f us (min %9.2f max %9.2f) %6.1f GB/s\n", c.K, c.N,
                   names[k], med, t[k].front(), t[k].back(), bytes / med / 1e3);
        }
        fflush(stdout);
        release(d);
    }
    fclose(csv);
    printf("mm_b1s_bench: %d failed checks\n", fails);
    return fails ? 1 : 0;
}
