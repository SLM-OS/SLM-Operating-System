/*
 * user_smoke.c - Smoke EL0 task for #697 PR-4.
 *
 * Runs at EL0 in a per-task TTBR0_EL1 address space. Logs a fixed
 * banner via SYS_LOG, then exits via SYS_EXIT. Exists primarily to
 * prove that the EL0 entry plumbing (per-task L1 from PR-3, .text.user
 * + stack mappings from PR-4, ERET from user_entry.S) actually
 * delivers EL0 → EL1 → EL0 round-trips on QEMU virt and Pi 5.
 *
 * Section attributes ((".text.user") / (".rodata.user")) place all
 * symbols in the page-aligned `.text.user` linker output section so a
 * per-task L1 can map exactly this range with VMM_FLAG_USER without
 * exposing adjacent kernel pages. PC-relative references (adrp/add)
 * inside this section work at the user VA because the relative offset
 * between code and rodata is preserved by the contiguous user mapping.
 *
 * NOTE: every function defined here MUST carry the section attribute
 * — anything that falls into plain `.text` lives at a kernel VA the
 * user L1 doesn't map and would fault on first fetch.
 */

#include "user_syscall.h"
#if defined(ENABLE_BOOT_TESTS)
#include "../tests/user_abi_test.h"
#endif

#define USER_SMOKE_SECTION   __attribute__((section(".text.user"), used, noinline))
#define USER_SMOKE_RODATA    __attribute__((section(".rodata.user"), used))

/* Fixed banners — must live in .rodata.user so adrp+add inside the
 * user-mode code resolves to a user VA at runtime. */
static const char user_smoke_banner[] USER_SMOKE_RODATA =
    "[USERTEST] hello\n";

static const char user_mmap_banner_ok[] USER_SMOKE_RODATA =
    "[MMAPTEST] mmap+write+read+munmap ok\n";

static const char user_mmap_banner_fail[] USER_SMOKE_RODATA =
    "[MMAPTEST] FAIL\n";

/* Length captured at compile time so the user code doesn't pull in a
 * libc strlen — there is no libc at EL0. */
#define USER_SMOKE_BANNER_LEN ((uint32_t)(sizeof(user_smoke_banner) - 1))
#define USER_MMAP_OK_LEN      ((uint32_t)(sizeof(user_mmap_banner_ok) - 1))
#define USER_MMAP_FAIL_LEN    ((uint32_t)(sizeof(user_mmap_banner_fail) - 1))

/*
 * EL0 entry point for the basic smoke test (#697 PR-4). Called via
 * ERET from user_task_enter (kernel/arch/arm64/user_entry.S) with
 * SP_EL0 set to the per-task user stack and TTBR0_EL1 pointing at
 * the per-task L1. The function takes a void* for compatibility with
 * task_entry_t; the smoke does not use the argument.
 */
void user_smoke_main(void *arg) USER_SMOKE_SECTION;
void user_smoke_main(void *arg)
{
    (void)arg;
    sys_log(user_smoke_banner, USER_SMOKE_BANNER_LEN);
    sys_exit(0);
}

/*
 * EL0 entry point for the mmap smoke (mmap follow-up). Allocates a
 * single page via sys_mmap, writes a sentinel, reads it back, then
 * frees it via sys_munmap. Logs success/failure and exits.
 */
void user_mmap_smoke_main(void *arg) USER_SMOKE_SECTION;
void user_mmap_smoke_main(void *arg)
{
    (void)arg;

    void *p = sys_mmap((void *)0, 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS);
    if (p == (void *)-1) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }

    /* Write/read sentinel through the mapped page. The kernel
     * zero-fills mmap pages, so we expect 0 before the write. */
    volatile uint32_t *cell = (volatile uint32_t *)p;
    if (cell[0] != 0) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }
    cell[0] = 0xC0FFEEU;
    if (cell[0] != 0xC0FFEEU) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }

    if (sys_munmap(p, 4096) != 0) {
        sys_log(user_mmap_banner_fail, USER_MMAP_FAIL_LEN);
        sys_exit(1);
    }

    sys_log(user_mmap_banner_ok, USER_MMAP_OK_LEN);
    sys_exit(0);
}

