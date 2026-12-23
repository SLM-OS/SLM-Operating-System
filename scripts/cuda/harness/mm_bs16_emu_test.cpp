/*
 * mm_bs16_emu_test.cpp - slm_mm_q4k_hmma_ahead and slm_mm_q6k_hmma_bs16 on the
 * host, lane by lane (#1166).
 *
 * Runs scripts/cuda/slm/slm_mm_bs16.cu through gqa_emu.h on every case of
 * mm_bs16_check.h against the exact reference, with the warps in lockstep and
 * serialised between barriers in both orders, and the Q4_K kernel's cp.async
 * landing as late and as early as its waits allow. W and x end at a PROT_NONE
 * page, so a read past either faults. Outputs start as NaN and have a guard
 * value past the last row.
 *
 *   g++ -O2 -std=c++17 -fopenmp -I. -I../slm mm_bs16_emu_test.cpp -o mm_bs16_emu
 *   ./mm_bs16_emu [--full] [--only <text>] [--bs16-only]
 *   ./mm_bs16_emu [--x <file>] --gguf <model.gguf> <tensor> <rows>
 *
 * slm_mm_bs.cu runs on every case as well, as the reference; --bs16-only leaves
 * it out. --only runs the cases whose name contains the text, and it is an error
 * if there are none. --gguf runs the first rows of a real tensor instead of the
 * cases, --x with 64 rows of FP16 x from a file instead of random ones.
 * -DBS16_KERNEL_SRC='"file.cu"' runs another copy of the source (the mutants of
 * mm-bs16-emu-test.sh). Exit status 0 when every check passes, 1 when one
 * fails, 2 when nothing ran.
 */
#include <sys/mman.h>
#include <unistd.h>

#include "gqa_emu.h"
#include "mm_bs16_check.h"

/* What slm_common.cuh gives the kernel on the device. */
typedef uint16_t half;
struct slm_x16 {
    uint32_t w0, w1, w2, w3;
};
#define B16_FN static inline
B16_FN float slm_h2f(uint32_t h) { return gqemu::h2f((uint16_t)h); }
B16_FN uint32_t slm_f2h(float v) { return gqemu::f2h(v); }
B16_FN void slm_store_out(void *out, long i, float v, int flags)
{
    if (flags & 1) {
        ((uint16_t *)out)[i] = gqemu::f2h(v);
    } else {
        ((float *)out)[i] = v;
    }
}
B16_FN void b16_mma(float (&c)[4], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                    uint32_t b0, uint32_t b1)
{
    gq_mma(c, a0, a1, a2, a3, b0, b1);
}
B16_FN void b16_sync() { gq_syncthreads(); }
B16_FN void b16_cp16(void *dst, const void *src)
{
    if (((uintptr_t)dst | (uintptr_t)src) & 15) {
        gqemu::die("cp.async at an address that is not 16-byte aligned");
    }
    volatile uint8_t probe = *(const uint8_t *)src; /* fault at issue, not at the wait */
    (void)probe;
    gq_cp16(dst, src, true);
}
B16_FN void b16_commit() { gq_cp_commit(); }
B16_FN void b16_wait1() { gq_cp_wait1(); }
B16_FN void b16_wait0() { gq_cp_wait0(); }
/* prmt with a zero second operand. */
B16_FN uint32_t b16_perm(uint32_t v, uint32_t s)
{
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) {
        const uint32_t k = (s >> (4 * i)) & 7;
        r |= (k < 4 ? (v >> (8 * k)) & 0xFFu : 0u) << (8 * i);
    }
    return r;
}

#define SLM_BS16_EMU 1
#ifndef BS16_KERNEL_SRC
#define BS16_KERNEL_SRC "slm_mm_bs16.cu"
#endif
#include BS16_KERNEL_SRC

/* slm_mm_bs.cu on the same cases, as the reference for what they ask of a
 * kernel. It is written for the device alone, so its CUDA words are given
 * meanings here: shared memory is static, one CTA runs at a time. The guard
 * keeps slm_common.cuh out; what follows is its share of the file. */
