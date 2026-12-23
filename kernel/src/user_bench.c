/*
 * user_bench.c - EL0 programs of `ubench` (USER_BENCH=ON, #1673).
 *
 * What they measure is described in bench_user.h; the kernel side is
 * bench_user.c. As in user_smoke.c, everything here must land in
 * .text.user, the only kernel-image range mapped at EL0: no calls (the
 * buffers are volatile, so that no loop becomes memset or memcpy), no
 * switch tables and no string literals.
 */

#include "bench_user.h"
#include "user_syscall.h"

#define USER_BENCH_SECTION   __attribute__((section(".text.user"), used, noinline))

/* The kernel writes the result to x0 and restores x1-x30, so x0 is an
 * input and an output (#1554). */
SLMOS_USER_SYSCALL_INLINE int64_t ub_sys(uint64_t nr, uint64_t a0, uint64_t a1,
                                         uint64_t a2, uint64_t a3, uint64_t a4)
{
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x8)
                     : "memory");
    return (int64_t)x0;
}

SLMOS_USER_SYSCALL_INLINE void ub_done(int64_t status, uint64_t count)
{
    (void)ub_sys(SYS_UB_DONE, (uint64_t)status, count, 0, 0, 0);
    /* Refused only if this is no bench task: end the usual way. */
    sys_exit(1);
}

/*
 * Batches of one system call. arg: calls per batch (bits 0-15), batches
 * (16-31), call number (32-47), bytes to pass (48-63). All variants run the
 * same loop. Ends with the number of calls whose result was wrong.
 */
void user_bench_syscall_main(void *arg) USER_BENCH_SECTION;
void user_bench_syscall_main(void *arg)
{
    uint64_t a = (uint64_t)(uintptr_t)arg;
    const uint64_t calls = a & 0xFFFFu;
    const uint64_t batches = (a >> 16) & 0xFFFFu;
    const uint64_t nr = (a >> 32) & 0xFFFFu;
    const uint64_t len = (a >> 48) & 0xFFFFu;
    volatile uint64_t buf[UB_MSG_WORDS];
    uint64_t made = 0;
    uint64_t bad = 0;

    for (uint32_t w = 0; w < UB_MSG_WORDS; w++) {
        buf[w] = UB_PATTERN(UB_SYSCALL_I, w);
    }
    /* The handler returns first word ^ last word of what it copied. */
    const int64_t expect = len ? (int64_t)(buf[0] ^ buf[len / 8u - 1u]) : 0;

    for (uint64_t b = 0; b < UB_EMPTY_BATCHES + batches; b++) {
        const bool empty = b < UB_EMPTY_BATCHES;
        const uint64_t n = empty ? 0u : calls;

        if (ub_sys(SYS_UB_MARK, UB_MARK_BEGIN, 0, 0, 0, 0) != 0) {
            break;
        }
        for (uint64_t i = 0; i < n; i++) {
            int64_t r = ub_sys(nr, UB_H_STREAM, (uint64_t)(uintptr_t)buf, len, 0, 0);
            bad += (r != expect);
        }
        (void)ub_sys(SYS_UB_MARK, empty ? UB_MARK_END_EMPTY : UB_MARK_END,
                     0, 0, 0, 0);
        made += n;
    }
    ub_done((int64_t)bad, made);
}

/* Client. arg: calls (bits 0-15), bytes (16-31), call number (32-47). */
void user_bench_client_main(void *arg) USER_BENCH_SECTION;
void user_bench_client_main(void *arg)
{
    uint64_t a = (uint64_t)(uintptr_t)arg;
    const uint64_t calls = a & 0xFFFFu;
    const uint64_t bytes = (a >> 16) & 0xFFFFu;
    const uint64_t nr = (a >> 32) & 0xFFFFu;
    const uint64_t words = bytes / 8u;
    volatile uint64_t req[UB_MSG_WORDS];
    volatile uint64_t rep[UB_MSG_WORDS];
    int64_t status = 0;
    uint64_t i;

    for (i = 0; i < calls && status == 0; i++) {
        for (uint64_t w = 0; w < words; w++) {
            req[w] = UB_PATTERN(i, w);
        }
        int64_t r = ub_sys(nr, UB_H_CLIENT, (uint64_t)(uintptr_t)req, bytes,
                           (uint64_t)(uintptr_t)rep, bytes);
        if (r != (int64_t)bytes) {
            status = r < 0 ? r : UB_E_SIZE;
            break;
        }
        for (uint64_t w = 0; w < words; w++) {
            if (rep[w] != ~UB_PATTERN(i, w)) {
                status = UB_E_PAYLOAD;
            }
        }
    }
    ub_done(status, i);
}

/* Server: answers until the run is over. Same arg as the client; the call
 * number is the one it waits with: a combined reply and wait, or
 * SYS_UB_RECEIVE, and then it answers with SYS_UB_REPLY. */
void user_bench_server_main(void *arg) USER_BENCH_SECTION;
void user_bench_server_main(void *arg)
{
    uint64_t a = (uint64_t)(uintptr_t)arg;
    const uint64_t bytes = (a >> 16) & 0xFFFFu;
    const uint64_t nr = (a >> 32) & 0xFFFFu;
    const uint64_t words = bytes / 8u;
    volatile uint64_t req[UB_MSG_WORDS];
    volatile uint64_t rep[UB_MSG_WORDS];
    int64_t status = 0;
    uint64_t len = 0;           /* no reply before the first request */
    uint64_t i = 0;
    const bool separate = nr == SYS_UB_RECEIVE;

    while (status == 0) {
        int64_t r = separate
            ? ub_sys(nr, UB_H_SERVER, (uint64_t)(uintptr_t)req, bytes, 0, 0)
            : ub_sys(nr, UB_H_SERVER, (uint64_t)(uintptr_t)rep, len,
                     (uint64_t)(uintptr_t)req, bytes);
        if (r == UB_E_STOP) {
            break;
        }
        if (r != (int64_t)bytes) {
            status = r < 0 ? r : UB_E_SIZE;
            break;
        }
        for (uint64_t w = 0; w < words; w++) {
            const uint64_t v = req[w];
            if (v != UB_PATTERN(i, w)) {
                status = UB_E_PAYLOAD;
            }
            rep[w] = ~v;
        }
        len = bytes;
        i++;
        if (separate && status == 0) {
            status = ub_sys(SYS_UB_REPLY, UB_H_SERVER, (uint64_t)(uintptr_t)rep,
                            len, 0, 0);
        }
    }
    ub_done(status, i);
}

#if defined(ENABLE_BOOT_TESTS)
/* Makes the system calls SYS_UB_PROBE hands out and gives it each result. */
void user_bench_probe_main(void *arg) USER_BENCH_SECTION;
void user_bench_probe_main(void *arg)
{
    (void)arg;
    volatile uint64_t c[6];
    uint64_t n = 0;
    int64_t ret = 0;
    while (ub_sys(SYS_UB_PROBE, (uint64_t)(uintptr_t)c, (uint64_t)ret, 0, 0, 0) == 1) {
        ret = ub_sys(c[0], c[1], c[2], c[3], c[4], c[5]);
        n++;
    }
    ub_done(0, n);
}
#endif