/*
 * EL0 entry point for the SYS_INFER test (#1439,
 * kernel/tests/test_s5_l6.c). Issues one SYS_INFER for a model index
 * that is never loaded, with buffers on the user stack. The kernel takes
 * the inference engine lock before it looks the model up, so the call
 * contends with a task holding that lock, then returns an error; the
 * task then exits. The test only checks that the task finishes.
 */
void user_infer_smoke_main(void *arg) USER_SMOKE_SECTION;
void user_infer_smoke_main(void *arg)
{
    (void)arg;
    uint32_t in[4] = { 0u, 0u, 0u, 0u };   /* 0.0f bit patterns (no FP regs here) */
    uint32_t out[4];
    (void)sys_infer(0xFFFFu, in, 4u, out, 4u);
    sys_exit(0);
}

#if defined(ENABLE_BOOT_TESTS)
/*
 * EL0 programs for the syscall stub tests (#1554,
 * kernel/tests/test_syscall.c). Built into boot-test kernels only. Each
 * calls the stubs of user_syscall.h the way an ordinary program would,
 * and reports what it saw as a one-character message on USER_ABI_TOPIC,
 * which the test receives. The bodies must make no function calls (no
 * memset, no memcpy): .text is not mapped at EL0.
 */
static const char user_abi_topic[] USER_SMOKE_RODATA = USER_ABI_TOPIC;

SLMOS_USER_SYSCALL_INLINE void user_abi_report(char result)
{
    volatile char msg[2];
    msg[0] = result;
    msg[1] = '\0';
    (void)sys_send(user_abi_topic, (const char *)msg, 2u);
}

/*
 * Print a buffer, then free it. sys_log() and sys_munmap() take the same
 * pointer in x0, and SYS_LOG's return value overwrites x0 in between.
 * Reports '1' if the munmap succeeded, '0' if it failed, 'm' if the mmap
 * did.
 */
void user_abi_log_then_munmap_main(void *arg) USER_SMOKE_SECTION;
void user_abi_log_then_munmap_main(void *arg)
{
    (void)arg;
    char *p = sys_mmap((void *)0, 4096, PROT_READ | PROT_WRITE, MAP_ANONYMOUS);
    if (p == (char *)-1) {
        user_abi_report('m');
        sys_exit(1);
    }
    p[0] = '.';
    p[1] = '\n';
    sys_log(p, 2u);
    int rc = sys_munmap(p, 4096);
    user_abi_report(rc == 0 ? '1' : '0');
    sys_exit(0);
}

/*
 * Sleep USER_ABI_SLEEPS times for `arg` milliseconds, then report 's'. The
 * argument of each sys_sleep() is the same value in x0, and SYS_SLEEP's
 * return value (0) overwrites x0 after the first.
 */
void user_abi_sleep_loop_main(void *arg) USER_SMOKE_SECTION;
void user_abi_sleep_loop_main(void *arg)
{
    uint32_t ms = (uint32_t)(uintptr_t)arg;
    for (int i = 0; i < USER_ABI_SLEEPS; i++) {
        sys_sleep(ms);
    }
    user_abi_report('s');
    sys_exit(0);
}

/*
 * Do one thing EL0 may not do; `arg` is an enum user_abi_fault. The kernel
 * must end the program there. Reports 's' if it got past it (#1693).
 */
void user_abi_fault_main(void *arg) USER_SMOKE_SECTION;
void user_abi_fault_main(void *arg)
{
    switch ((uint32_t)(uintptr_t)arg) {
    case USER_ABI_FAULT_NULL_WRITE:
        __asm__ volatile("str wzr, [%0]" :: "r"((uint64_t)0) : "memory");
        break;
    case USER_ABI_FAULT_RUN_STACK: {
        volatile uint32_t code[1];
        code[0] = 0xD65F03C0u;   /* ret */
        __asm__ volatile("blr %0" :: "r"(code) : "x30", "memory");
        break;
    }
    default:
        __asm__ volatile("udf #0");
        break;
    }
    user_abi_report('s');
    sys_exit(0);
}

/* A system call with any number and pointers, for the bad-pointer program. */
SLMOS_USER_SYSCALL_INLINE int64_t user_abi_raw(uint64_t nr, uint64_t a0, uint64_t a1,
                                               uint64_t a2, uint64_t a3, uint64_t a4)
{
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x8) : "memory");
    return (int64_t)x0;
}

