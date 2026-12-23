/*
 * mm_pf_emu_test.cpp - the kernels of slm_mm_pf.cu on the host, lane by lane
 * (#1744), against the exact reference and pass rule of mm_bs16_check.h.
 *
 * Every case runs with the warps in lockstep and serialised between barriers in
 * both orders, and with cp.async landing as late and as early as its waits
 * allow. W and x end at a PROT_NONE page. Outputs start as NaN and have a guard
 * value past the last row.
 *
 *   g++ -O2 -std=c++17 -fopenmp -I. -I../slm mm_pf_emu_test.cpp -o mm_pf_emu
 *   ./mm_pf_emu [--only <text>] [--kernel <name>] [--part <i>/<n>]
 *
 * --only runs the cases whose name contains the text, --kernel one kernel, and
 * --part every n-th case, so that parts can run at the same time.
 * -DPF_KERNEL_SRC='"file.cu"' runs another copy of the source (the mutants of
 * mm-pf-emu-test.sh). Exit status 0 when every check passes, 1 when one fails, 2
 * when nothing ran.
 */
#include "mm_bs16_check.h"
#include "mm_emu.h"

#include "../slm/slm_mm_bs16.cu" /* the b16_* helpers */

B16_FN float pf_rcp(float v) { return 1.0f / v; }
B16_FN uint32_t pf_fma2(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t r = 0;
    for (int i = 0; i < 32; i += 16) {
        /* 11 by 11 bits plus 11 fit a double, so this rounds once. */
        const double v = (double)slm_h2f(a >> i) * slm_h2f(b >> i) + slm_h2f(c >> i);
        const _Float16 h = (_Float16)v;
        uint16_t bits;
        memcpy(&bits, &h, 2);
        r |= (uint32_t)bits << i;
    }
    return r;
}
B16_FN uint32_t pf_u32(const uint8_t *p, uint32_t mis)
{
    if ((uintptr_t)p & 3) {
        gqemu::die("32-bit load at an address that is not 4-byte aligned");
    }
    uint64_t v;
    memcpy(&v, p, 8);
    return (uint32_t)(v >> mis);
}

#ifndef PF_KERNEL_SRC
#define PF_KERNEL_SRC "slm_mm_pf.cu"
#endif
#include PF_KERNEL_SRC

struct PfCase {
    BsCase c;
    int nw;
    bool xfirst;
    bool zero = false; /* blocks of scale 0 among the others */
};

typedef void (*PfBody)(const half *, const uint8_t *, void *, const float *, int, int, int, int,
                       int, int, int, int, void *);
template <int XT, int NW>
static void body4(const half *x, const uint8_t *W, void *out, const float *bias, int K, int N, int B,
                  int flags, int lane, int w, int gx, int gy, void *sm)
{
    pf_q4k_body<XT, NW>(x, W, out, bias, K, N, B, flags, lane, w, gx, gy, (pf_q4_smem<XT, NW> *)sm);
}
template <int XT, int NW>
static void body6(const half *x, const uint8_t *W, void *out, const float *bias, int K, int N, int B,
                  int flags, int lane, int w, int gx, int gy, void *sm)
{
    pf_q6k_body<XT, NW>(x, W, out, bias, K, N, B, flags, lane, w, gx, gy, (pf_q6_smem<XT, NW> *)sm);
}

struct Kernel {
    const char *name;
    bool q6;
    int xt, max_nw;
    size_t smem;
    PfBody body;
};
static const Kernel KERNELS[] = {
    {"pf8", false, 8, 8, sizeof(pf_q4_smem<8, 8>), body4<8, 8>},
    {"pf16", false, 16, 6, sizeof(pf_q4_smem<16, 6>), body4<16, 6>},
    {"pf8", true, 8, 8, sizeof(pf_q6_smem<8, 8>), body6<8, 8>},
    {"pf16", true, 16, 6, sizeof(pf_q6_smem<16, 6>), body6<16, 6>},
};

static std::string pf_name(const PfCase &p)
{
    return bs_name(p.c) + (p.zero ? " zero" : "");
}

