/*
 * trial_mm_ahead_emu.cpp - trial_mm_ahead.cu lane by lane on the host, on the
 * Q4_K cases of mm_bs16_check.h. Every case runs in lockstep and serialised in
 * both orders, each with the asynchronous copies landing as early and as late
 * as the source allows. W and x end at a PROT_NONE page.
 *
 *   trial_mm_ahead_emu [--only <text>] [--quick] [--ahead <0|1|2>] [--rows <15|16>]
 */
#include <sys/mman.h>
#include <unistd.h>

#include "gqa_emu.h"
#include "mm_bs16_check.h"

typedef uint16_t half;
struct alignas(16) slm_x16 {
    uint32_t w0, w1, w2, w3;
};
#define PA_FN static inline
PA_FN float slm_h2f(uint32_t h) { return gqemu::h2f((uint16_t)h); }
PA_FN uint32_t slm_f2h(float v) { return gqemu::f2h(v); }
PA_FN void slm_store_out(void *out, long i, float v, int flags)
{
    if (flags & 1) {
        ((uint16_t *)out)[i] = gqemu::f2h(v);
    } else {
        ((float *)out)[i] = v;
    }
}
PA_FN void pa_mma(float (&c)[4], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t b0,
                  uint32_t b1)
{
    gq_mma(c, a0, a1, a2, a3, b0, b1);
}
PA_FN void pa_sync() { gq_syncthreads(); }
PA_FN void pa_syncwarp() {}
/* A broadcast from one lane of each group, by XOR shuffles: every caller asks
 * for lane 28 + c, so lane (g, c) needs lane (7, c). */
PA_FN float pa_shfl(float v, int lane)
{
    gqemu::Lane &l = gqemu::me();
    const int self = gqemu::cta()->cur & 31;
    if (lane != 28 + (self & 3)) {
        gqemu::die("pa_shfl: unexpected lane");
    }
    float r = 0.0f;
    (void)l;
    for (int m = 0; m < 8; m++) {
        const float t = gq_shfl_xor(v, m << 2);
        if ((self >> 2 ^ m) == 7) {
            r = t;
        }
    }
    return r;
}
PA_FN void pa_cp16(void *dst, const void *src)
{
    if (((uintptr_t)dst | (uintptr_t)src) & 15) {
        gqemu::die("cp.async at an unaligned address");
    }
    volatile uint8_t probe = *(const uint8_t *)src; /* fault here, not at the wait */
    (void)probe;
    gq_cp16(dst, src, true);
}
PA_FN void pa_commit() { gq_cp_commit(); }
template <int N> PA_FN void pa_wait() { gq_cp_wait_n(N); }
PA_FN uint32_t pa_perm(uint32_t v, uint32_t s)
{
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) {
        const uint32_t k = (s >> (4 * i)) & 7;
        r |= (k < 4 ? (v >> (8 * k)) & 0xFFu : 0u) << (8 * i);
    }
    return r;
}
#define SLM_AHEAD_EMU 1
#ifndef AHEAD_SRC
#define AHEAD_SRC "trial_mm_ahead.cu"
#endif
#include AHEAD_SRC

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

template <int A, bool R16> static bool run(const BsCase &c, const BsData &d, const char *name)
{
    alignas(16) static pa_smem<A, R16> sm;
    const Guarded w(d.w.data(), d.w.size()), x(d.x.data(), d.x.size() * 2);
    const int per = 8 * (R16 ? 16 : 15);
    const size_t bytes = (size_t)c.B * c.N * (c.f16 ? 2 : 4);
    std::vector<uint8_t> out(bytes + 64, 0xFF);
    for (int cta = 0; cta < (c.N + per - 1) / per; cta++) {
        gqemu::run_cta(8, &sm, sizeof(sm), [&](int lane, int wp) {
            pa_q4k_body<A, R16>((const half *)x.p, w.p, out.data(),
                                c.bias ? d.bias.data() : nullptr, c.K, c.N, c.B, c.f16 ? 1 : 0,
                                lane, wp, cta, &sm);
        });
    }
    const bool ok = bs_report(name, c, d, out.data());
    for (size_t i = bytes; i < out.size(); i++) {
        if (out[i] != 0xFF) {
            printf("  %s: write past the output: FAIL\n", name);
            return false;
        }
    }
    return ok;
}

int main(int argc, char **argv)
{
    std::string only;
    bool quick = false;
    int ahead = -1, rows = 0;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--only" && i + 1 < argc) {
            only = argv[++i];
        } else if (a == "--quick") {
            quick = true;
        } else if (a == "--ahead" && i + 1 < argc) {
            ahead = atoi(argv[++i]);
        } else if (a == "--rows" && i + 1 < argc) {
            rows = atoi(argv[++i]);
        } else {
            return 2;
        }
    }
    struct V {
        int a, r;
        const char *n;
        bool (*f)(const BsCase &, const BsData &, const char *);
    };
    const V vs[] = {{0, 15, "a0", run<0, false>}, {1, 15, "a1", run<1, false>},
                    {2, 15, "a2", run<2, false>}, {1, 16, "a1r16", run<1, true>},
                    {2, 16, "a2r16", run<2, true>}};
    const gqemu::Sched sch[] = {gqemu::GQ_EMU_LOCKSTEP, gqemu::GQ_EMU_SERIAL,
                                gqemu::GQ_EMU_SERIAL_REV};
    int fails = 0, checks = 0;
    uint32_t seed = 1;
    for (const BsCase &c : bs_cases(false)) {
        seed++;
        if (c.q6 || bs_name(c).find(only) == std::string::npos || (quick && c.N > 200)) {
            continue;
        }
        const BsData d = bs_make(c, seed);
        for (const V &v : vs) {
            if ((ahead >= 0 && v.a != ahead) || (rows && v.r != rows)) {
                continue;
            }
            for (int m = 0; m < 6; m++) {
                gqemu::sched_mode() = sch[m % 3];
                gqemu::cp_mode() = m < 3 ? gqemu::GQ_EMU_CP_LATE : gqemu::GQ_EMU_CP_EARLY;
                const std::string n = std::string(v.n) + "/" + "LSR"[m % 3] + (m < 3 ? "l" : "e");
                fails += !v.f(c, d, n.c_str());
                checks++;
            }
        }
        fflush(stdout);
    }
    printf("trial_mm_ahead_emu: %d of %d checks failed\n", fails, checks);
    return checks == 0 ? 2 : fails ? 1 : 0;
}
