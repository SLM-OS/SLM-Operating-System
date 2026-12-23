/*
 * mm_emu.h - what the prefill matmuls (slm_mm_bs16.cu, slm_mm_pf.cu) need to run
 * on the host through gqa_emu.h: slm_common.cuh's helpers and the b16_*
 * primitives, and a buffer that ends at a PROT_NONE page.
 */
#ifndef MM_EMU_H
#define MM_EMU_H

#include <sys/mman.h>
#include <unistd.h>

#include "gqa_emu.h"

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

#define SLM_BS16_EMU 1

#endif /* MM_EMU_H */