static bool run(const Kernel &k, const PfCase &p, const BsData &d, const char *mode)
{
    const BsCase &c = p.c;
    alignas(16) static uint8_t sm[256 * 1024];
    const Guarded w(d.w.data(), d.w.size()), x(d.x.data(), d.x.size() * 2);
    const size_t bytes = (size_t)c.B * c.N * (c.f16 ? 2 : 4);
    std::vector<uint8_t> out(bytes + 64, 0xFF);
    const int nw = std::min(p.nw, k.max_nw);
    const int gn = (c.N + 16 * nw - 1) / (16 * nw), gb = (c.B + 8 * k.xt - 1) / (8 * k.xt);
    const int flags = (c.f16 ? 1 : 0) | (nw << 8) | (p.xfirst ? SLM_PF_XFIRST : 0);
    const float *bias = c.bias ? d.bias.data() : nullptr;
    for (int i = 0; i < gn * gb; i++) {
        const int gx = i % (p.xfirst ? gb : gn), gy = i / (p.xfirst ? gb : gn);
        gqemu::run_cta(nw, sm, k.smem, [&](int lane, int wp) {
            k.body((const half *)x.p, w.p, out.data(), bias, c.K, c.N, c.B, flags, lane, wp, gx, gy,
                   sm);
        });
    }
    const std::string label = std::string(k.name) + mode + "/" + std::to_string(nw) +
                              (p.xfirst ? "x" : "");
    bool ok = bs_report(label.c_str(), c, d, out.data());
    for (size_t i = bytes; i < out.size(); i++) {
        if (out[i] != 0xFF) {
            printf("  FAIL: write past the output at byte %zu\n", i - bytes);
            return false;
        }
    }
    return ok;
}

static std::vector<PfCase> cases()
{
    std::vector<PfCase> v;
    for (bool q6 : {false, true}) {
        int i = 0;
        const auto add = [&](int K, int N, int B, BsX x, bool bias = false, bool f16 = false) {
            v.push_back({{q6, K, N, B, x, bias, f16}, 4 + i % 5, i % 2 == 1});
            i++;
        };
        for (int n : {1, 7, 8, 9, 15, 16, 17, 31, 63, 64, 65, 130}) {
            add(256 * (1 + n % 3), n, n % 2 ? 64 : 73, BSX_PLAIN, n % 2 == 1, n % 3 == 0);
        }
        for (int b : {1, 2, 8, 9, 47, 63, 64, 65, 100, 127, 128, 129, 200, 255, 256, 257}) {
            add(768, 40, b, BSX_PLAIN, b % 2 == 0);
        }
        for (BsX x : {BSX_MEAN, BSX_SPIKE, BSX_6EM4, BSX_2EM4, BSX_2EM5, BSX_POS, BSX_MIX, BSX_BIG,
                      BSX_BIGPOS}) {
            add(768, 64, 80, x);
        }
        for (BsX x : {BSX_PLAIN, BSX_MEAN}) {
            v.push_back({{q6, 1536, 64, 72, x, false, false}, 4, x == BSX_MEAN, true});
        }
        add(256 * 35, 32, 64, BSX_PLAIN);
        add(2048, 48, 72, BSX_MEAN, true, true);
        for (int nw = 4; nw <= 8; nw++) { /* two CTAs of weight rows, the last tile short */
            v.push_back({{q6, 512, 16 * nw + 23, 130, BSX_PLAIN, false, false}, nw, nw % 2 == 0});
        }
    }
    return v;
}

int main(int argc, char **argv)
{
    std::string only, kernel;
    int part = 0, parts = 1;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--only" && i + 1 < argc) {
            only = argv[++i];
        } else if (a == "--kernel" && i + 1 < argc) {
            kernel = argv[++i];
        } else if (a == "--part" && i + 1 < argc && sscanf(argv[i + 1], "%d/%d", &part, &parts) == 2) {
            i++;
        } else {
            fprintf(stderr, "usage: %s [--only text] [--kernel name] [--part i/n]\n", argv[0]);
            return 2;
        }
    }
    const struct {
        gqemu::Sched sched;
        gqemu::CpMode cp;
        const char *name;
    } modes[] = {{gqemu::GQ_EMU_LOCKSTEP, gqemu::GQ_EMU_CP_LATE, ""},
                 {gqemu::GQ_EMU_SERIAL, gqemu::GQ_EMU_CP_LATE, "S"},
                 {gqemu::GQ_EMU_SERIAL_REV, gqemu::GQ_EMU_CP_EARLY, "RE"},
                 {gqemu::GQ_EMU_SERIAL, gqemu::GQ_EMU_CP_EARLY, "SE"}};
    int fails = 0, checks = 0, n = 0;
    uint32_t seed = 1;
    for (const PfCase &p : cases()) {
        seed++;
        if (pf_name(p).find(only) == std::string::npos || n++ % parts != part) {
            continue;
        }
        const BsData d = bs_make(p.c, seed, p.zero);
        for (const Kernel &k : KERNELS) {
            if (k.q6 != p.c.q6 || (!kernel.empty() && kernel != k.name)) {
                continue;
            }
            for (const auto &m : modes) {
                gqemu::sched_mode() = m.sched;
                gqemu::cp_mode() = m.cp;
                fails += !run(k, p, d, m.name);
                checks++;
            }
        }
        fflush(stdout);
    }
    printf("mm_pf_emu_test: %d of %d checks failed (%ld mma emulated)\n", fails, checks,
           gqemu::n_mma());
    return checks == 0 ? 2 : fails ? 1 : 0;
}
