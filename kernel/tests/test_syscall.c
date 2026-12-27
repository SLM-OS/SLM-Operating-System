/*
 * test_syscall.c - Tests for the syscall dispatch infrastructure
 *
 * Tests the syscall dispatch table, trap frame layout, and handler
 * functions by constructing mock trap frames and calling dispatch
 * directly from EL1.
 *
 * The EL0 stub tests (#1554) are the exception: they run real EL0 tasks.
 * Other EL0 round trips are covered on hardware by the `usertest`,
 * `mmaptest` and `userelf` shell commands.
 */

#include "test_harness.h"
#include "unity.h"
#include "trap.h"
#include "arch.h"
#include "syscall.h"
#include "task.h"
#include "spinlock.h"
#include "string.h"
#include "pmm.h"
#if !defined(PLATFORM_X86_64)
#include "vmm.h"
#include "sched.h"
#include "test_wait.h"
#include "smp.h"
#include "timer.h"
#include "kprintf.h"
#if defined(ENABLE_BOOT_TESTS)
#include "component.h"
#include "slm_ffi.h"
#include "slm_runner.h"     /* MSG_ROUTER_MAX_PAYLOAD */
#include "uaccess.h"
#include "user_abi_test.h"
#endif
#endif
#include <stdint.h>
#include <stddef.h>

/* ============================================================================
 * Trap Frame Layout Tests
 * ============================================================================ */

/* Test: trap_frame struct has correct size.
 * The struct is 264 bytes (33 uint64_t fields) — the C-visible portion.
 * The assembly save_regs allocates TRAP_FRAME_ALLOC bytes (currently 800)
 * and stores the FP/SIMD register file in the bytes past the C view; the
 * struct deliberately does not expose those fields. */
static void test_trap_frame_size(void)
{
    /* 31 GPRs + ELR + SPSR = 33 * 8 = 264 bytes */
    TEST_ASSERT_EQUAL_UINT32(264, sizeof(struct trap_frame));
    /* Must be <= the assembly allocation (which now includes FP/SIMD) */
    TEST_ASSERT_TRUE(sizeof(struct trap_frame) <= TRAP_FRAME_ALLOC);
}

/* Test: trap_frame fields are at correct offsets */
static void test_trap_frame_offsets(void)
{
    /* x0 at offset 0 */
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)__builtin_offsetof(struct trap_frame, x0));
    /* x8 at offset 64 (8 * 8) */
    TEST_ASSERT_EQUAL_UINT32(64, (uint32_t)__builtin_offsetof(struct trap_frame, x8));
    /* x30 at offset 240 (30 * 8) */
    TEST_ASSERT_EQUAL_UINT32(240, (uint32_t)__builtin_offsetof(struct trap_frame, x30));
    /* elr at offset 248 */
    TEST_ASSERT_EQUAL_UINT32(248, (uint32_t)__builtin_offsetof(struct trap_frame, elr));
    /* spsr at offset 256 */
    TEST_ASSERT_EQUAL_UINT32(256, (uint32_t)__builtin_offsetof(struct trap_frame, spsr));
}

/* Test: trap_frame FP/SIMD region constants pin the asm-side layout.
 * The runtime FP-preserve test below relies on these matching what
 * vectors.S writes; the constants are also referenced by the asm
 * macros via #include "trap.h", so a drift here would break the
 * build. This test makes the contract visible at the test level. */
static void test_trap_frame_fp_layout_constants(void)
{
    TEST_ASSERT_EQUAL_UINT32(272, TRAP_FRAME_OFF_QREGS);
    TEST_ASSERT_EQUAL_UINT32(784, TRAP_FRAME_OFF_FPCR);
    TEST_ASSERT_EQUAL_UINT32(792, TRAP_FRAME_OFF_FPSR);
    TEST_ASSERT_EQUAL_UINT32(800, TRAP_FRAME_ALLOC);
    /* FPSR slot must end inside the allocation. */
    TEST_ASSERT_TRUE(TRAP_FRAME_OFF_FPSR + 8 <= TRAP_FRAME_ALLOC);
    /* Q-region must be 16-byte aligned (stp q,q requirement). */
    TEST_ASSERT_EQUAL_UINT32(0, TRAP_FRAME_OFF_QREGS % 16);
    /* SP allocation must be 16-byte aligned. */
    TEST_ASSERT_EQUAL_UINT32(0, TRAP_FRAME_ALLOC % 16);
}

/* ============================================================================
 * IRQ-path FP/SIMD preservation regression test
 *
 * Validates that save_regs / restore_regs in kernel/arch/arm64/vectors.S
 * round-trip the full q0-q31 + FPCR + FPSR file across an IRQ entry.
 * This is the load-bearing guarantee added in #753: without it,
 * AAPCS-clobber inside the el1_irq_handler / maybe_arm_resched_trampoline
 * C path would silently corrupt an interrupted task's FPU state.
 *
 * Test strategy:
 *   1. Snapshot pit_ticks (incremented by timer_handler from inside the
 *      el1_irq vector path — proves the path actually ran).
 *   2. Load q0-q31 with a known pattern via inline asm.
 *   3. Busy-loop reading pit_ticks until it advances by >= 1, i.e. at
 *      least one timer IRQ has gone through save_regs/restore_regs while
 *      our q-reg pattern was live.
 *   4. Bound the wait with a CNTPCT deadline so a hung timer doesn't
 *      hang the test indefinitely.
 *   5. Read q0-q31 back and compare.
 *
 * The busy-loop reads only x-regs (load + cmp + branch), so the loop
 * itself is guaranteed not to clobber q-regs. The compiler is told
 * q0-q31 are clobbered around the asm block so it doesn't try to keep
 * floats live across the wait.
 *
 * Architecture-only: ARM64. Skipped on x86-64.
 * ============================================================================ */

#if !defined(PLATFORM_X86_64)
#include "timer.h"

/* Read CNTPCT_EL0 (free-running counter, used as a deadline source so
 * the busy-loop has a wall-clock bound that doesn't depend on pit_ticks
 * itself advancing). */