/*
 * Every system call that takes a pointer, called from EL0 with a pointer the
 * kernel must refuse (#1673, kernel/tests/test_uaccess.c). `arg` is a kernel
 * address. Reports one character per call, in the order of
 * USER_ABI_BADPTR_WANT: '-' for a negative result, '0' for 0, '+' for
 * anything else. The program reaching its report at all shows that neither
 * it nor the kernel was stopped.
 */
void user_abi_badptr_main(void *arg) USER_SMOKE_SECTION;
void user_abi_badptr_main(void *arg)
{
    const uint64_t kernel = (uint64_t)(uintptr_t)arg;
    const uint64_t unmapped = USER_ABI_UNMAPPED_VA;
    const uint64_t topic = (uint64_t)(uintptr_t)user_abi_topic;     /* read-only */
    volatile char ok[8];
    volatile char out[USER_ABI_REPORT_LEN];
    for (int i = 0; i < 8; i++) {
        ok[i] = (i == 7) ? '\0' : (i == 6) ? '\n' : 'a';
    }
    const uint64_t good = (uint64_t)(uintptr_t)ok;
    /* The last bytes of the stack page: the page after it is not mapped. */
    const uint64_t straddle = USER_ABI_STACK_END - 2u;
    int n = 0;
    /* One statement per call, not a table: a table would be copied from the
     * kernel's .rodata, which EL0 cannot read. */
#define BADPTR_CALL(nr, a0, a1, a2, a3, a4) do { \
        const int64_t r_ = user_abi_raw((nr), (a0), (a1), (a2), (a3), (a4)); \
        out[n++] = (r_ < 0) ? '-' : (r_ == 0) ? '0' : '+'; \
    } while (0)
    BADPTR_CALL(SYS_LOG, 0, 4, 0, 0, 0);                    /* NULL */
    BADPTR_CALL(SYS_LOG, kernel, 4, 0, 0, 0);               /* kernel address */
    BADPTR_CALL(SYS_LOG, unmapped, 4, 0, 0, 0);             /* not mapped */
    BADPTR_CALL(SYS_LOG, straddle, 4, 0, 0, 0);             /* runs off its page */
    BADPTR_CALL(SYS_SEND, 0, good, 8, 0, 0);                /* topic NULL */
    BADPTR_CALL(SYS_SEND, topic, unmapped, 8, 0, 0);        /* data not mapped */
    BADPTR_CALL(SYS_SEND, topic, kernel, 8, 0, 0);          /* data in the kernel */
    BADPTR_CALL(SYS_RECV, topic, good, 8, 0, 0);            /* topic_out read-only */
    BADPTR_CALL(SYS_RECV, good, kernel, 8, 0, 0);           /* buffer in the kernel */
    BADPTR_CALL(SYS_INFER, 0, unmapped, 1, good, 1);        /* input not mapped */
    BADPTR_CALL(SYS_INFER, 0, good, 1, kernel, 1);          /* output in the kernel */
    BADPTR_CALL(SYS_INFER, 0, good, 1, topic, 1);           /* output read-only */
    BADPTR_CALL(SYS_TEST_DIRECT_READ, good, 0, 0, 0, 0);    /* a handler without the copy */
    BADPTR_CALL(SYS_LOG, good, 7, 0, 0, 0);                 /* valid, after all of them */
#undef BADPTR_CALL
    out[n] = '\0';
    (void)sys_send(user_abi_topic, (const char *)out, USER_ABI_BADPTR_CALLS + 1u);
    sys_exit(0);
}

/*
 * The thread pointer across a system call whose user copy faults (#1673).
 * Sets TPIDR_EL0, makes three calls that each take a fault in the kernel
 * which the kernel recovers from (a copy in from an address that is not
 * mapped, twice, and the careless test handler's plain load, which PAN
 * stops), and reads the register after each. Reports, per call, the result
 * as the bad-pointer program does and then 'k' if TPIDR_EL0 kept its value
 * or 'c' if it changed. With SLOT_TRACE=ON the kernel's synchronous vector
 * once wrote its stack pointer there on every such fault.
 */