#define SLM_COMMON_CUH
#define SLM_INL static inline
#define SLM_MM_XQ 8
#define SLM_H_ONE2 0x3C003C00u
#define __shared__ static
#define __global__ static inline
#define __align__(n) __attribute__((aligned(n)))
struct BsDim {
    int x, y;
};
static int g_block;
#define blockIdx (BsDim{g_block, 0})
#define threadIdx (BsDim{gqemu::cta()->cur & 31, gqemu::cta()->cur >> 5})
SLM_INL void __syncthreads() { gq_syncthreads(); }
SLM_INL float __shfl_sync(uint32_t, float v, int src)
{
    return gq_shfl_xor(v, (gqemu::cta()->cur & 31) ^ src);
}
SLM_INL void slm_mma(float &c0, float &c1, float &c2, float &c3, uint32_t a0, uint32_t a1,
                     uint32_t a2, uint32_t a3, uint32_t b0, uint32_t b1)
{
    float c[4] = {c0, c1, c2, c3};
    gq_mma(c, a0, a1, a2, a3, b0, b1);
    c0 = c[0];
    c1 = c[1];
    c2 = c[2];
    c3 = c[3];
}
SLM_INL size_t slm_xstride(int K, int) { return (size_t)K; }
SLM_INL float slm_xq_d(const half *, int, int, int) { return 1.0f; }
template <bool XQ> SLM_INL float slm_acc_q4(float acc, float d, float k, float c, float off, float s)
{
    return XQ ? fmaf(d, fmaf(-off, s, k * c), acc) : fmaf(-off, s, fmaf(k, c, acc));
}
#include "../slm/slm_mm_bs.cu"

/* n bytes whose end touches a PROT_NONE page. */
struct Guarded {
    uint8_t *base, *p;
    size_t span, pg;
    Guarded(const void *init, size_t bytes) : pg((size_t)sysconf(_SC_PAGESIZE))
    {
        span = (bytes + pg - 1) / pg * pg;
        base = (uint8_t *)mmap(nullptr, span + pg, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            perror("mmap");
            exit(3);
        }
        mprotect(base + span, pg, PROT_NONE);
        p = base + span - bytes;
        memcpy(p, init, bytes);
    }
    ~Guarded() { munmap(base, span + pg); }
};

static bool run_bs(const BsCase &c, const BsData &d)
{
    const Guarded w(d.w.data(), d.w.size()), x(d.x.data(), d.x.size() * 2);
    std::vector<uint8_t> out((size_t)c.B * c.N * 4, 0xFF);
    char none;
    for (g_block = 0; g_block < (c.N + 119) / 120; g_block++) {
        gqemu::run_cta(8, &none, 0, [&](int, int) {
            (c.q6 ? slm_mm_q6k_hmma_bs : slm_mm_q4k_hmma_bs)(
                (const half *)x.p, w.p, out.data(), c.bias ? d.bias.data() : nullptr, c.K, c.N, c.B,
                c.f16 ? 1 : 0);
        });
    }
    return bs_report("bs", c, d, out.data());
}

static bool run(const BsCase &c, const BsData &d, const char *name)
{
    alignas(16) static b16_q4_smem s4;
    alignas(16) static b16_q6_smem s6;
    const Guarded w(d.w.data(), d.w.size()), x(d.x.data(), d.x.size() * 2);
    const size_t esz = c.f16 ? 2 : 4, bytes = (size_t)c.B * c.N * esz;
    std::vector<uint8_t> out(bytes + 64, 0xFF);
    const int nw = bs16_nw(c.q6, c.N), flags = (c.f16 ? 1 : 0) | (c.q6 ? nw << 8 : 0);
    const float *bias = c.bias ? d.bias.data() : nullptr;
    for (int cta = 0; cta < bs16_grid(c.q6, c.N); cta++) {
        if (c.q6) {
            gqemu::run_cta(nw, &s6, sizeof(s6), [&](int lane, int wp) {
                b16_q6k_body((const half *)x.p, w.p, out.data(), bias, c.K, c.N, c.B, flags, lane,
                             wp, cta, &s6);
            });
        } else {
            gqemu::run_cta(nw, &s4, sizeof(s4), [&](int lane, int wp) {
                b16_q4k_body((const half *)x.p, w.p, out.data(), bias, c.K, c.N, c.B, flags, lane,
                             wp, cta, &s4);
            });
        }
    }
    bool ok = bs_report(name, c, d, out.data());
    for (size_t i = bytes; i < out.size(); i++) {
        if (out[i] != 0xFF) {
            printf("  FAIL: write past the output at byte %zu\n", i - bytes);
            return false;
        }
    }
    return ok;
}

