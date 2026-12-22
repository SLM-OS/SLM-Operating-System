/*
 * mm_b1s_emu_test.cpp - slm_mm_q6k_hmma_b1s on the host, lane by lane (#1488).
 *
 * Runs scripts/cuda/slm/slm_mm_b1s.cu through gqa_emu.h on every case of
 * mm_b1s_check.h against the exact reference, with cp.async landing at the
 * wait and at issue. W and x end at a PROT_NONE page, so a read past W's
 * 16-byte padding or past x faults. The output has a guard value past row N.
 *
 *   g++ -O2 -std=c++17 -fopenmp -I. -I../slm mm_b1s_emu_test.cpp -o mm_b1s_emu
 *
 * -DB1S_KERNEL_SRC='"file.cu"' runs another copy of the source (the mutants of
 * mm-b1s-emu-test.sh). Exit status 0 when every check passes, 1 otherwise.
 */
#include <sys/mman.h>
#include <unistd.h>

#include "gqa_emu.h"
#include "mm_b1s_check.h"

/* What slm_common.cuh gives the kernel on the device. */
typedef uint16_t half;
struct slm_x16 {
    uint32_t w0, w1, w2, w3;
};
#define B1S_FN static inline
#define SLM_XQ_RT false
B1S_FN float slm_xq_d_rt(const half *, int, int, int) { return 1.0f; }
B1S_FN float slm_h2f(uint32_t h) { return gqemu::h2f((uint16_t)h); }
B1S_FN void slm_store_out(void *out, long i, float v, int flags)
{
    if (flags & 1) {
        ((uint16_t *)out)[i] = gqemu::f2h(v);
    } else {
        ((float *)out)[i] = v;
    }
}
B1S_FN void b1s_mma(float (&c)[4], uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                    uint32_t b0, uint32_t b1)
{
    gq_mma(c, a0, a1, a2, a3, b0, b1);
}
B1S_FN void b1s_cp16(void *dst, const void *src)
{
    if ((((uintptr_t)dst | (uintptr_t)src) & 15) != 0) {
        gqemu::die("misaligned cp.async");
    }
    gq_cp16(dst, src, true);
}
B1S_FN void b1s_syncwarp() { gq_syncwarp(); }
B1S_FN void b1s_cp_wait()
{
    gq_cp_commit();
    gq_cp_wait0();
    gq_syncwarp();
}
B1S_FN float b1s_shfl(float v, int src) { return gq_shfl_xor(v, (gqemu::cta()->cur & 31) ^ src); }
B1S_FN uint32_t b1s_funnel(uint32_t lo, uint32_t hi, uint32_t sh)
{
    return (uint32_t)((((uint64_t)hi << 32) | lo) >> (sh & 31));
}
B1S_FN slm_x16 b1s_ld16(const void *p)
{
    const gq_u4 v = gq_ld16(p);
    return {v.x, v.y, v.z, v.w};
}

#define SLM_B1S_EMU 1
#ifndef B1S_KERNEL_SRC
#define B1S_KERNEL_SRC "slm_mm_b1s.cu"
#endif
#include B1S_KERNEL_SRC

/* n bytes whose end touches a PROT_NONE page. Never unmapped: small. */
static uint8_t *guarded(const void *init, size_t bytes)
{
    const size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    const size_t span = (bytes + pg - 1) / pg * pg;
    uint8_t *base = (uint8_t *)mmap(nullptr, span + pg, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
        perror("mmap");
        exit(3);
    }
    mprotect(base + span, pg, PROT_NONE);
    memcpy(base + span - bytes, init, bytes);
    return base + span - bytes;
}

int main()
{
    int fails = 0, checks = 0;
    alignas(16) static uint8_t sm[B1S_SMEM];
    uint32_t seed = 1;
    printf("mm_b1s_emu_test: %s\n", B1S_KERNEL_SRC);
    for (const MmCase &c : mm_cases()) {
        const MmData d = mm_make(c, seed++);
        const uint8_t *w = guarded(d.w.data(), d.w.size());
        const uint8_t *x = guarded(d.x.data(), d.x.size() * 2);
        for (int early = 0; early < 2; early++) {
            gqemu::cp_mode() = early ? gqemu::GQ_EMU_CP_EARLY : gqemu::GQ_EMU_CP_LATE;
            const size_t esz = c.f16 ? 2 : 4;
            std::vector<uint8_t> out((size_t)c.N * esz + 64, 0xA5);
            const int tiles = (c.N + B1S_ROWS - 1) / B1S_ROWS;
            for (int t = 0; t < tiles; t++) {
                gqemu::run_cta(1, sm, sizeof(sm), [&](int lane, int) {
                    b1s_body((const half *)x, w + c.wlead, out.data(),
                             c.bias ? d.bias.data() : nullptr, c.K, c.N, c.f16 ? 1 : 0, lane, t,
                             sm);
                });
            }
            bool ok = mm_report(early ? "b1s/early" : "b1s", c, d, out.data());
            for (size_t i = c.N * esz; i < out.size(); i++) {
                if (out[i] != 0xA5) {
                    printf("  FAIL: write past row N at byte %zu\n", i);
                    ok = false;
                    break;
                }
            }
            fails += !ok;
            checks++;
        }
    }
    printf("mm_b1s_emu_test: %d of %d checks failed (%ld mma emulated)\n", fails, checks,
           gqemu::n_mma());
    return fails ? 1 : 0;
}