void user_abi_tls_fault_main(void *arg) USER_SMOKE_SECTION;
void user_abi_tls_fault_main(void *arg)
{
    (void)arg;
    const uint64_t unmapped = USER_ABI_UNMAPPED_VA;
    const uint64_t topic = (uint64_t)(uintptr_t)user_abi_topic;
    volatile char ok[8];
    volatile char out[USER_ABI_REPORT_LEN];
    for (int i = 0; i < 8; i++) {
        ok[i] = (i == 7) ? '\0' : 'a';
    }
    const uint64_t good = (uint64_t)(uintptr_t)ok;
    int n = 0;
#define TLS_CALL(k, nr, a0, a1, a2) do { \
        const uint64_t tls_ = USER_ABI_TLS_VALUE + (uint64_t)(k); \
        uint64_t got_; \
        __asm__ volatile("msr tpidr_el0, %0" :: "r"(tls_)); \
        const int64_t r_ = user_abi_raw((nr), (a0), (a1), (a2), 0, 0); \
        __asm__ volatile("mrs %0, tpidr_el0" : "=r"(got_)); \
        out[n++] = (r_ < 0) ? '-' : (r_ == 0) ? '0' : '+'; \
        out[n++] = (got_ == tls_) ? 'k' : 'c'; \
    } while (0)
    TLS_CALL(1, SYS_LOG, unmapped, 4, 0);               /* copy in faults */
    TLS_CALL(2, SYS_SEND, topic, unmapped, 8);          /* copy in faults */
    TLS_CALL(3, SYS_TEST_DIRECT_READ, good, 0, 0);      /* PAN fault */
#undef TLS_CALL
    out[n] = '\0';
    (void)sys_send(user_abi_topic, (const char *)out, USER_ABI_TLS_FAULTS * 2u + 1u);
    sys_exit(0);
}

/*
 * SYS_INFER's copy out, with a model that works (#1673). `arg` is the index
 * of a model that returns its one input float unchanged (the test loads
 * it). The floats are handled as bit patterns: EL0 programs here use no FP
 * register. Reports, in the order of USER_ABI_INFER_WANT:
 *   - a good call with room for four floats: '+' if it returned 1, 'v' if
 *     the first float is the input's value, 'u' if the other three are as
 *     they were ('!' for each that is wrong);
 *   - three calls whose output is in the user window and cannot be written
 *     (not mapped, read-only, running off the end of its page into a page
 *     that is not mapped): the result as the bad-pointer program reports it;
 *   - the good call again;
 *   - a call with good buffers for a model index that is never loaded: 'm'
 *     if it returned -2, the engine's error.
 * The page for the third comes from sys_mmap(): the page after a fresh
 * one-page mapping is not mapped.
 */
void user_abi_infer_main(void *arg) USER_SMOKE_SECTION;
void user_abi_infer_main(void *arg)
{
    const uint32_t model = (uint32_t)(uintptr_t)arg;
    const uint64_t topic = (uint64_t)(uintptr_t)user_abi_topic;     /* read-only */
    volatile uint32_t in[1];
    volatile uint32_t res[4];
    volatile char out[USER_ABI_REPORT_LEN];
    int n = 0;
    in[0] = USER_ABI_INFER_VALUE;
    char *page = (char *)sys_mmap((void *)0, 4096, PROT_READ | PROT_WRITE, 0);
    const uint64_t straddle = (uint64_t)(uintptr_t)page + 4096u - 2u;

    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 4; i++) {
            res[i] = USER_ABI_INFER_FILL;
        }
        int r = sys_infer(model, (const void *)in, 1u, (void *)res, 4u);
        out[n++] = (r == 1) ? '+' : (r < 0) ? '-' : '!';
        out[n++] = (res[0] == USER_ABI_INFER_VALUE) ? 'v' : '!';
        out[n++] = (res[1] == USER_ABI_INFER_FILL && res[2] == USER_ABI_INFER_FILL &&
                    res[3] == USER_ABI_INFER_FILL) ? 'u' : '!';
        if (round == 0) {
            r = sys_infer(model, (const void *)in, 1u, (void *)USER_ABI_UNMAPPED_VA, 4u);
            out[n++] = (r < 0) ? '-' : '!';
            r = sys_infer(model, (const void *)in, 1u, (void *)topic, 4u);
            out[n++] = (r < 0) ? '-' : '!';
            r = sys_infer(model, (const void *)in, 1u, (void *)straddle, 4u);
            out[n++] = ((intptr_t)page != -1 && r < 0) ? '-' : '!';
        }
    }
    {
        const int r = sys_infer(USER_ABI_INFER_NO_MODEL, (const void *)in, 1u, (void *)res, 4u);
        out[n++] = (r == -2) ? 'm' : '!';
    }
    out[n] = '\0';
    (void)sys_send(user_abi_topic, (const char *)out, USER_ABI_INFER_REPORT);
    sys_exit(0);
}