/* The first `rows` rows of a real tensor, random x of every kind. */
static int run_gguf(const char *path, const char *name, int rows, const char *xfile)
{
    static Gguf g;
    if (!gguf_read(path, g) || !g.tensors.count(name)) {
        fprintf(stderr, "%s: no tensor %s\n", path, name);
        return 2;
    }
    GgufTensor t = g.tensors[name];
    int fails = 0;
    for (BsX kind : {BSX_PLAIN, BSX_MEAN, BSX_SPIKE}) {
        if (xfile) {
            kind = BSX_REAL;
        }
        const BsCase c{t.type == GGML_Q6_K, (int)t.dim0, rows, 64, kind, false, false};
        BsData d = bs_make(c, 11);
        if (xfile) {
            FILE *f = fopen(xfile, "rb");
            if (!f || fread(d.x.data(), 2, d.x.size(), f) != d.x.size()) {
                fprintf(stderr, "%s: not %d rows of %d FP16 values\n", xfile, c.B, c.K);
                return 2;
            }
            fclose(f);
        }
        memcpy(d.w.data(), g.data.data() + t.offset, d.w.size());
        GgufTensor f = t;
        f.offset = 0;
        for (int r = 0; r < rows; r++) {
            std::vector<float> row(c.K);
            gg_decode_row(d.w.data(), f, r, row.data());
            for (int b = 0; b < c.B; b++) {
                double s = 0;
                for (int k = 0; k < c.K; k++) {
                    s += (double)row[k] * (double)gg_f16_to_f32(d.x[(size_t)b * c.K + k]);
                }
                d.ref[(size_t)b * c.N + r] = s;
            }
        }
        printf("%s:\n", name);
        fails += !run_bs(c, d);
        fails += !run(c, d, "bs16");
        if (xfile) {
            break;
        }
    }
    return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
    bool full = false, with_bs = true;
    std::string only;
    const char *xfile = nullptr;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--full") {
            full = true;
        } else if (a == "--only" && i + 1 < argc) {
            only = argv[++i];
        } else if (a == "--bs16-only") {
            with_bs = false;
        } else if (a == "--x" && i + 1 < argc) {
            xfile = argv[++i];
        } else if (a == "--gguf" && i + 3 < argc) {
            return run_gguf(argv[i + 1], argv[i + 2], atoi(argv[i + 3]), xfile);
        } else {
            fprintf(stderr, "usage: %s [--full] [--only text] [--bs16-only] "
                            "[[--x file] --gguf model tensor rows]\n", argv[0]);
            return 2;
        }
    }
    /* Warp order between barriers, then when cp.async lands (E: at issue, else
     * at the wait). Q6_K has no cp.async: the first three cover it. */
    const struct {
        gqemu::Sched sched;
        gqemu::CpMode cp;
        const char *name;
    } modes[] = {{gqemu::GQ_EMU_LOCKSTEP, gqemu::GQ_EMU_CP_LATE, "bs16"},
                 {gqemu::GQ_EMU_SERIAL, gqemu::GQ_EMU_CP_LATE, "bs16/S"},
                 {gqemu::GQ_EMU_SERIAL_REV, gqemu::GQ_EMU_CP_LATE, "bs16/R"},
                 {gqemu::GQ_EMU_LOCKSTEP, gqemu::GQ_EMU_CP_EARLY, "bs16/E"},
                 {gqemu::GQ_EMU_SERIAL, gqemu::GQ_EMU_CP_EARLY, "bs16/SE"},
                 {gqemu::GQ_EMU_SERIAL_REV, gqemu::GQ_EMU_CP_EARLY, "bs16/RE"}};
    int fails = 0, checks = 0;
    uint32_t seed = 1;
    printf("mm_bs16_emu_test: %s\n", BS16_KERNEL_SRC);
    for (const BsCase &c : bs_cases(full)) {
        seed++;
        if (bs_name(c).find(only) == std::string::npos) {
            continue;
        }
        const BsData d = bs_make(c, seed);
        if (with_bs) {
            gqemu::sched_mode() = gqemu::GQ_EMU_LOCKSTEP;
            fails += !run_bs(c, d);
            checks++;
        }
        for (const auto &m : modes) {
            if (c.q6 && m.cp == gqemu::GQ_EMU_CP_EARLY) {
                continue;
            }
            gqemu::sched_mode() = m.sched;
            gqemu::cp_mode() = m.cp;
            fails += !run(c, d, m.name);
            checks++;
            if (c.N * (long)c.K > 1000000) {
                break; /* the full shapes run once */
            }
        }
        fflush(stdout);
    }
    printf("mm_bs16_emu_test: %d of %d checks failed (%ld mma emulated)\n", fails, checks,
           gqemu::n_mma());
    return checks == 0 ? 2 : fails ? 1 : 0;
}