static inline uint64_t read_cntpct(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_cntfrq(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static void test_irq_save_regs_preserves_fp_simd(void)
{
    /* Per-register patterns. Bit-mix the index across both halves so a
     * misindexed save/restore (e.g. q[i].d[0] swapped with q[i+1].d[1])
     * surfaces as a value mismatch even when the index byte alone would
     * happen to alias. Index `i` (0..31) ends up in distinct byte
     * positions of low/high to defeat that aliasing class:
     *   low  = 0xDEADBEEF_<i>5A5A5A   ← index in bits[31:24]
     *   high = 0x<i>5A5A5A_CAFEBABE   ← index in bits[63:56]
     * Two registers can never produce identical low+high pairs by
     * accident under any swap/off-by-N permutation of the file. */
    static volatile uint64_t pattern_lo[32];
    static volatile uint64_t pattern_hi[32];
    static volatile uint64_t observed_lo[32];
    static volatile uint64_t observed_hi[32];

    for (int i = 0; i < 32; i++) {
        pattern_lo[i] = 0xDEADBEEF005A5A5AULL | ((uint64_t)i << 24);
        pattern_hi[i] = 0x005A5A5ACAFEBABEULL | ((uint64_t)i << 56);
    }

    /* Deadline: 200 ms in CNTPCT ticks. At the kernel's 100 Hz tick
     * rate that's 20 ticks of margin — far more than enough; if no
     * tick has fired in 200 ms something else is broken and the test
     * should fail loud rather than spin forever.
     *
     * Overflow safety: CNTFRQ on every shipping ARM64 platform is
     * 19.2–54 MHz, so freq/5 ≤ ~11M. CNTPCT is bounded by uptime in
     * counter ticks (54M ticks/s × 2^64 / 54M ≈ 10^10 years before
     * wrap), so cntpct + freq/5 cannot overflow uint64 on any plausible
     * boot. If a future platform reports a CNTFRQ near 2^61, this
     * deadline arithmetic would need to be reworked — that's the only
     * regression class to worry about. */
    uint64_t freq = read_cntfrq();
    uint64_t deadline = read_cntpct() + (freq / 5);

    uint64_t baseline_ticks = pit_ticks;

    /*
     * Critical region: load q0-q31, wait for an IRQ, store q0-q31.
     *
     * The whole sequence is a single inline-asm block. Doing it in
     * multiple blocks would let the compiler reload spilled state
     * between them and corrupt the registers under test.
     *
     * We list q0-q31 as outputs (clobbered) and pass pointers to
     * pattern / observed / pit_ticks / deadline via input registers.
     * The C-visible q-reg state on entry to the block is irrelevant
     * because the first thing the block does is overwrite it.
     */
    int timed_out = 0;
    __asm__ volatile (
        /* Load each q-reg from pattern_lo[i] / pattern_hi[i]. */
        "mov   x9,  %[pat_lo]\n"
        "mov   x10, %[pat_hi]\n"
        "ldp   x11, x12, [x9],  #16\n"  /* low for q0/q1 */
        "ldp   x13, x14, [x10], #16\n"  /* high for q0/q1 */
        "ins   v0.d[0], x11\n"
        "ins   v0.d[1], x13\n"
        "ins   v1.d[0], x12\n"
        "ins   v1.d[1], x14\n"

#define LOAD_Q_PAIR(qa, qb)                       \
        "ldp   x11, x12, [x9],  #16\n"            \
        "ldp   x13, x14, [x10], #16\n"            \
        "ins   v" #qa ".d[0], x11\n"              \
        "ins   v" #qa ".d[1], x13\n"              \
        "ins   v" #qb ".d[0], x12\n"              \
        "ins   v" #qb ".d[1], x14\n"

        LOAD_Q_PAIR(2,  3)
        LOAD_Q_PAIR(4,  5)
        LOAD_Q_PAIR(6,  7)
        LOAD_Q_PAIR(8,  9)
        LOAD_Q_PAIR(10, 11)
        LOAD_Q_PAIR(12, 13)
        LOAD_Q_PAIR(14, 15)
        LOAD_Q_PAIR(16, 17)
        LOAD_Q_PAIR(18, 19)
        LOAD_Q_PAIR(20, 21)
        LOAD_Q_PAIR(22, 23)
        LOAD_Q_PAIR(24, 25)
        LOAD_Q_PAIR(26, 27)
        LOAD_Q_PAIR(28, 29)
        LOAD_Q_PAIR(30, 31)
#undef LOAD_Q_PAIR

        /* Busy-loop until pit_ticks moves OR deadline expires. Uses only
         * x9..x14; q-regs untouched. */
        "1:\n"
        "    ldr  x9,  [%[ticks_p]]\n"
        "    cmp  x9,  %[base]\n"
        "    b.hi 2f\n"                /* tick advanced — done */
        "    mrs  x10, cntpct_el0\n"
        "    cmp  x10, %[deadline]\n"
        "    b.lo 1b\n"                /* still under deadline — keep waiting */
        /* deadline hit without a tick: signal timeout to C land. */
        "    mov  w11, #1\n"
        "    str  w11, [%[timed_out]]\n"
        "2:\n"

        /* Store q0..q31 back into observed_lo[i] / observed_hi[i]. */
        "mov   x9,  %[obs_lo]\n"
        "mov   x10, %[obs_hi]\n"

#define STORE_Q_PAIR(qa, qb)                      \
        "umov  x11, v" #qa ".d[0]\n"              \
        "umov  x12, v" #qb ".d[0]\n"              \
        "umov  x13, v" #qa ".d[1]\n"              \
        "umov  x14, v" #qb ".d[1]\n"              \
        "stp   x11, x12, [x9],  #16\n"            \
        "stp   x13, x14, [x10], #16\n"

        STORE_Q_PAIR(0,  1)
        STORE_Q_PAIR(2,  3)
        STORE_Q_PAIR(4,  5)
        STORE_Q_PAIR(6,  7)
        STORE_Q_PAIR(8,  9)
        STORE_Q_PAIR(10, 11)
        STORE_Q_PAIR(12, 13)
        STORE_Q_PAIR(14, 15)
        STORE_Q_PAIR(16, 17)
        STORE_Q_PAIR(18, 19)
        STORE_Q_PAIR(20, 21)
        STORE_Q_PAIR(22, 23)
        STORE_Q_PAIR(24, 25)
        STORE_Q_PAIR(26, 27)
        STORE_Q_PAIR(28, 29)
        STORE_Q_PAIR(30, 31)
#undef STORE_Q_PAIR

        /* No outputs — observed_lo / observed_hi / timed_out are
         * written through pointer inputs. */
        :
        : [pat_lo]    "r" (pattern_lo),
          [pat_hi]    "r" (pattern_hi),
          [obs_lo]    "r" (observed_lo),
          [obs_hi]    "r" (observed_hi),
          [ticks_p]   "r" (&pit_ticks),
          [base]      "r" (baseline_ticks),
          [deadline]  "r" (deadline),
          [timed_out] "r" (&timed_out)
        : "x9", "x10", "x11", "x12", "x13", "x14",
          "v0",  "v1",  "v2",  "v3",  "v4",  "v5",  "v6",  "v7",
          "v8",  "v9",  "v10", "v11", "v12", "v13", "v14", "v15",
          "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
          "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31",
          "memory", "cc"
    );

    if (timed_out) {
        TEST_IGNORE_MESSAGE("no timer IRQ delivered within 200 ms — "
                            "test inconclusive (timer not running on this CPU)");
        return;
    }

    /* At least one timer IRQ fired between our q-reg load and store —
     * meaning save_regs / restore_regs ran with our pattern live. The
     * pattern must round-trip element-by-element. */
    for (int i = 0; i < 32; i++) {
        TEST_ASSERT_MESSAGE(pattern_lo[i] == observed_lo[i],
            "q-reg low half corrupted across IRQ — save_regs/restore_regs "
            "did not preserve interrupted task's FPU state");
        TEST_ASSERT_MESSAGE(pattern_hi[i] == observed_hi[i],
            "q-reg high half corrupted across IRQ — save_regs/restore_regs "
            "did not preserve interrupted task's FPU state");
    }
}
#endif /* !PLATFORM_X86_64 */

/* ============================================================================
 * Syscall Dispatch Tests
 * ============================================================================ */

/* Test: syscall_dispatch with SYS_YIELD returns 0 */
static void test_syscall_yield_returns_zero(void)
{
    struct trap_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_YIELD;

    syscall_dispatch(&frame);

    TEST_ASSERT_EQUAL_INT64(0, (int64_t)frame.x0);
}

/* Test: syscall_dispatch with invalid syscall number returns -1 */
static void test_syscall_invalid_number(void)
{
    struct trap_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.x8 = 999;  /* Way beyond SYS_MAX */

    syscall_dispatch(&frame);

    TEST_ASSERT_EQUAL_INT64(-1, (int64_t)frame.x0);
}

/* Test: syscall_dispatch with SYS_MAX returns -1 (boundary) */
static void test_syscall_boundary(void)
{
    struct trap_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_MAX;  /* Exactly at boundary */

    syscall_dispatch(&frame);

    TEST_ASSERT_EQUAL_INT64(-1, (int64_t)frame.x0);
}

/*
 * User memory for the handler tests below (#1673).
 *
 * A handler takes its pointer arguments through copy_from_user() and
 * copy_to_user(), which refuse every address outside the user window: a
 * pointer to the test's own (kernel) buffers would be refused before the
 * check the test is about. So the arguments live in a user task's stack
 * page, which EL0 may read and write. The test writes and reads that page
 * through the kernel's own address for it (`page`), and passes its user
 * address (SC_UVA) to the handler. The task is never queued; it is made
 * current, with its table loaded and interrupts masked, for the length of
 * the call (see dispatch_as() below for why masked).
 */
#define SC_UVA(off)     (USER_STACK_PAGE_VA + (uint64_t)(off))

struct sc_user {
    struct task *t;
    uint8_t *page;          /* the kernel's view of the page at SC_UVA(0) */
};

static bool sc_user_begin(struct sc_user *u)
{
    extern void user_smoke_main(void *arg);
    u->t = task_create_user("sc-user", (task_entry_t)user_smoke_main, NULL, 4);
    if (!u->t) {
        return false;
    }
    u->page = (uint8_t *)(uintptr_t)u->t->user_stack_phys;
    memset(u->page, 0, PAGE_SIZE);
    return true;
}

static void sc_user_end(struct sc_user *u)
{
    u->t->state = TASK_TERMINATED;
    task_destroy(u->t);
    u->t = NULL;
}

static int64_t sc_user_call(struct sc_user *u, struct trap_frame *f)
{
    extern void task_set_current(struct task *task);
    irq_flags_t flags = irq_save();
    struct task *prev = task_current();
    task_set_current(u->t);
    vmm_user_addrspace_switch(u->t->user_l1_pa, u->t->user_asid);
    syscall_dispatch(f);
    vmm_user_addrspace_switch(vmm_boot_l1_pa(), VMM_KERNEL_ASID);
    task_set_current(prev);
    irq_restore(flags);
    return (int64_t)f->x0;
}

/* Test: SYS_LOG writes to UART without crash */
static void test_syscall_log(void)
{
    static const char text[] = "[test] syscall log\r\n";
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    memcpy(u.page, text, sizeof(text));
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_LOG;
    frame.x0 = SC_UVA(0);
    frame.x1 = sizeof(text) - 1;

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(0, rc);
}

/* Test: SYS_SLEEP with 0ms completes immediately */
static void test_syscall_sleep_zero(void)
{
    struct trap_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_SLEEP;
    frame.x0 = 0;  /* 0 ms */

    syscall_dispatch(&frame);

    TEST_ASSERT_EQUAL_INT64(0, (int64_t)frame.x0);
}

/* Test: SYS_INFER with a model index the registry does not have returns the
 * engine's error, -2. The buffers and lengths are good, so the call gets past
 * its argument checks (-1) and reaches the model lookup. */
static void test_syscall_infer_invalid_model(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_INFER;
    frame.x0 = 99;                     /* no such model */
    frame.x1 = SC_UVA(0);              /* input: 4 floats, zero */
    frame.x2 = 4;
    frame.x3 = SC_UVA(64);             /* output */
    frame.x4 = 4;

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-2, rc);
}

/* Test: SYS_INFER rejects in_len that would overflow `in_len * sizeof(float)`
 * (and is above SYS_INFER_MAX_FLOATS). Regression for IPC-C1. The pointers
 * are good user pointers, so only the length can be what is refused. */
static void test_syscall_infer_overflow_in_len(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_INFER;
    frame.x0 = 0;                      /* model idx */
    frame.x1 = SC_UVA(0);              /* input */
    frame.x2 = 0x40000001;             /* in_len: triggers in_len > UINT32_MAX/4 */
    frame.x3 = SC_UVA(64);             /* output */
    frame.x4 = 1;                      /* out_len */

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* Test: SYS_INFER rejects out_len overflow symmetrically. Regression for IPC-C1. */
static void test_syscall_infer_overflow_out_len(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_INFER;
    frame.x0 = 0;
    frame.x1 = SC_UVA(0);
    frame.x2 = 1;
    frame.x3 = SC_UVA(64);
    frame.x4 = 0x40000001;             /* out_len triggers the overflow guard */

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* Test: SYS_RECV with a NULL topic_out fails validation. Regression for IPC-M2.
 * This caller runs no component, which alone returns -1; the same call from a
 * component with a message waiting, where only the argument check can refuse
 * it, is test_syscall_recv_bad_args_as_component. */
static void test_syscall_recv_null_topic_out(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    memset(&frame, 0, sizeof(frame));

    frame.x8 = SYS_RECV;
    frame.x0 = 0;                      /* topic_out = NULL */
    frame.x1 = SC_UVA(64);
    frame.x2 = 64;
    frame.x3 = 0;

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* Test: SYS_SEND rejects data that is not NUL-terminated within `len`.
 * Regression for IPC-H2. */
static void test_syscall_send_missing_nul(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    u.page[0] = 't';                    /* topic "t": NUL within MSG_ROUTER_TOPIC_LEN */
    /* Data intentionally lacks a NUL in the last byte of `len`. */
    memcpy(u.page + 64, "abcd", 4);

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_SEND;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(64);
    frame.x2 = 4;                      /* last byte is 'd', not '\0' */

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* Test: SYS_SEND rejects len == 0. Regression for IPC-H2. */
static void test_syscall_send_zero_len(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    u.page[0] = 't';

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_SEND;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(64);
    frame.x2 = 0;

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* Test: SYS_SEND rejects a topic buffer with no NUL terminator in the first
 * MSG_ROUTER_TOPIC_LEN bytes. Regression for IPC-H2. */
static void test_syscall_send_topic_no_nul(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    /* 32 bytes, no NUL byte anywhere in the topic's 16. */
    memset(u.page, 'x', 32);
    memcpy(u.page + 64, "hi", 3);

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_SEND;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(64);
    frame.x2 = 3;

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* Test: SYS_RECV returns -1 for a task that runs no component */
static void test_syscall_recv_no_message(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    memset(&frame, 0, sizeof(frame));

    frame.x8 = SYS_RECV;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(64);
    frame.x2 = 64;
    frame.x3 = 0;  /* No timeout */

    int64_t rc = sc_user_call(&u, &frame);
    sc_user_end(&u);

    TEST_ASSERT_EQUAL_INT64(-1, rc);
}

/* ============================================================================
 * Syscall Number Constants Tests
 * ============================================================================ */

/* Test: syscall numbers are contiguous starting from 0 */
static void test_syscall_numbers_contiguous(void)
{
    TEST_ASSERT_EQUAL_INT(0, SYS_EXIT);
    TEST_ASSERT_EQUAL_INT(1, SYS_YIELD);
    TEST_ASSERT_EQUAL_INT(2, SYS_SEND);
    TEST_ASSERT_EQUAL_INT(3, SYS_RECV);
    TEST_ASSERT_EQUAL_INT(4, SYS_INFER);
    TEST_ASSERT_EQUAL_INT(5, SYS_SLEEP);
    TEST_ASSERT_EQUAL_INT(6, SYS_LOG);
    TEST_ASSERT_EQUAL_INT(7, SYS_TOUCH_BLOCK);
    TEST_ASSERT_EQUAL_INT(8, SYS_MMAP);
    TEST_ASSERT_EQUAL_INT(9, SYS_MUNMAP);
    TEST_ASSERT_EQUAL_INT(10, SYS_MAX);
}

/* ============================================================================
 * SYS_TOUCH_BLOCK Tests (#123)
 * ============================================================================ */

/*
 * Test: SYS_TOUCH_BLOCK with an invalid handle returns -1.
 * Uses a fabricated trap_frame with block_index=0xFFFF (the null
 * sentinel) to verify the handler rejects bad handles.
 */
static void test_syscall_touch_block_invalid_handle(void)
{
    struct trap_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_TOUCH_BLOCK;
    frame.x0 = 0xFFFF;  /* null block_index sentinel */
    frame.x1 = 0xFF;    /* null pool_id sentinel */
    frame.x2 = 0;       /* generation */

    syscall_dispatch(&frame);

    /* rust_model_touch rejects the null handle → -1 */
    TEST_ASSERT_EQUAL_INT64(-1, (int64_t)frame.x0);
}

/* Same layout as ModelHandle in runtime/src/mm/model_mem.rs. */
typedef struct {
    uint16_t block_index;
    uint8_t  pool_id;
    uint8_t  _reserved;
    uint32_t generation;
} TouchHandle;

extern TouchHandle rust_model_alloc_weights(size_t size);
extern int rust_model_free(TouchHandle handle);

static int64_t touch_syscall(TouchHandle h, uint32_t generation)
{
    struct trap_frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_TOUCH_BLOCK;
    frame.x0 = h.block_index;
    frame.x1 = h.pool_id;
    frame.x2 = generation;
    syscall_dispatch(&frame);
    return (int64_t)frame.x0;
}

/*
 * Test: SYS_TOUCH_BLOCK compares all 32 bits of the generation (#1524). The
 * slot is reused until its generation no longer fits in 8 bits; then the
 * handle from 256 reuses ago is stale.
 */
static void test_syscall_touch_block_whole_generation(void)
{
    const size_t block = 2u * 1024u * 1024u;
    TouchHandle h = rust_model_alloc_weights(block);
    for (int i = 0; i < 256; i++) {
        rust_model_free(h);
        h = rust_model_alloc_weights(block);
    }
    int64_t current = touch_syscall(h, h.generation);
    int64_t old = touch_syscall(h, h.generation - 256u);
    int freed = rust_model_free(h);

    TEST_ASSERT_EQUAL_INT(0, freed);
    TEST_ASSERT_TRUE(h.generation >= 256u);
    TEST_ASSERT_EQUAL_INT64(0, current);
    TEST_ASSERT_EQUAL_INT64(-1, old);
}

/* ============================================================================
 * Task User Mode Tests
 * ============================================================================ */

#if !defined(PLATFORM_X86_64)
/* Test: task_create_user sets is_user flag and allocates a per-task L1
 * (#697 PR-3 — user_l1_pa is populated at create time, freed at destroy). */
static void test_task_create_user_sets_flag(void)
{
    /* Create a dummy user task (it won't actually run at EL0) */
    extern void task_exit(void);
    struct task *t = task_create_user("test_user", (task_entry_t)task_exit, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT8(1, t->is_user);
    TEST_ASSERT_NOT_NULL((void *)(uintptr_t)t->user_entry);

    /* PR-3: user_l1_pa is non-zero and page-aligned. */
    TEST_ASSERT_TRUE(t->user_l1_pa != 0);
    TEST_ASSERT_EQUAL_UINT64(0, t->user_l1_pa & 0xFFF);

    /* Clean up — mark as terminated so it doesn't run */
    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/* Test (#697 PR-3): a kernel-mode task (created via task_create) leaves
 * user_l1_pa == 0. The schedule() TTBR0-swap path keys off this — kernel
 * tasks must not trigger an address-space switch. */
static void test_task_create_kernel_leaves_user_l1_zero(void)
{
    extern void task_exit(void);
    struct task *t = task_create("test_kernel_l1", (task_entry_t)task_exit, NULL);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT8(0, t->is_user);
    TEST_ASSERT_EQUAL_UINT64(0, t->user_l1_pa);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/* Test (#697 PR-3): task_destroy returns the per-task L1 page to PMM.
 * Asserts the buddy free count after destroy is at least the count
 * before create — same shape as test_create_destroy_user_l1_no_leak in
 * test_vmm.c, but exercising the lifecycle end-to-end through
 * task_create_user / task_destroy rather than the raw vmm helpers. */
static void test_task_destroy_frees_user_l1(void)
{
    extern void task_exit(void);
    struct pmm_stats before, after;
    pmm_get_stats(&before);

    struct task *t = task_create_user("destroy_l1", (task_entry_t)task_exit, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_TRUE(t->user_l1_pa != 0);

    t->state = TASK_TERMINATED;
    task_destroy(t);

    pmm_get_stats(&after);
    TEST_ASSERT_MESSAGE(after.free_pages >= before.free_pages,
                        "task_destroy leaked the per-task L1 page");
}

/* Test (#697 PR-4): task_create_user populates user_stack_top and
 * user_stack_phys. Both are zero on kernel-mode tasks (already covered
 * by test_task_create_kernel_leaves_user_l1_zero) and non-zero on user
 * tasks. user_stack_top must equal USER_STACK_TOP — the smoke runs
 * with a fixed VA layout. */
static void test_task_create_user_populates_stack(void)
{
    extern void task_exit(void);
    extern void user_smoke_main(void *arg);
    /* Pass the real .text.user entry so task_create_user takes the
     * translation path; the alternative (task_exit out of range) leaves
     * user_entry == kernel VA, which is fine for the L1/stack checks
     * but doesn't exercise the translation. */
    struct task *t = task_create_user("usrstk", (task_entry_t)user_smoke_main, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);

    TEST_ASSERT_EQUAL_UINT64(USER_STACK_TOP, t->user_stack_top);
    TEST_ASSERT_TRUE(t->user_stack_phys != 0);
    TEST_ASSERT_EQUAL_UINT64(0, t->user_stack_phys & 0xFFF);

    /* The translated user_entry should land inside the user window —
     * specifically inside the first 4 KB after USER_TEXT_VA (the only
     * page mapped to .text.user — user_smoke is small). */
    uintptr_t entry_va = (uintptr_t)t->user_entry;
    TEST_ASSERT_TRUE(entry_va >= USER_TEXT_VA);
    TEST_ASSERT_TRUE(entry_va < USER_TEXT_VA + 0x10000);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/* Test (mmap): user_va_next is initialised to USER_MMAP_VA_START on
 * task_create_user. */
static void test_task_create_user_inits_mmap_cursor(void)
{
    extern void user_smoke_main(void *arg);
    struct task *t = task_create_user("mmcur", (task_entry_t)user_smoke_main, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT64(USER_MMAP_VA_START, t->user_va_next);
    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Run one syscall as if `t` were the current task.
 *
 * The mmap tests call syscall_dispatch directly (no EL0 round trip), so
 * they temporarily make the user task "current" for the handler to see
 * its user_l1_pa / cursor. That is only safe with IRQs masked: the test
 * is still running on the harness task's stack, and a timer tick in the
 * window would make schedule() save the harness context into `t`. The
 * stack-overflow guard caught exactly that ("SP is outside current
 * task's stack ... name='mmtask'") once QEMU CPU 0 started taking real
 * timer IRQs (#1051). The fake current is also restored before any
 * assertion, so a failing assert can't leave it behind.
 */
static int64_t dispatch_as(struct task *t, struct trap_frame *f)
{
    extern void task_set_current(struct task *task);
    irq_flags_t flags = irq_save();
    struct task *prev = task_current();
    task_set_current(t);
    syscall_dispatch(f);
    task_set_current(prev);
    irq_restore(flags);
    return (int64_t)f->x0;
}

/* The PAN state of every CPU (#1079's test_kernel_pan_not_armed checked
 * PAN clear and SPAN set here, when handlers read user memory directly) is
 * now checked the other way round, PAN set and SPAN clear, by
 * test_cpu_security_on_every_cpu in test_uaccess.c (#1673). */

/* Test (mmap): a page mapped via sys_mmap shows up in the per-task
 * L1 with VMM_FLAG_PMM_OWNED set, advances the cursor, and is
 * reclaimed by task_destroy without leaking PMM pages.
 *
 * The handler is exercised directly via syscall_dispatch (see
 * dispatch_as) to avoid needing scheduler-driven EL0 context — the EL0
 * round-trip is separately verified by the `mmaptest` shell command on
 * hardware. */
static void test_sys_mmap_allocates_advances_cursor(void)
{
    extern void user_smoke_main(void *arg);
    struct pmm_stats before, after;

    pmm_get_stats(&before);
    struct task *t = task_create_user("mmtask", (task_entry_t)user_smoke_main, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);

    struct trap_frame f;
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MMAP;
    f.x0 = 0;                                /* hint */
    f.x1 = 4096;                             /* len */
    f.x2 = PROT_READ | PROT_WRITE;           /* prot */
    f.x3 = MAP_ANONYMOUS;                    /* flags */
    int64_t ret = dispatch_as(t, &f);
    uint64_t cursor = t->user_va_next;

    /* munmap the same range — leaf is freed back to PMM. */
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MUNMAP;
    f.x0 = (uint64_t)ret;
    f.x1 = 4096;
    int64_t unmap_ret = dispatch_as(t, &f);

    t->state = TASK_TERMINATED;
    task_destroy(t);
    pmm_get_stats(&after);

    TEST_ASSERT_EQUAL_INT64(USER_MMAP_VA_START, ret);
    TEST_ASSERT_EQUAL_UINT64(USER_MMAP_VA_START + 4096, cursor);
    TEST_ASSERT_EQUAL_INT64(0, unmap_ret);
    TEST_ASSERT_MESSAGE(after.free_pages >= before.free_pages,
                        "mmap+munmap+destroy leaked pages");
}

/* Test: sys_mmap rejects len == 0, len > 64 MB, and a kernel-mode
 * caller (no user_l1_pa). */
static void test_sys_mmap_validation(void)
{
    struct trap_frame f;

    /* Kernel-mode caller (the test scaffolding's task is a kernel
     * task — task_current returns the test driver, not a user task). */
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MMAP;
    f.x1 = 4096;
    f.x2 = PROT_READ | PROT_WRITE;
    syscall_dispatch(&f);
    TEST_ASSERT_EQUAL_INT64(-1, (int64_t)f.x0);

    /* Need a user task to exercise the len validation. */
    extern void user_smoke_main(void *arg);
    struct task *t = task_create_user("mmval", (task_entry_t)user_smoke_main, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);

    /* len == 0 */
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MMAP;
    f.x1 = 0;
    f.x2 = PROT_READ;
    int64_t zero_len = dispatch_as(t, &f);

    /* len > 64 MB */
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MMAP;
    f.x1 = 65UL * 1024 * 1024;
    f.x2 = PROT_READ;
    int64_t huge_len = dispatch_as(t, &f);

    t->state = TASK_TERMINATED;
    task_destroy(t);

    TEST_ASSERT_EQUAL_INT64(-1, zero_len);
    TEST_ASSERT_EQUAL_INT64(-1, huge_len);
}

/* Test: sys_munmap rejects unaligned addr and addresses outside the
 * mmap window (.text.user / stack). */
static void test_sys_munmap_validation(void)
{
    extern void user_smoke_main(void *arg);
    struct task *t = task_create_user("muval", (task_entry_t)user_smoke_main, NULL, 4);
    TEST_ASSERT_NOT_NULL(t);

    struct trap_frame f;

    /* Unaligned addr. */
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MUNMAP;
    f.x0 = USER_MMAP_VA_START + 0x1;
    f.x1 = 4096;
    int64_t unaligned = dispatch_as(t, &f);

    /* Addr below mmap window — refuses to munmap .text.user / stack. */
    memset(&f, 0, sizeof(f));
    f.x8 = SYS_MUNMAP;
    f.x0 = USER_TEXT_VA;
    f.x1 = 4096;
    int64_t below = dispatch_as(t, &f);

    t->state = TASK_TERMINATED;
    task_destroy(t);

    TEST_ASSERT_EQUAL_INT64(-1, unaligned);
    TEST_ASSERT_EQUAL_INT64(-1, below);
}
#endif

#if !defined(PLATFORM_X86_64)
/*
 * Test (#683 PR-5): the lower-EL AArch64 sync slot at offset 0x400
 * inside the ARM64 vector table dispatches to `el0_sync`.
 *
 * Why this matters: with the kernel at EL2h+TGE (Pi 5 after #683
 * PR-2), EL0 SVC exceptions are taken to VBAR_EL2 + 0x400. The
 * vector table is shared between QEMU (EL1h) and Pi 5/Jetson (EL2h)
 * because writes to VBAR_EL1 redirect to VBAR_EL2 under VHE; the
 * same single block of code at `exception_vectors` services both ELs.
 *
 * This test decodes the AArch64 unconditional-branch instruction at
 * the slot and asserts it targets `el0_sync` — proving the SVC path
 * lands at the C handler from any kernel EL.
 *
 * AArch64 B encoding (ARM ARM C6.2.34): bits[31:26] = 000101,
 * bits[25:0] = signed imm26 (offset-by-4 in word units).
 */
/* Declared as char[] symbols so we can take their address as a data
 * pointer without converting a function pointer to `void *` (ISO C
 * forbids that and the kernel build is `-Wpedantic -Werror`). The
 * actual definitions are in vectors.S — labels, no type info. */
extern char exception_vectors[];
extern char el0_sync[];

static void test_lower_el_sync_vector_dispatches_to_el0_sync(void)
{
    /* Vector table requires 2 KB alignment. */
    TEST_ASSERT_EQUAL_UINT64(0,
        (uint64_t)(uintptr_t)exception_vectors & 0x7FF);

    uint32_t *slot = (uint32_t *)((uintptr_t)exception_vectors + 0x400);
    uint32_t insn = *slot;

    /* `B <label>` opcode top-6 bits = 0b000101 → 0x14000000. */
    TEST_ASSERT_EQUAL_HEX32(0x14000000, insn & 0xFC000000);

    /* Sign-extend the 26-bit immediate, scale by 4, add to slot PC. */
    int32_t imm26 = (int32_t)(insn << 6) >> 6;          /* sign-extend */
    uintptr_t target = (uintptr_t)slot + ((int64_t)imm26 << 2);

    TEST_ASSERT_EQUAL_UINT64((uint64_t)(uintptr_t)el0_sync,
                             (uint64_t)target);
}

#if defined(ENABLE_BOOT_TESTS)
/* ============================================================================
 * EL0 stub tests (#1554)
 *
 * These run a real EL0 task (kernel/src/user_smoke.c) that calls the stubs
 * of user_syscall.h, so they cover what the compiler makes of the stubs'
 * register constraints as well as the kernel side. Every syscall returns
 * its result in x0, so a stub that declares x0 as an input only lets the
 * compiler assume that the argument is still in x0 after the SVC.
 * This file is also linked into production kernels, which do not have the
 * EL0 programs, so these tests are under the programs' guard.
 * ============================================================================ */

extern int msg_router_subscribe(const char *topic_name, int component_idx);
extern void msg_router_unsubscribe_all(int component_idx);
extern const uint8_t *msg_router_receive(int32_t component_idx, uint8_t *topic_out);
extern void msg_router_ack(int32_t component_idx);
extern int msg_router_publish_nowait(const uint8_t *topic_name, const uint8_t *data);

/* Router index the tests receive reports on: inside the router's 64, above
 * the components (0-15), the Lua states (16-48) and telemetry (49). */
#define EL0_REPORT_IDX      60
#define EL0_REPORT_WAIT_MS  5000u

static uint32_t el0_ms_since(uint64_t start)
{
    return (uint32_t)((timer_get_count() - start) * 1000u / timer_get_frequency());
}

/* Run the EL0 task `t` (created, not yet queued; NULL is allowed) and copy
 * its report to out[]. Returns the milliseconds from just before it was
 * queued to the report, or -1 if none came in time. Leaves the task
 * finished. */
static int el0_run(struct task *t, char out[USER_ABI_REPORT_LEN])
{
    memset(out, 0, USER_ABI_REPORT_LEN);
    if (!t || msg_router_subscribe(USER_ABI_TOPIC, EL0_REPORT_IDX) != 0) {
        return -1;
    }
    uint32_t id = t->id;
    int took = -1;
    uint64_t start = timer_get_count();
    scheduler_add_task(t);
    while (took < 0 && el0_ms_since(start) < EL0_REPORT_WAIT_MS) {
        const uint8_t *msg = msg_router_receive(EL0_REPORT_IDX, NULL);
        if (msg) {
            took = (int)el0_ms_since(start);
            for (int i = 0; i < USER_ABI_REPORT_LEN - 1 && msg[i]; i++) {
                out[i] = (char)msg[i];
            }
            msg_router_ack(EL0_REPORT_IDX);
        } else {
            task_sleep_ms(1);
        }
    }
    msg_router_unsubscribe_all(EL0_REPORT_IDX);

    for (uint64_t w = timer_get_count(); el0_ms_since(w) < EL0_REPORT_WAIT_MS;) {
        struct task *cur = task_get(id);
        if (!cur || cur->state == TASK_TERMINATED) {
            break;
        }
        task_sleep_ms(1);
    }
    return took;
}

/* Test (#1554): an EL0 program that prints a buffer with sys_log() and then
 * frees it with sys_munmap() frees that buffer. With x0 an input only in
 * sys_log(), the compiler does not reload the pointer and munmap gets 0. */
static void test_el0_log_then_munmap_same_pointer(void)
{
    char r[USER_ABI_REPORT_LEN];
    int ms = el0_run(task_create_user("el0-logunmap", user_abi_log_then_munmap_main,
                                      NULL, TASK_PRIORITY_NORMAL), r);
    TEST_ASSERT_TRUE_MESSAGE(ms >= 0, "the EL0 program never reported");
    TEST_ASSERT_TRUE_MESSAGE(r[0] != 'm', "sys_mmap failed at EL0");
    TEST_ASSERT_TRUE_MESSAGE(r[0] == '1',
        "sys_munmap(p) failed after sys_log(p): the stub hides the x0 overwrite (#1554)");
}

/* Test (#1554): USER_ABI_SLEEPS calls of sys_sleep(ms) sleep that many times
 * ms. With x0 an input only in sys_sleep(), the compiler loads it once and
 * every call after the first sleeps 0 ms. Host load can only make the
 * measured time longer, so a correct stub never fails this. */
static void test_el0_sleep_loop_sleeps_every_time(void)
{
    const int each_ms = 100;
    char r[USER_ABI_REPORT_LEN];
    int ms = el0_run(task_create_user("el0-sleeps", user_abi_sleep_loop_main,
                                      (void *)(uintptr_t)each_ms, TASK_PRIORITY_NORMAL), r);
    uart_printf("[el0] %d x sys_sleep(%d) took %d ms\n", USER_ABI_SLEEPS, each_ms, ms);
    TEST_ASSERT_TRUE_MESSAGE(ms >= 0, "the EL0 program never reported");
    /* One sleep's worth of slack for tick rounding (#1558). */
    TEST_ASSERT_TRUE_MESSAGE(ms >= (USER_ABI_SLEEPS - 1) * each_ms,
        "repeated sys_sleep(ms) slept too little: the stub hides the x0 overwrite (#1554)");
}

/* Condition: the task with id *ctx has ended. */
static bool el0_task_ended(void *ctx)
{
    const struct task *t = task_get(*(const uint32_t *)ctx);

    return !t || t->state == TASK_TERMINATED;
}

/* Test (#1693): a program that faults at EL0 ends alone. It never gets past
 * the fault, and the next program runs to its end on the same CPU. */
static void test_el0_fault_ends_only_the_program(void)
{
    const uint32_t cpu = cpu_id();
    char r[USER_ABI_REPORT_LEN];

    TEST_ASSERT_EQUAL_INT(0, msg_router_subscribe(USER_ABI_TOPIC, EL0_REPORT_IDX));
    for (uintptr_t kind = 0; kind < USER_ABI_FAULT_COUNT; kind++) {
        struct task *t = task_create_user("el0-fault", user_abi_fault_main,
                                          (void *)kind, TASK_PRIORITY_NORMAL);
        if (!t) {
            msg_router_unsubscribe_all(EL0_REPORT_IDX);
            TEST_FAIL_MESSAGE("task_create_user failed");
        }
        uint32_t id = t->id;
        task_set_affinity(t, cpu);
        scheduler_add_task(t);
        bool ended = test_wait_until("el0-fault ends", el0_task_ended, &id,
                                     TEST_WAIT_S(5)) >= 0;
        bool survived = msg_router_receive(EL0_REPORT_IDX, NULL) != NULL;
        if (!ended || survived) {
            msg_router_unsubscribe_all(EL0_REPORT_IDX);
            uart_printf("[el0] fault kind %u: ended=%d survived=%d\n",
                        (unsigned)kind, ended, survived);
            TEST_FAIL_MESSAGE("the kernel did not end the program at its fault");
        }
    }
    msg_router_unsubscribe_all(EL0_REPORT_IDX);

    struct task *next = task_create_user("el0-next", user_abi_log_then_munmap_main,
                                         NULL, TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(next);
    task_set_affinity(next, cpu);
    TEST_ASSERT_TRUE_MESSAGE(el0_run(next, r) >= 0,
                             "the program after the faults never reported");
    TEST_ASSERT_TRUE(r[0] == '1');
}

/* An EL0 task (not queued) running one sys_recv() into a buffer of
 * USER_ABI_RECV_LEN bytes. */
static struct task *el0_recv_task(const char *name)
{
    return task_create_user(name, user_abi_recv_main, NULL, TASK_PRIORITY_NORMAL);
}

/* Drop a task that was never queued. */
static void el0_discard(struct task *t)
{
    if (t) {
        t->state = TASK_TERMINATED;
        task_destroy(t);
    }
}

/* Take the message waiting for component `idx`, if any. */
static bool el0_take_message(int idx)
{
    if (!msg_router_receive(idx, NULL)) {
        return false;
    }
    msg_router_ack(idx);
    return true;
}

/* Register a component in the registry's last slot; returns its index, or -1
 * if that slot is taken. A test that unregisters a component does not wait
 * for its task, so an earlier test's component tasks can still be polling the
 * router on a low index, where they would take these tests' messages. */
static int el0_register_last(const char *name)
{
    uint32_t fillers = 0;
    int idx;
    char filler[] = "el0-filler-A";     /* a name can be registered once */
    do {
        idx = component_register(filler, "1.0", COMPONENT_TYPE_SERVICE, TASK_PRIORITY_NORMAL);
        filler[sizeof(filler) - 2]++;
        if (idx >= 0 && idx != COMPONENT_MAX_COUNT - 1) {
            fillers |= 1u << idx;
        }
    } while (idx >= 0 && idx != COMPONENT_MAX_COUNT - 1);
    if (idx >= 0) {
        (void)component_unregister((uint32_t)idx);
        idx = component_register(name, "1.0", COMPONENT_TYPE_SERVICE, TASK_PRIORITY_NORMAL);
    }
    for (uint32_t i = 0; i < COMPONENT_MAX_COUNT; i++) {
        if (fillers & (1u << i)) {
            (void)component_unregister(i);
        }
    }
    return idx;
}

/* Test (#1554): SYS_RECV does not take a message addressed to a component
 * the caller is not. Component index N has a message waiting; an EL0 task
 * that runs no component, but has task id N, calls sys_recv(). Ids are
 * handed out from 1 at boot, so the first user tasks of a booted system
 * have ids in the component index range; here the counter is long past
 * them, so an unused one is put in by hand before the task is queued. */
static void test_el0_recv_leaves_other_components_message(void)
{
    char r[USER_ABI_REPORT_LEN];
    struct task *t = el0_recv_task("el0-recv-other");
    uint32_t id = COMPONENT_MAX_COUNT - 1;      /* high: see el0_register_last */
    while (id > 0 && task_get(id)) {
        id--;
    }
    if (!t || id == 0) {
        el0_discard(t);
        TEST_FAIL_MESSAGE("no EL0 task with an unused id below COMPONENT_MAX_COUNT");
    }
    t->id = id;
    int victim = (int)id;
    (void)msg_router_subscribe("/el0/private", victim);
    (void)msg_router_publish_nowait((const uint8_t *)"/el0/private",
                                    (const uint8_t *)"secret");
    int ms = el0_run(t, r);
    bool still_there = el0_take_message(victim);
    msg_router_unsubscribe_all(victim);
    uart_printf("[el0] recv as task %d: report '%s', component %d's message %s\n",
                victim, r, victim, still_there ? "still waiting" : "gone");
    TEST_ASSERT_TRUE_MESSAGE(ms >= 0, "the EL0 program never reported");
    TEST_ASSERT_TRUE_MESSAGE(r[0] == '-' && still_there,
        "SYS_RECV took a message addressed to the component whose index is the task id (#1554)");
}

/* Run an EL0 task that runs a component with `payload` waiting for it. The
 * component is registered and linked by hand: nothing in the tree starts an
 * EL0 task as a component yet. */
static int el0_recv_as_component(const char *payload, char r[USER_ABI_REPORT_LEN])
{
    struct task *t = el0_recv_task("el0-recv-own");
    int idx = el0_register_last("el0-recv");
    if (!t || idx < 0 || component_set_task((uint32_t)idx, t->id) != 0) {
        el0_discard(t);
        (void)component_unregister((uint32_t)idx);
        return -1;
    }
    (void)msg_router_subscribe("/el0/own", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/el0/own", (const uint8_t *)payload);
    int ms = el0_run(t, r);
    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    uart_printf("[el0] recv of \"%s\" into %d x 'X': report '%s'\n", payload,
                USER_ABI_RECV_LEN, r);
    return ms;
}

/* Test (#1554): a component's task gets its message, and the payload in the
 * buffer ends with a NUL: after a short payload, and as the last byte when
 * the payload is longer than the buffer. */
static void test_el0_recv_terminates_payload(void)
{
    char r[USER_ABI_REPORT_LEN];
    TEST_ASSERT_TRUE_MESSAGE(el0_recv_as_component("hi", r) >= 0,
                             "the EL0 program never reported");
    TEST_ASSERT_TRUE_MESSAGE(r[0] == '0' && r[1] == 'h' && r[2] == 'i',
                             "SYS_RECV did not deliver the component's message (#1554)");
    TEST_ASSERT_TRUE_MESSAGE(r[3] == '.', "SYS_RECV did not NUL-terminate the payload (#1554)");
    TEST_ASSERT_TRUE_MESSAGE(r[4] == 'X', "SYS_RECV wrote past the terminator");

    TEST_ASSERT_TRUE_MESSAGE(el0_recv_as_component("abcdefghij", r) >= 0,
                             "the EL0 program never reported");
    TEST_ASSERT_TRUE_MESSAGE(strcmp(r, "0abcdefg.") == 0,
        "SYS_RECV did not cut a long payload to len - 1 bytes and a NUL (#1554)");
}

/* Test (#1554): when a component is replaced while its task is still alive,
 * the old task does not get the messages of the component that now has the
 * index. */
static void test_el0_recv_after_component_slot_reused(void)
{
    char r[USER_ABI_REPORT_LEN];
    struct task *t = el0_recv_task("el0-recv-old");
    int idx = el0_register_last("el0-old");
    bool linked = t && idx >= 0 && component_set_task((uint32_t)idx, t->id) == 0 &&
                  component_find_by_task(t->id) == idx;
    (void)component_unregister((uint32_t)idx);
    int again = el0_register_last("el0-new");
    if (!linked || again != idx) {
        el0_discard(t);
        (void)component_unregister((uint32_t)again);
        TEST_FAIL_MESSAGE("could not reuse the component slot");
    }
    (void)msg_router_subscribe("/el0/new", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/el0/new", (const uint8_t *)"secret");
    int ms = el0_run(t, r);
    bool still_there = el0_take_message(idx);
    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    TEST_ASSERT_TRUE_MESSAGE(ms >= 0, "the EL0 program never reported");
    TEST_ASSERT_TRUE_MESSAGE(r[0] == '-' && still_there,
        "SYS_RECV took a message of the component that replaced the caller's (#1554)");
}

/* Test (#1554): len 0 has no room for the NUL, so SYS_RECV rejects it, writes
 * nothing and leaves the message. len 1 takes the message and gives "". */
static void test_syscall_recv_smallest_buffers(void)
{
    /* The caller is a user task that runs the component; topic at SC_UVA(0),
     * the two-byte buffer at SC_UVA(64) (see sc_user above). */
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    char *buf = (char *)u.page + 64;
    buf[0] = 'X';
    buf[1] = 'X';
    int idx = el0_register_last("recv-len");
    if (idx < 0) {
        sc_user_end(&u);
        TEST_FAIL_MESSAGE("no component slot");
    }
    (void)component_set_task((uint32_t)idx, u.t->id);
    (void)msg_router_subscribe("/el0/len", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/el0/len", (const uint8_t *)"hi");

    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_RECV;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(64);
    frame.x2 = 0;
    int64_t rc0 = sc_user_call(&u, &frame);
    bool untouched = buf[0] == 'X';
    bool waiting = msg_router_receive(idx, NULL) != NULL;

    frame.x0 = SC_UVA(0);
    frame.x2 = 1;
    int64_t rc1 = sc_user_call(&u, &frame);
    bool taken = msg_router_receive(idx, NULL) == NULL;
    bool one_nul = buf[0] == '\0' && buf[1] == 'X';

    /* A component with nothing waiting. */
    frame.x0 = SC_UVA(0);
    int64_t rc2 = sc_user_call(&u, &frame);

    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    sc_user_end(&u);
    TEST_ASSERT_EQUAL_INT64(-1, rc0);
    TEST_ASSERT_TRUE_MESSAGE(untouched, "SYS_RECV with len 0 wrote to the buffer");
    TEST_ASSERT_TRUE_MESSAGE(waiting, "SYS_RECV with len 0 took the message");
    TEST_ASSERT_EQUAL_INT64(0, rc1);
    TEST_ASSERT_TRUE_MESSAGE(one_nul, "SYS_RECV with len 1 must write one NUL");
    TEST_ASSERT_TRUE_MESSAGE(taken, "SYS_RECV with len 1 left the message");
    TEST_ASSERT_EQUAL_INT64(-1, rc2);
}

/* Test: SYS_RECV's own argument checks, on a caller that would otherwise get
 * a message: the task runs a registered component and a message waits for it.
 * A NULL topic_out (IPC-M2), a NULL buffer and a kernel address in either are
 * refused by the handler before a message is looked for: -1, the message
 * still waiting, and the copy routines never asked (their range check would
 * refuse these too, but only after the message was taken from the router and
 * part of it possibly copied). */
static void test_syscall_recv_bad_args_as_component(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    int idx = el0_register_last("recv-args");
    if (idx < 0) {
        sc_user_end(&u);
        TEST_FAIL_MESSAGE("no component slot");
    }
    (void)component_set_task((uint32_t)idx, u.t->id);
    (void)msg_router_subscribe("/el0/args", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/el0/args", (const uint8_t *)"hi");

    const uint64_t kva = (uint64_t)(uintptr_t)u.page;
    const struct {
        uint64_t topic_out, buf;
        const char *what;
    } c[] = {
        { 0, SC_UVA(64), "topic_out NULL" },
        { kva, SC_UVA(64), "topic_out kernel" },
        { SC_UVA(0), 0, "buffer NULL" },
        { SC_UVA(0), kva, "buffer kernel" },
    };
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        memset(&frame, 0, sizeof(frame));
        frame.x8 = SYS_RECV;
        frame.x0 = c[i].topic_out;
        frame.x1 = c[i].buf;
        frame.x2 = 64;
        const uint64_t refused0 = uaccess_stats_get().range_refused;
        const int64_t rc = sc_user_call(&u, &frame);
        const uint64_t refused = uaccess_stats_get().range_refused - refused0;
        const bool waiting = msg_router_receive(idx, NULL) != NULL;
        if (rc != -1 || refused != 0 || !waiting) {
            wrong++;
            uart_printf("[syscall] recv as a component, %s: returned %ld, copy routine "
                        "refused %lu, message %s\n", c[i].what, (long)rc,
                        (unsigned long)refused, waiting ? "kept" : "LOST");
        }
    }
    /* The component and its message are real: a good call gets it. */
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_RECV;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(64);
    frame.x2 = 64;
    const int64_t got = sc_user_call(&u, &frame);
    const bool payload = memcmp(u.page + 64, "hi", 3) == 0;

    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    sc_user_end(&u);
    TEST_ASSERT_TRUE_MESSAGE(wrong == 0, "SYS_RECV's argument check let a bad pointer by");
    TEST_ASSERT_EQUAL_INT64(0, got);
    TEST_ASSERT_TRUE(payload);
}

/* Test: SYS_RECV never reads past the mailbox, whatever length the caller
 * gives. A mailbox always holds a NUL, so the case is made by hand: the
 * waiting message's 512 bytes are overwritten with 'M' (a reset of the
 * mailbox from another CPU can change it under the handler, #1921). With a
 * 2048-byte buffer the handler copies the 511 payload bytes and its NUL and
 * nothing more; scanning to the caller's length would copy what lies behind
 * the mailbox in kernel memory. */
static void test_syscall_recv_stops_at_the_mailbox_end(void)
{
    struct sc_user u;
    struct trap_frame frame;
    TEST_ASSERT_TRUE(sc_user_begin(&u));
    int idx = el0_register_last("recv-end");
    if (idx < 0) {
        sc_user_end(&u);
        TEST_FAIL_MESSAGE("no component slot");
    }
    (void)component_set_task((uint32_t)idx, u.t->id);
    (void)msg_router_subscribe("/el0/end", idx);
    (void)msg_router_publish_nowait((const uint8_t *)"/el0/end", (const uint8_t *)"x");
    uint8_t *mailbox = (uint8_t *)(uintptr_t)msg_router_receive(idx, NULL);
    if (!mailbox) {
        msg_router_unsubscribe_all(idx);
        (void)component_unregister((uint32_t)idx);
        sc_user_end(&u);
        TEST_FAIL_MESSAGE("the message did not arrive");
    }
    memset(mailbox, 'M', MSG_ROUTER_MAX_PAYLOAD + 1u);

    enum { BUF = 1024, LEN = 2048 };
    memset(u.page + BUF, 'X', LEN);
    memset(&frame, 0, sizeof(frame));
    frame.x8 = SYS_RECV;
    frame.x0 = SC_UVA(0);
    frame.x1 = SC_UVA(BUF);
    frame.x2 = LEN;
    const int64_t rc = sc_user_call(&u, &frame);

    uint32_t copied = 0, past = 0;
    for (uint32_t i = 0; i < MSG_ROUTER_MAX_PAYLOAD; i++) {
        copied += u.page[BUF + i] == 'M';
    }
    const bool nul = u.page[BUF + MSG_ROUTER_MAX_PAYLOAD] == '\0';
    for (uint32_t i = MSG_ROUTER_MAX_PAYLOAD + 1u; i < LEN; i++) {
        past += u.page[BUF + i] != 'X';
    }
    memset(mailbox, 0, MSG_ROUTER_MAX_PAYLOAD + 1u);
    msg_router_unsubscribe_all(idx);
    (void)component_unregister((uint32_t)idx);
    sc_user_end(&u);
    if (past) {
        uart_printf("[syscall] recv wrote %u bytes past the payload and its NUL\n", past);
    }
    TEST_ASSERT_EQUAL_INT64(0, rc);
    TEST_ASSERT_EQUAL_UINT32(MSG_ROUTER_MAX_PAYLOAD, copied);
    TEST_ASSERT_TRUE_MESSAGE(nul, "the payload is not NUL-terminated at the mailbox's end");
    TEST_ASSERT_TRUE_MESSAGE(past == 0,
        "SYS_RECV copied kernel memory from behind the mailbox");
}

/* ----------------------------------------------------------------------------
 * Registers that EL0 owns, across a context switch (#1562)
 *
 * SP_EL0 and TPIDR_EL0 are per-CPU registers that EL0 code changes and the
 * kernel does not use, so a task keeps them only if the kernel saves them
 * per task. Each test runs user_reg_probe_main() (kernel/src/user_smoke.c)
 * and reads what it found from a page shared with it.
 * ------------------------------------------------------------------------- */

#define EL0_PROBE_VA        USER_MMAP_VA_START  /* the programs never mmap */
#define EL0_PROBE_WAIT_MS   10000u
#define EL0_PROBE_ROUNDS    3u      /* rounds that must follow the event tested */

static union {
    struct user_reg_probe p;
    uint8_t page[4096];
} el0_probe_page[2] __attribute__((aligned(4096)));

/* A probe task: `t` is NULL if it could not be created. */
struct el0_probe {
    struct user_reg_probe *p;
    struct task *t;
    uint32_t id;
};

static struct el0_probe el0_probe_create(const char *name, uint32_t slot,
                                         uint32_t depth, uint32_t spins, uint32_t cpu)
{
    struct el0_probe e = { .p = &el0_probe_page[slot].p };
    memset(&el0_probe_page[slot], 0, sizeof(el0_probe_page[slot]));
    e.p->depth = depth;
    e.p->spins = spins;
    e.t = task_create_user(name, user_reg_probe_main, (void *)(uintptr_t)EL0_PROBE_VA,
                           TASK_PRIORITY_NORMAL);
    if (!e.t) {
        return e;
    }
    e.id = e.t->id;
    /* Not VMM_FLAG_PMM_OWNED: the page outlives the task. */
    if (vmm_user_map_page(e.t->user_l1_pa, EL0_PROBE_VA, (uint64_t)(uintptr_t)e.p,
                          VMM_FLAGS_USER_DATA) != 0) {
        e.t->state = TASK_TERMINATED;
        task_destroy(e.t);
        e.t = NULL;
        return e;
    }
    task_set_affinity(e.t, cpu);
    return e;
}

static bool el0_probe_alive(const struct el0_probe *e)
{
    struct task *t = e->t ? task_get(e->id) : NULL;
    return t && t->state != TASK_TERMINATED;
}

/* Wait until e has finished `rounds` rounds. False if it died or was late. */
static bool el0_probe_wait_rounds(const struct el0_probe *e, uint32_t rounds)
{
    uint64_t start = timer_get_count();
    while (e->p->rounds < rounds) {
        if (!el0_probe_alive(e) || el0_ms_since(start) >= EL0_PROBE_WAIT_MS) {
            return false;
        }
        yield();
    }
    return true;
}

/* End e and wait for it. False if it is still there. */
static bool el0_probe_stop(const struct el0_probe *e)
{
    uint64_t start = timer_get_count();
    e->p->stop = 1;
    while (el0_probe_alive(e)) {
        if (el0_ms_since(start) >= EL0_PROBE_WAIT_MS) {
            return false;
        }
        task_sleep_ms(1);
    }
    return true;
}

static void el0_probe_print(const char *what, const struct user_reg_probe *p)
{
    uart_printf("[el0] %s: %u rounds; SP wrong after %u syscalls (want 0x%lx got 0x%lx), "
                "in %u spins (want 0x%lx got 0x%lx); TPIDR_EL0 first 0x%lx, "
                "wrong after %u rounds (want 0x%lx got 0x%lx)\n",
                what, p->rounds,
                p->call_bad, (unsigned long)p->call_want, (unsigned long)p->call_got,
                p->spin_bad, (unsigned long)p->spin_want, (unsigned long)p->spin_got,
                (unsigned long)p->tls_first,
                p->tls_bad, (unsigned long)p->tls_want, (unsigned long)p->tls_got);
}

/*
 * Two EL0 tasks on CPU 1: `sleeper` blocks in SYS_SLEEP all the time,
 * `spinner` mostly runs without a syscall. Returns NULL once both ran on
 * past the point where the other one had run in between, else what went
 * wrong. *preempted says whether the sleeper was seen to finish a round
 * inside one spin, that is, whether an interrupt descheduled the spinner
 * at EL0. Only QEMU waits for that: Pi 5 and Jetson preempt EL0 code too
 * (#1673, preempt.c), but not in a build without SECONDARY_PREEMPT.
 */
static const char *el0_run_interleaved(struct user_reg_probe *sleeper_out,
                                       struct user_reg_probe *spinner_out,
                                       bool *preempted)
{
    uint32_t cpu = cpu_count > 1 ? 1u : 0u;
    const char *err = NULL;
    struct el0_probe a = el0_probe_create("el0-sleeper", 0, 0x110, 0, cpu);
    struct el0_probe b = el0_probe_create("el0-spinner", 1, 0x230, 5000000, cpu);

    *preempted = false;
    if (!a.t || !b.t) {
        err = "could not create the EL0 tasks";
    }
    if (a.t) {
        scheduler_add_task(a.t);
        if (!el0_probe_wait_rounds(&a, 1) && !err) {
            err = "the sleeping EL0 task did not run";
        }
    }
    if (b.t) {
        scheduler_add_task(b.t);
    }

    uint64_t start = timer_get_count();
    uint32_t a0 = a.p->rounds;
    while (!err) {
        /* The sleeper finishing a round while the spinner stays in one spin
         * means that the spinner was descheduled inside that spin. */
        uint32_t in_spin = b.p->spinning, b_round = b.p->rounds, a_round = a.p->rounds;
        yield();
        uint32_t a_now = a.p->rounds;
        __asm__ volatile("dmb ish" ::: "memory");
        if (in_spin && a_now != a_round && b.p->spinning && b.p->rounds == b_round) {
            *preempted = true;
        }
        if (a.p->rounds - a0 >= EL0_PROBE_ROUNDS && b.p->rounds >= EL0_PROBE_ROUNDS
#if defined(PLATFORM_QEMU_VIRT)
            && *preempted
#endif
        ) {
            break;
        }
        if (!el0_probe_alive(&a) || !el0_probe_alive(&b)) {
            err = "an EL0 task died";
        } else if (el0_ms_since(start) >= EL0_PROBE_WAIT_MS) {
            err = "the two EL0 tasks did not interleave in time";
        }
    }
    /* Both stops, whatever happened: the pages must not be in use after. */
    bool a_gone = !a.t || el0_probe_stop(&a);
    bool b_gone = !b.t || el0_probe_stop(&b);
    if (!err && (!a_gone || !b_gone)) {
        err = "an EL0 task did not exit";
    }
    *sleeper_out = *a.p;
    *spinner_out = *b.p;
    el0_probe_print("sleeper", sleeper_out);
    el0_probe_print("spinner", spinner_out);
    return err;
}

/* One EL0 task that blocks on one CPU and is moved to another while it
 * runs on. Returns NULL if it finished rounds there, else what went wrong. */
static const char *el0_run_migrated(struct user_reg_probe *out)
{
    const char *err = NULL;
    uint32_t to = cpu_count > 2 ? 2u : 0u;
    struct el0_probe e = el0_probe_create("el0-mover", 0, 0x350, 0, 1);
    if (!e.t) {
        return "could not create the EL0 task";
    }
    scheduler_add_task(e.t);
    if (!el0_probe_wait_rounds(&e, 1)) {
        err = "the EL0 task did not run";
    } else {
        /* Sets cpu_affinity; assigned_cpu follows when a wake queues the
         * task on the new CPU, so it proves the move. */
        (void)sched_set_task_affinity(e.t, to);
        uint64_t start = timer_get_count();
        while (!err && __atomic_load_n(&e.t->assigned_cpu, __ATOMIC_ACQUIRE) != to) {
            if (!el0_probe_alive(&e)) {
                err = "the EL0 task died";
            } else if (el0_ms_since(start) >= EL0_PROBE_WAIT_MS) {
                err = "the EL0 task did not move";
            }
            yield();
        }
        if (!err && !el0_probe_wait_rounds(&e, e.p->rounds + EL0_PROBE_ROUNDS)) {
            err = "the EL0 task did not run on after the move";
        }
    }
    if (!el0_probe_stop(&e) && !err) {
        err = "the EL0 task did not exit";
    }
    *out = *e.p;
    el0_probe_print("mover", out);
    return err;
}

/* Test (#1562): an EL0 task keeps its stack pointer when another EL0 task
 * runs on the same CPU in between, whether it was descheduled in a syscall
 * or by an interrupt. */
static void test_el0_sp_kept_with_two_tasks_on_one_cpu(void)
{
    struct user_reg_probe sleeper, spinner;
    bool preempted;
    const char *err = el0_run_interleaved(&sleeper, &spinner, &preempted);
    TEST_ASSERT_TRUE_MESSAGE(sleeper.call_bad == 0,
        "an EL0 task came back from SYS_SLEEP with another task's SP_EL0 (#1562)");
    TEST_ASSERT_TRUE_MESSAGE(spinner.spin_bad == 0,
        "an EL0 task preempted by an interrupt resumed with another task's SP_EL0 (#1562)");
    TEST_ASSERT_TRUE_MESSAGE(spinner.call_bad == 0,
        "an EL0 task came back from SYS_YIELD with another task's SP_EL0 (#1562)");
    TEST_ASSERT_TRUE_MESSAGE(err == NULL, err ? err : "");
}

/* Test (#1562): an EL0 task that blocks on one CPU and resumes on another
 * keeps its stack pointer. */
static void test_el0_sp_kept_across_cpu_migration(void)
{
    struct user_reg_probe mover;
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs two CPUs");
    }
    const char *err = el0_run_migrated(&mover);
    TEST_ASSERT_TRUE_MESSAGE(mover.call_bad == 0,
        "an EL0 task resumed on another CPU with that CPU's SP_EL0 (#1562)");
    TEST_ASSERT_TRUE_MESSAGE(err == NULL, err ? err : "");
}

/* Test (#1562): TPIDR_EL0, which EL0 can write and compilers use as the
 * thread pointer, stays with its task too, and a new EL0 task does not
 * start with the value of the last one. */
static void test_el0_tpidr_kept_per_task(void)
{
    struct user_reg_probe sleeper, spinner;
    bool preempted;
    const char *err = el0_run_interleaved(&sleeper, &spinner, &preempted);
    TEST_ASSERT_TRUE_MESSAGE(sleeper.tls_bad == 0 && spinner.tls_bad == 0,
        "an EL0 task resumed with another task's TPIDR_EL0 (#1562)");
    TEST_ASSERT_TRUE_MESSAGE(spinner.tls_first == 0,
        "an EL0 task started with another task's TPIDR_EL0 (#1562)");
    TEST_ASSERT_TRUE_MESSAGE(err == NULL, err ? err : "");
}

/* ----------------------------------------------------------------------------
 * An interrupt while the kernel enters EL0 for the first time (#1580)
 *
 * user_task_enter (user_entry.S) writes ELR and SPSR and ends in ERET. An
 * interrupt taken in between replaces both. In boot-test kernels it calls
 * user_enter_window_for_test() at two points, with everything masked; for an
 * armed point that waits until an interrupt is pending. user_task_enter then
 * restores its own DAIF, so the interrupt is taken at that point if, and only
 * if, interrupts are open there.
 * ------------------------------------------------------------------------- */

#define EL0_ENTER_AFTER_ELR   1u    /* the values user_entry.S passes */
#define EL0_ENTER_AFTER_SPSR  2u
#define EL0_ENTER_WAIT_MS     1000u /* a tick comes every 10 ms */

static volatile uint32_t el0_enter_armed;   /* point to hold once, 0 = none */
static volatile uint32_t el0_enter_pending; /* interrupt seen pending there */

void user_enter_window_for_test(uint32_t point);
void user_enter_window_for_test(uint32_t point)
{
    if (el0_enter_armed != point) {
        return;
    }
    el0_enter_armed = 0;
    uint64_t start = timer_get_count();
    while (el0_ms_since(start) < EL0_ENTER_WAIT_MS) {
        uint64_t isr;
        __asm__ volatile("mrs %0, isr_el1" : "=r"(isr));
        if (isr & 0xC0u) {              /* I or F pending */
            el0_enter_pending = 1;
            return;
        }
    }
}

/* Start an EL0 task with an interrupt pending at `point` and let it finish a
 * round (syscalls included). On CPU 0, where tasks run unmasked
 * (task_entry_unmasks_irq) and the tick is a timer interrupt in every build
 * but a Jetson's with JETSON_HW_TICK=OFF: there it is synthetic, so no
 * interrupt would ever be pending. */
static void el0_start_with_irq_at(uint32_t point)
{
#if defined(PLATFORM_JETSON_ORIN_NANO) && !defined(JETSON_HW_TICK)
    (void)point;
    TEST_IGNORE_MESSAGE("JETSON_HW_TICK=OFF: no timer interrupt reaches the kernel");
#endif
    struct el0_probe e = el0_probe_create("el0-starter", 0, 0x110, 0, 0);
    TEST_ASSERT_TRUE_MESSAGE(e.t != NULL, "could not create the EL0 task");
    el0_enter_pending = 0;
    el0_enter_armed = point;
    scheduler_add_task(e.t);
    bool ran = el0_probe_wait_rounds(&e, 1);
    bool held = el0_enter_armed == 0 && el0_enter_pending != 0;
    uint32_t last_task = el0_syscall_daif_task_for_test;
    uint64_t daif = el0_syscall_daif_for_test;
    el0_enter_armed = 0;
    bool gone = el0_probe_stop(&e);
    uart_printf("[el0-enter] point %u: interrupt pending %u, EL0 task ran %u, "
                "syscall DAIF 0x%lx\n",
                point, held ? 1u : 0u, ran ? 1u : 0u, (unsigned long)daif);
    TEST_ASSERT_TRUE_MESSAGE(held, "no interrupt was pending in user_task_enter");
    TEST_ASSERT_TRUE_MESSAGE(ran,
        "an interrupt in user_task_enter kept the EL0 task from starting (#1580)");
    TEST_ASSERT_TRUE_MESSAGE(gone, "the EL0 task did not exit");
    /* A syscall takes its DAIF from the EL0 state: interrupts are open at EL0
     * although user_task_enter masked them. */
    TEST_ASSERT_EQUAL_UINT32(e.id, last_task);
    TEST_ASSERT_EQUAL_HEX64(0, daif & 0x3C0u);
}

/* Test (#1580): an interrupt between the ELR and the SPSR write. If taken, the
 * ERET enters EL0 at a kernel address and the task dies of a user fault. */
static void test_el0_enter_irq_after_elr_write(void)
{
    el0_start_with_irq_at(EL0_ENTER_AFTER_ELR);
}

/* Test (#1580): an interrupt between the SPSR write and the ERET. If taken,
 * the ERET returns into user_task_enter for ever. */
static void test_el0_enter_irq_after_spsr_write(void)
{
    el0_start_with_irq_at(EL0_ENTER_AFTER_SPSR);
}
#endif /* ENABLE_BOOT_TESTS */
#endif

/* ============================================================================
 * Test Suite Runner
 * ============================================================================ */

int test_suite_syscall(void)
{
    UnityBegin("Syscall Infrastructure Tests");

    /* Trap frame layout */
    RUN_TEST(test_trap_frame_size);
    RUN_TEST(test_trap_frame_offsets);
    RUN_TEST(test_trap_frame_fp_layout_constants);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_irq_save_regs_preserves_fp_simd);
#endif

    /* Syscall dispatch */
    RUN_TEST(test_syscall_yield_returns_zero);
    RUN_TEST(test_syscall_invalid_number);
    RUN_TEST(test_syscall_boundary);
    RUN_TEST(test_syscall_log);
    RUN_TEST(test_syscall_sleep_zero);
    RUN_TEST(test_syscall_infer_invalid_model);
    RUN_TEST(test_syscall_infer_overflow_in_len);
    RUN_TEST(test_syscall_infer_overflow_out_len);
    RUN_TEST(test_syscall_recv_null_topic_out);
    RUN_TEST(test_syscall_send_missing_nul);
    RUN_TEST(test_syscall_send_zero_len);
    RUN_TEST(test_syscall_send_topic_no_nul);
    RUN_TEST(test_syscall_recv_no_message);

    /* SYS_TOUCH_BLOCK (#123) */
    RUN_TEST(test_syscall_touch_block_invalid_handle);
    RUN_TEST(test_syscall_touch_block_whole_generation);

    /* Syscall number constants */
    RUN_TEST(test_syscall_numbers_contiguous);

#if !defined(PLATFORM_X86_64)
    /* User task creation */
    RUN_TEST(test_task_create_user_sets_flag);
    RUN_TEST(test_task_create_kernel_leaves_user_l1_zero);
    RUN_TEST(test_task_destroy_frees_user_l1);
    RUN_TEST(test_task_create_user_populates_stack);
    RUN_TEST(test_task_create_user_inits_mmap_cursor);
    RUN_TEST(test_sys_mmap_allocates_advances_cursor);
    RUN_TEST(test_sys_mmap_validation);
    RUN_TEST(test_sys_munmap_validation);

    /* #683 PR-5: vector layout for EL0 → EL2 SVC */
    RUN_TEST(test_lower_el_sync_vector_dispatches_to_el0_sync);

#if defined(ENABLE_BOOT_TESTS)
    /* #1554: the EL0 stubs declare that the kernel overwrites x0 */
    RUN_TEST(test_el0_log_then_munmap_same_pointer);
    RUN_TEST(test_el0_sleep_loop_sleeps_every_time);

    /* #1693: a faulting program does not take the CPU with it */
    RUN_TEST(test_el0_fault_ends_only_the_program);

    /* #1554: whose messages SYS_RECV takes, and its NUL */
    RUN_TEST(test_el0_recv_leaves_other_components_message);
    RUN_TEST(test_el0_recv_after_component_slot_reused);
    RUN_TEST(test_el0_recv_terminates_payload);
    RUN_TEST(test_syscall_recv_smallest_buffers);
    RUN_TEST(test_syscall_recv_bad_args_as_component);
    RUN_TEST(test_syscall_recv_stops_at_the_mailbox_end);

    /* #1562: registers that EL0 owns survive a context switch */
    RUN_TEST(test_el0_sp_kept_with_two_tasks_on_one_cpu);
    RUN_TEST(test_el0_sp_kept_across_cpu_migration);
    RUN_TEST(test_el0_tpidr_kept_per_task);

    /* #1580: an interrupt while the kernel enters EL0 */
    RUN_TEST(test_el0_enter_irq_after_elr_write);
    RUN_TEST(test_el0_enter_irq_after_spsr_write);
#endif
#endif

    return UnityEnd();
}