/*
 * One sys_recv() into a buffer filled with 'X'. Reports '0' or '-' for the
 * return value, then the buffer, with '.' for a NUL.
 */
void user_abi_recv_main(void *arg) USER_SMOKE_SECTION;
void user_abi_recv_main(void *arg)
{
    (void)arg;
    volatile char topic[16];
    volatile char buf[USER_ABI_RECV_LEN];
    volatile char msg[USER_ABI_RECV_LEN + 2];
    for (int i = 0; i < USER_ABI_RECV_LEN; i++) {
        buf[i] = 'X';
    }
    int rc = sys_recv((char *)topic, (char *)buf, USER_ABI_RECV_LEN, 0u);
    msg[0] = (rc == 0) ? '0' : '-';
    for (int i = 0; i < USER_ABI_RECV_LEN; i++) {
        char c = buf[i];
        msg[i + 1] = c ? c : '.';
    }
    msg[USER_ABI_RECV_LEN + 1] = '\0';
    (void)sys_send(user_abi_topic, (const char *)msg, sizeof(msg));
    sys_exit(0);
}

/*
 * Checks that the registers EL0 owns survive a context switch (#1562).
 * `arg` is the user VA of a struct user_reg_probe. Each round lowers SP by
 * probe->depth and then either sleeps (spins == 0) or spins without a
 * syscall, so that only an interrupt can deschedule it, and then yields.
 * SP is read back each time, and TPIDR_EL0 once per round. Every probe puts
 * the right SP back itself, so the program runs on and can report however
 * wrong the register was.
 */
void user_reg_probe_main(void *arg) USER_SMOKE_SECTION;
void user_reg_probe_main(void *arg)
{
    struct user_reg_probe *p = (struct user_reg_probe *)arg;
    uint64_t depth = p->depth;
    uint64_t tls = 0x7150000000ull + depth;
    uint64_t want, got;

    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(got));
    p->tls_first = got;
    __asm__ volatile("msr tpidr_el0, %0" :: "r"(tls));

    while (!p->stop) {
        uint64_t spins = p->spins;

        if (spins) {
            p->spinning = 1;
            __asm__ volatile(
                "mov  x9, sp\n"
                "sub  sp, sp, %[depth], uxtx\n"
                "mov  %[want], sp\n"
                "1: mov  %[got], sp\n"
                "cmp  %[got], %[want]\n"
                "b.ne 2f\n"
                "subs %[n], %[n], #1\n"
                "b.ne 1b\n"
                "2: mov  sp, x9\n"
                : [want] "=&r"(want), [got] "=&r"(got), [n] "+r"(spins)
                : [depth] "r"(depth)
                : "x9", "cc", "memory");
            p->spinning = 0;
            if (got != want) {
                if (!p->spin_bad) {
                    p->spin_want = want;
                    p->spin_got = got;
                }
                p->spin_bad = p->spin_bad + 1;
            }
        }

        register uint64_t x0 __asm__("x0") = 2;     /* SYS_SLEEP: 2 ms */
        register uint64_t x8 __asm__("x8") = p->spins ? SYS_YIELD : SYS_SLEEP;
        __asm__ volatile(
            "mov  x9, sp\n"
            "sub  sp, sp, %[depth], uxtx\n"
            "mov  %[want], sp\n"
            "svc  #0\n"
            "mov  %[got], sp\n"
            "mov  sp, x9\n"
            : [want] "=&r"(want), [got] "=&r"(got), "+r"(x0)
            : [depth] "r"(depth), "r"(x8)
            : "x9", "cc", "memory");
        if (got != want) {
            if (!p->call_bad) {
                p->call_want = want;
                p->call_got = got;
            }
            p->call_bad = p->call_bad + 1;
        }

        __asm__ volatile("mrs %0, tpidr_el0" : "=r"(got));
        if (got != tls) {
            if (!p->tls_bad) {
                p->tls_want = tls;
                p->tls_got = got;
            }
            p->tls_bad = p->tls_bad + 1;
            __asm__ volatile("msr tpidr_el0, %0" :: "r"(tls));
        }
        p->rounds = p->rounds + 1;
    }
    sys_exit(0);
}
#endif /* ENABLE_BOOT_TESTS */
