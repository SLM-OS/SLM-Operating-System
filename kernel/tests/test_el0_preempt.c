/*
 * test_el0_preempt.c - the tick preempts EL0 code (#1673, ADR 0019).
 *
 * Each test runs an EL0 program that loops without a system call, so only an
 * interrupt can take the CPU from it:
 *
 *   - test_el0_loop_shares_its_cpu: a kernel task of the same priority on the
 *     same CPU gets its turns;
 *   - test_el0_loop_can_be_killed: task_kill() ends the loop within a bounded
 *     time and gives back its task slot, pages and address-space id;
 *   - test_el0_loop_killed_while_queued: the same for a loop that waits
 *     preempted in a run queue, its trap frame on its kernel stack;
 *   - test_el0_registers_kept_when_preempted: the program keeps known values
 *     in x3-x30, q0-q31, FPCR, FPSR, SP_EL0 and TPIDR_EL0 and compares them
 *     all the time, across many preemptions on one CPU and then on another.
 *     It also checks the counts preempt_el0_irq_exit() keeps in a test kernel:
 *     pending flag cleared, schedule() called with IRQs open, DAIF put back.
 *
 * Which kernels they fail on: builds with SECONDARY_PREEMPT (the Pi 5 and
 * Jetson defaults, on QEMU an opt-in that CI job qemu-test-el0-preempt runs)
 * without the call of preempt_el0_irq_exit() in el0_irq (vectors.S). On a
 * default QEMU kernel the tick calls schedule() inside the ISR, so there
 * they pass with and without that call; scripts/check-el0-preempt-hook.py
 * checks the call in the board images. They are ignored where no hardware
 * tick preempts tasks (Jetson JETSON_HW_TICK=OFF, the cooperative Pi 5
 * build) and on x86-64, which has no user mode.
 *
 * The program also ends when the test sets a word in the page they share, so
 * a kernel that does not preempt it fails the tests and does not hang.
 *
 * Preemptions are counted exactly: the program makes no system call until it
 * ends, so every time the scheduler switches it in after the first
 * (task->switches) follows an interrupt that took the CPU from it.
 */

#include "unity.h"
#include "test_harness.h"
#include "test_wait.h"
#include "../include/config.h"
#include "../include/platform.h"
#include "../include/pmm.h"
#include "../include/preempt.h"
#include "../include/preempt_point.h"
#include "../include/sched.h"
#include "../include/smp.h"
#include "../include/string.h"
#include "../include/syscall.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include "../include/vmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(ENABLE_BOOT_TESTS)

#if !defined(PLATFORM_X86_64) && \
    (defined(PLATFORM_QEMU_VIRT) || defined(SECONDARY_PREEMPT))

#define EP_WAIT         TEST_WAIT_S(10)     /* far above any wait that ends */
#define EP_TURNS        10u     /* turns each task on the CPU must get */
#define EP_PREEMPTIONS  40u     /* per task and CPU: about 1 s at 100 Hz */
#define EP_KILLS        5u
/* A killed loop leaves its CPU at the next tick (10 ms). Without preemption
 * task_kill() gives up after 2 s, so 1 s separates the two. */
#define EP_KILL_MS      1000u
#define EP_QUEUED_KILLS 10u     /* kills that must meet the loop queued */
#define EP_QUEUED_TRIES 40u     /* some may meet it just switched in */

/* The page shared by one program and its test. The assembly below uses the
 * offsets; the asserts pin them. */
#define EP_OFF_STOP     0
#define EP_OFF_BAD      4
#define EP_OFF_WHERE    8
#define EP_OFF_ROUNDS   16
#define EP_OFF_WANT     24      /* want, then got */
#define EP_OFF_SP       40
#define EP_OFF_TLS      48
#define EP_OFF_FPCR     56
#define EP_OFF_FPSR     64
#define EP_OFF_X        72
#define EP_OFF_Q        336

struct ep_page {
    volatile uint32_t stop;     /* set by the test: end the program */
    volatile uint32_t bad;      /* 1: a register did not hold its value */
    volatile uint32_t where;    /* which one, EP_AT_* */
    uint32_t pad0;
    volatile uint64_t rounds;   /* complete comparisons of all registers */
    volatile uint64_t want, got;
    uint64_t sp, tls, fpcr, fpsr;   /* the values to keep, set by the test */
    uint64_t x[32];                 /* x[3..30] are used */
    uint64_t pad1;
    uint64_t q[64];                 /* low and high half of q0-q31 */
};

_Static_assert(offsetof(struct ep_page, stop) == EP_OFF_STOP, "EP_OFF_STOP");
_Static_assert(offsetof(struct ep_page, bad) == EP_OFF_BAD, "EP_OFF_BAD");
_Static_assert(offsetof(struct ep_page, where) == EP_OFF_WHERE, "EP_OFF_WHERE");
_Static_assert(offsetof(struct ep_page, rounds) == EP_OFF_ROUNDS, "EP_OFF_ROUNDS");
_Static_assert(offsetof(struct ep_page, want) == EP_OFF_WANT, "EP_OFF_WANT");
_Static_assert(offsetof(struct ep_page, got) == EP_OFF_WANT + 8, "got follows want");
_Static_assert(offsetof(struct ep_page, sp) == EP_OFF_SP, "EP_OFF_SP");
_Static_assert(offsetof(struct ep_page, tls) == EP_OFF_TLS, "EP_OFF_TLS");
_Static_assert(offsetof(struct ep_page, fpcr) == EP_OFF_FPCR, "EP_OFF_FPCR");
_Static_assert(offsetof(struct ep_page, fpsr) == EP_OFF_FPSR, "EP_OFF_FPSR");
_Static_assert(offsetof(struct ep_page, x) == EP_OFF_X, "EP_OFF_X");
_Static_assert(offsetof(struct ep_page, q) == EP_OFF_Q, "EP_OFF_Q");
_Static_assert(EP_OFF_Q % 16 == 0, "ldr q needs a 16-byte aligned offset");

/* ep_page.where: 3-30 is that x register. */
#define EP_AT_Q_LOW     32      /* + n: low half of qn */
#define EP_AT_Q_HIGH    64      /* + n: high half of qn */
#define EP_AT_SP        96
#define EP_AT_TLS       97
#define EP_AT_FPCR      98
#define EP_AT_FPSR      99

#define EP_STR_(x)      #x
#define EP_STR(x)       EP_STR_(x)

/*
 * The EL0 program: x0 = user address of its struct ep_page, x1 and x2
 * scratch, every other register holds a value of its own. In assembly so
 * that the compiler has no say in what is in a register, and in a page of its
 * own, which the test maps into the task's address space. It lies in .text,
 * not in .text.user, whose pages every EL0 task gets.
 */
__asm__(
    ".pushsection .text.ep_program, \"ax\", %progbits\n"
    ".arch_extension fp\n"
    ".arch_extension simd\n"
    ".macro ep_check at\n"              /* x1 = wanted, x2 = found */
    "    cmp     x1, x2\n"
    "    b.eq    77f\n"
    "    mov     w3, #\\at\n"           /* the program ends: x3 is free */
    "    b       88f\n"
    "77:\n"
    ".endm\n"
    ".balign 4096\n"
    "ep_program_start:\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_SP) "]\n"
    "    mov     sp, x1\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_TLS) "]\n"
    "    msr     tpidr_el0, x1\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_FPCR) "]\n"
    "    msr     fpcr, x1\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_FPSR) "]\n"
    "    msr     fpsr, x1\n"
    ".irp n,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30\n"
    "    ldr     x\\n, [x0, #(" EP_STR(EP_OFF_X) " + 8 * \\n)]\n"
    ".endr\n"
    ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
    "    ldr     q\\n, [x0, #(" EP_STR(EP_OFF_Q) " + 16 * \\n)]\n"
    ".endr\n"
    "66:\n"
    "    ldr     w1, [x0, #" EP_STR(EP_OFF_STOP) "]\n"
    "    cbnz    w1, 99f\n"
    ".irp n,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30\n"
    "    ldr     x1, [x0, #(" EP_STR(EP_OFF_X) " + 8 * \\n)]\n"
    "    mov     x2, x\\n\n"
    "    ep_check \\n\n"
    ".endr\n"
    ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
    "    ldr     x1, [x0, #(" EP_STR(EP_OFF_Q) " + 16 * \\n)]\n"
    "    mov     x2, v\\n\\().d[0]\n"
    "    ep_check (" EP_STR(EP_AT_Q_LOW) "+\\n)\n"
    "    ldr     x1, [x0, #(" EP_STR(EP_OFF_Q) " + 16 * \\n + 8)]\n"
    "    mov     x2, v\\n\\().d[1]\n"
    "    ep_check (" EP_STR(EP_AT_Q_HIGH) "+\\n)\n"
    ".endr\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_SP) "]\n"
    "    mov     x2, sp\n"
    "    ep_check " EP_STR(EP_AT_SP) "\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_TLS) "]\n"
    "    mrs     x2, tpidr_el0\n"
    "    ep_check " EP_STR(EP_AT_TLS) "\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_FPCR) "]\n"
    "    mrs     x2, fpcr\n"
    "    ep_check " EP_STR(EP_AT_FPCR) "\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_FPSR) "]\n"
    "    mrs     x2, fpsr\n"
    "    ep_check " EP_STR(EP_AT_FPSR) "\n"
    "    ldr     x1, [x0, #" EP_STR(EP_OFF_ROUNDS) "]\n"
    "    add     x1, x1, #1\n"
    "    str     x1, [x0, #" EP_STR(EP_OFF_ROUNDS) "]\n"
    "    b       66b\n"
    "88:\n"
    "    str     w3, [x0, #" EP_STR(EP_OFF_WHERE) "]\n"
    "    stp     x1, x2, [x0, #" EP_STR(EP_OFF_WANT) "]\n"
    "    dmb     ish\n"
    "    mov     w1, #1\n"
    "    str     w1, [x0, #" EP_STR(EP_OFF_BAD) "]\n"
    "99:\n"
    "    mov     x0, #0\n"
    "    mov     x8, #" EP_STR(SYS_EXIT) "\n"
    "    svc     #0\n"
    "    b       99b\n"
    ".org ep_program_start + 4096\n"    /* fails if the program outgrows it */
    ".purgem ep_check\n"
    ".popsection\n");

extern const char ep_program_start[];

#define EP_CODE_VA      USER_MMAP_VA_START          /* the program never mmaps */
#define EP_PAGE_VA      (USER_MMAP_VA_START + PAGE_SIZE)

static union {
    struct ep_page p;
    uint8_t bytes[PAGE_SIZE];
} ep_pages[3] __attribute__((aligned(PAGE_SIZE)));
_Static_assert(sizeof(struct ep_page) <= PAGE_SIZE, "one page per program");

/* A program that could not be stopped still uses its page. */
static bool ep_stuck;

struct ep_prog {
    struct ep_page *p;
    struct task *t;         /* NULL: not created */
    uint32_t generation;    /* of t's slot while it is this task */
    uint64_t switches;      /* last count seen, ep_switches() */
};

/* Create program `slot` (0-2), pinned to `cpu`, not queued yet. Each slot has
 * its own register values, so one program's in another's registers show. */
static bool ep_create(struct ep_prog *e, uint32_t slot, uint32_t cpu)
{
    static const uint64_t rounding[3] = { 0xC00000u, 0x400000u, 0x800000u };

    e->p = &ep_pages[slot].p;
    e->t = NULL;
    e->switches = 0;
    if (ep_stuck) {
        return false;
    }
    memset(&ep_pages[slot], 0, sizeof(ep_pages[slot]));
    uint64_t tag = (uint64_t)(0xA1u + slot) << 56;
    for (uint32_t i = 0; i < 32; i++) {
        e->p->x[i] = tag | 0x00550000u | i;
    }
    for (uint32_t i = 0; i < 64; i++) {
        e->p->q[i] = tag | 0x00660000u | i;
    }
    e->p->sp = USER_STACK_TOP - 0x100u * (slot + 1u);
    e->p->tls = tag | 0x00770000u;
    e->p->fpcr = rounding[slot];            /* FPCR.RMode */
    e->p->fpsr = 1u << slot;                /* a cumulative exception flag */

    /* An entry outside .text.user is taken as a user address as it is. */
    struct task *t = task_create_user("el0-loop", (task_entry_t)(uintptr_t)EP_CODE_VA,
                                      (void *)(uintptr_t)EP_PAGE_VA, TASK_PRIORITY_NORMAL);
    if (!t) {
        return false;
    }
    /* Neither page is VMM_FLAG_PMM_OWNED: both outlive the task. */
    if (vmm_user_map_page(t->user_l1_pa, EP_CODE_VA,
                          (uint64_t)(uintptr_t)ep_program_start, VMM_FLAGS_USER_CODE) != 0 ||
        vmm_user_map_page(t->user_l1_pa, EP_PAGE_VA,
                          (uint64_t)(uintptr_t)e->p, VMM_FLAGS_USER_DATA) != 0) {
        t->state = TASK_TERMINATED;
        task_destroy(t);
        return false;
    }
    task_set_affinity(t, cpu);
    e->generation = t->generation;
    e->t = t;
    return true;
}

/* The slot no longer holds the program's task. */
static bool ep_gone(void *ctx)
{
    const struct ep_prog *e = ctx;
    return __atomic_load_n(&e->t->generation, __ATOMIC_ACQUIRE) != e->generation;
}

static bool ep_alive(struct ep_prog *e)
{
    return !ep_gone(e) &&
           __atomic_load_n(&e->t->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED;
}

/* How often the program's task was switched in. Once the task is reclaimed its
 * slot counts for another task, so this stays at the last count seen. */
static uint64_t ep_switches(struct ep_prog *e)
{
    uint64_t n = __atomic_load_n(&e->t->switches, __ATOMIC_ACQUIRE);
    if (!ep_gone(e)) {
        e->switches = n;
    }
    return e->switches;
}

/* How often the loop was preempted and went on: its first switch-in is the
 * start, each later one follows a preemption. */
static uint64_t ep_preempted(struct ep_prog *e)
{
    uint64_t n = ep_switches(e);
    return n > 0 ? n - 1 : 0;
}

/* End the program and wait until its task is reclaimed. */
static bool ep_stop(struct ep_prog *e)
{
    if (!e->t) {
        return true;
    }
    e->p->stop = 1;
    if (test_wait_until("EL0 loop reclaimed", ep_gone, e, EP_WAIT) < 0) {
        ep_stuck = true;
        return false;
    }
    return true;
}

/* A program that has run past `rounds`, or ended (the caller checks). */
struct ep_ran {
    struct ep_prog *e;
    uint64_t rounds;
};

static bool ep_has_run(void *ctx)
{
    struct ep_ran *r = ctx;
    return r->e->p->rounds > r->rounds || !ep_alive(r->e);
}

/* Queue the program's task. If its CPU has stopped meanwhile the scheduler
 * refuses the task (#1692): it is freed then, and counts as gone. */
static bool ep_queue(struct ep_prog *e)
{
    if (scheduler_add_task(e->t) == 0) {
        return true;
    }
    scheduler_terminate_task(e->t);
    task_destroy(e->t);
    return false;
}

/* Queue the program and wait until it runs its loop. */
static bool ep_start(struct ep_prog *e)
{
    struct ep_ran r = { e, 0 };
    return ep_queue(e) &&
           test_wait_until("EL0 loop started", ep_has_run, &r, EP_WAIT) >= 0 && ep_alive(e);
}

/* ------------------------------------------------------------------------ */

static volatile uint32_t ep_peer_stop;
static volatile uint64_t ep_peer_count;

static void ep_peer_main(void *arg)
{
    (void)arg;
    while (!ep_peer_stop) {
        ep_peer_count = ep_peer_count + 1;
        slm_preempt_point();
    }
}

struct ep_turns {
    struct ep_prog *e, *peer;
    uint64_t e_from;
};

static bool ep_both_had_turns(void *ctx)
{
    struct ep_turns *w = ctx;
    uint64_t loop = ep_switches(w->e) - w->e_from;
    uint64_t peer = ep_switches(w->peer);
    return !ep_alive(w->e) || (peer >= EP_TURNS && loop >= EP_TURNS);
}

/* Test (#1673): a kernel task gets its turns on a CPU where an EL0 task of the
 * same priority loops without a system call. */
static void test_el0_loop_shares_its_cpu(void)
{
    if (!cpu_is_online(1)) {
        TEST_IGNORE_MESSAGE("needs CPU 1 running");
    }
    struct ep_prog e;
    TEST_ASSERT_TRUE_MESSAGE(ep_create(&e, 0, 1), "could not create the EL0 task");
    ep_peer_stop = 0;
    ep_peer_count = 0;
    struct task *peer = task_create_with_priority("el0-peer", ep_peer_main, NULL,
                                                  TASK_PRIORITY_NORMAL);
    bool started = false, shared = false, alive = false;
    uint64_t peer_turns = 0, loop_turns = 0, peer_count = 0;
    struct ep_prog peer_prog = { .t = peer };   /* only t, generation, switches */

    if (peer) {
        peer_prog.generation = peer->generation;
        task_set_affinity(peer, 1);
    }
    started = ep_start(&e);
    if (peer) {
        /* Queued only now: the loop has the CPU. */
        struct ep_turns w = { &e, &peer_prog, ep_switches(&e) };
        if (ep_queue(&peer_prog) && started) {
            shared = test_wait_until("both tasks had turns", ep_both_had_turns, &w,
                                     EP_WAIT) >= 0;
            alive = ep_alive(&e);
            peer_turns = ep_switches(&peer_prog);
            loop_turns = ep_switches(&e) - w.e_from;
            peer_count = ep_peer_count;
        }
    }
    ep_peer_stop = 1;
    bool loop_gone = ep_stop(&e);
    bool peer_gone = true;
    if (peer) {
        peer_gone = test_wait_until("kernel task reclaimed", ep_gone, &peer_prog, EP_WAIT) >= 0;
    }
    uart_printf("[el0-preempt] share: kernel task %lu turns (count %lu), EL0 loop %lu turns\n",
                (unsigned long)peer_turns, (unsigned long)peer_count, (unsigned long)loop_turns);

    TEST_ASSERT_NOT_NULL_MESSAGE(peer, "could not create the kernel task");
    TEST_ASSERT_TRUE_MESSAGE(started, "the EL0 loop did not run");
    TEST_ASSERT_TRUE_MESSAGE(alive,
        "the EL0 loop ended early: a register was wrong, or it faulted");
    TEST_ASSERT_TRUE_MESSAGE(shared && peer_count > 0,
        "an EL0 loop without system calls kept its CPU from a kernel task (#1673)");
    TEST_ASSERT_TRUE_MESSAGE(loop_gone && peer_gone, "a task did not end");
}

/* ------------------------------------------------------------------------ */

struct ep_usage {
    uint32_t slots;
    uint32_t asid;          /* the lowest free one, which the next task gets */
    size_t free_pages;
};

static void ep_measure(struct ep_usage *u)
{
    u->slots = 0;
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        u->slots += task_slot(i)->id != 0 ? 1u : 0u;
    }
    uint16_t asid = vmm_alloc_asid();
    vmm_free_asid(asid);
    u->asid = asid;
    u->free_pages = pmm_get_free_pages();
}

/* Other tasks may end meanwhile, so fewer slots and more pages are fine. */
static bool ep_all_back(void *ctx)
{
    const struct ep_usage *base = ctx;
    struct ep_usage now;
    ep_measure(&now);
    return now.slots <= base->slots && now.asid == base->asid &&
           now.free_pages >= base->free_pages;
}

/* Test (#1673): task_kill() of an EL0 task that loops without a system call
 * ends it at the next tick and leaks nothing. */
static void test_el0_loop_can_be_killed(void)
{
    if (!cpu_is_online(1)) {
        TEST_IGNORE_MESSAGE("needs CPU 1 running");
    }
    struct ep_usage base, after;
    const char *err = NULL;
    int rc = TASK_KILL_OK;
    uint32_t kills = 0, worst_ms = 0;

    ep_measure(&base);
    while (kills < EP_KILLS && !err) {
        struct ep_prog e;
        if (!ep_create(&e, 0, 1)) {
            err = "could not create the EL0 task";
            break;
        }
        if (!ep_start(&e)) {
            err = "the EL0 loop did not run";
        } else {
            uint64_t t0 = timer_get_count();
            rc = task_kill(e.t, e.generation);
            uint32_t ms = (uint32_t)((timer_get_count() - t0) * 1000u / timer_get_frequency());
            worst_ms = ms > worst_ms ? ms : worst_ms;
            kills++;
            if (rc != TASK_KILL_OK) {
                err = "task_kill() could not end an EL0 loop without system calls (#1673)";
            } else if (ms >= EP_KILL_MS) {
                err = "task_kill() of an EL0 loop took too long (#1673)";
            }
        }
        /* After a good kill this returns at once: the slot is reclaimed. */
        if (!ep_stop(&e) && !err) {
            err = "the EL0 loop did not end";
        }
    }
    bool back = test_wait_until("resources back", ep_all_back, &base, EP_WAIT) >= 0;
    ep_measure(&after);
    uart_printf("[el0-preempt] kill: %u kills, last rc %d, worst %u ms; slots %u -> %u, "
                "asid %u -> %u, free pages %lu -> %lu\n",
                kills, rc, worst_ms, base.slots, after.slots, base.asid, after.asid,
                (unsigned long)base.free_pages, (unsigned long)after.free_pages);
    TEST_ASSERT_TRUE_MESSAGE(err == NULL, err ? err : "");
    TEST_ASSERT_TRUE_MESSAGE(back,
        "a killed EL0 loop did not give back its slot, pages or address-space id");
}

/* ------------------------------------------------------------------------ */

/* The program waits in CPU 1's run queue. It makes no system call, so once it
 * has run its loop only an interrupt taken at EL0 can have put it there: its
 * trap frame is on its kernel stack. */
static bool ep_is_queued(void *ctx)
{
    struct ep_prog *e = ctx;
    return !ep_alive(e) ||
           (__atomic_load_n(&e->t->state, __ATOMIC_ACQUIRE) == TASK_READY &&
            __atomic_load_n(&e->t->on_cpu, __ATOMIC_ACQUIRE) == 0 &&
            sched_test_find_queued(e->t) == 1);
}

/* Test (#1673): task_kill() of an EL0 loop that was preempted and waits READY
 * in a run queue. Another loop, `keeper`, has the CPU meanwhile. task_kill()
 * also destroys the task, so its kernel stack goes with the trap frame on it.
 *
 * The victim could be switched in between the look at its state and the kill.
 * It would then run until the next tick and count comparisons, so a kill
 * counts as `queued` only if the victim made none after that look. One case
 * escapes this: a tick already pending when the victim was switched in takes
 * the CPU again before it completes a comparison. */
static void test_el0_loop_killed_while_queued(void)
{
    if (!cpu_is_online(1)) {
        TEST_IGNORE_MESSAGE("needs CPU 1 running");
    }
    struct ep_usage base, with_keeper, after;
    struct ep_prog keeper = { 0 }, victim = { 0 };
    const char *err = NULL;
    int rc = TASK_KILL_OK;
    uint32_t kills = 0, queued = 0, worst_us = 0;
    uint64_t keeper_rounds = 0;

    ep_measure(&base);
    if (!ep_create(&keeper, 1, 1)) {
        TEST_FAIL_MESSAGE("could not create the EL0 task");
    }
    if (!ep_start(&keeper)) {
        err = "the EL0 loop did not run";
    }
    ep_measure(&with_keeper);
    while (!err && queued < EP_QUEUED_KILLS && kills < EP_QUEUED_TRIES) {
        if (!ep_create(&victim, 0, 1)) {
            err = "could not create the EL0 task";
            break;
        }
        if (!ep_start(&victim)) {
            err = "the second EL0 loop did not run: the first kept the CPU (#1673)";
            break;
        }
        if (test_wait_until("EL0 loop preempted and queued", ep_is_queued, &victim,
                            EP_WAIT) < 0 || !ep_alive(&victim)) {
            err = "the EL0 loop was not preempted (#1673), or ended early";
            break;
        }
        uint64_t rounds = victim.p->rounds;
        bool was_queued = ep_is_queued(&victim);
        uint64_t t0 = timer_get_count();
        rc = task_kill(victim.t, victim.generation);
        uint32_t us = (uint32_t)test_wait_us_between(t0, timer_get_count());
        worst_us = us > worst_us ? us : worst_us;
        kills++;
        queued += (was_queued && victim.p->rounds == rounds) ? 1u : 0u;
        if (rc != TASK_KILL_OK) {
            err = "task_kill() could not end a preempted EL0 loop (#1673)";
        } else if (us >= EP_KILL_MS * 1000u) {
            err = "task_kill() of a preempted EL0 loop took too long (#1673)";
        } else if (test_wait_until("resources back", ep_all_back, &with_keeper, EP_WAIT) < 0) {
            err = "a killed EL0 loop did not give back its slot, pages or address-space id";
        }
    }
    /* The keeper went on with its registers intact through all of it. */
    keeper_rounds = keeper.p->rounds;
    struct ep_ran on = { &keeper, keeper_rounds + 1 };
    if (!err && (test_wait_until("first EL0 loop runs on", ep_has_run, &on, EP_WAIT) < 0 ||
                 !ep_alive(&keeper))) {
        err = "the other EL0 loop did not survive the kills";
    }
    /* Both flags first: without preemption only the keeper's end lets the
     * victim run. */
    keeper.p->stop = 1;
    if (victim.t) {
        victim.p->stop = 1;
    }
    bool ended = ep_stop(&keeper);
    ended = ep_stop(&victim) && ended;
    bool back = test_wait_until("resources back", ep_all_back, &base, EP_WAIT) >= 0;
    ep_measure(&after);
    uart_printf("[el0-preempt] queued kill: %u kills, %u of them READY in the run queue, "
                "last rc %d, worst %u us; slots %u -> %u, asid %u -> %u, free pages %lu -> %lu\n",
                kills, queued, rc, worst_us, base.slots, after.slots, base.asid, after.asid,
                (unsigned long)base.free_pages, (unsigned long)after.free_pages);
    TEST_ASSERT_TRUE_MESSAGE(err == NULL, err ? err : "");
    TEST_ASSERT_TRUE_MESSAGE(queued >= EP_QUEUED_KILLS,
        "too few kills met the EL0 loop in the run queue");
    TEST_ASSERT_TRUE_MESSAGE(ended, "an EL0 loop did not end");
    TEST_ASSERT_TRUE_MESSAGE(back, "the EL0 loops did not give everything back");
}

/* ------------------------------------------------------------------------ */

/* Two programs on one CPU, until each was preempted often enough. */
struct ep_pair {
    struct ep_prog *a, *b;
    uint64_t a_from, b_from;
};

static bool ep_pair_done(void *ctx)
{
    struct ep_pair *w = ctx;
    uint64_t a = ep_preempted(w->a) - w->a_from;    /* both, for the printed counts */
    uint64_t b = ep_preempted(w->b) - w->b_from;
    return !ep_alive(w->a) || !ep_alive(w->b) || (a >= EP_PREEMPTIONS && b >= EP_PREEMPTIONS);
}

/* Both run, take the CPU from each other EP_PREEMPTIONS times and then make
 * another whole comparison. Returns NULL, or what went wrong. */
static const char *ep_interleave(struct ep_prog *a, struct ep_prog *b, uint64_t *preemptions)
{
    static const char ended_early[] =
        "an EL0 loop ended early: a register was wrong, or it faulted";
    struct ep_pair w = { a, b, ep_preempted(a), ep_preempted(b) };
    bool done = test_wait_until("EL0 loops preempted each other", ep_pair_done, &w,
                                EP_WAIT) >= 0;
    *preemptions = ep_preempted(a) - w.a_from;
    if (!ep_alive(a) || !ep_alive(b)) {
        return ended_early;
    }
    if (!done) {
        return "the tick did not preempt the EL0 loops (#1673)";
    }
    /* Two increments: the first may end a comparison that was half done at the
     * last preemption, the second is a whole one after it. */
    struct ep_ran ra = { a, a->p->rounds + 1 }, rb = { b, b->p->rounds + 1 };
    if (test_wait_until("comparison after the last preemption", ep_has_run, &ra, EP_WAIT) < 0 ||
        test_wait_until("comparison after the last preemption", ep_has_run, &rb, EP_WAIT) < 0) {
        return "an EL0 loop did not run on";
    }
    return ep_alive(a) && ep_alive(b) ? NULL : ended_early;
}

struct ep_move {
    struct ep_prog *e;
    uint32_t from, to;
};

/* Only a queued task can be moved, and only when its affinity changes, so ask
 * again until a request meets the loop while it is preempted. */
static bool ep_moved(void *ctx)
{
    struct ep_move *m = ctx;
    if (!ep_alive(m->e) ||
        __atomic_load_n(&m->e->t->assigned_cpu, __ATOMIC_ACQUIRE) == m->to) {
        return true;
    }
    (void)sched_set_task_affinity(m->e->t, m->from);
    (void)sched_set_task_affinity(m->e->t, m->to);
    return false;
}

static void ep_print_bad(const char *name, const struct ep_page *p)
{
    if (p->bad) {
        uart_printf("[el0-preempt] %s: register %u (3-30 x, 32+n / 64+n low / high half of qn, "
                    "96 SP, 97 TPIDR_EL0, 98 FPCR, 99 FPSR) is 0x%lx, want 0x%lx, "
                    "after %lu rounds\n",
                    name, p->where, (unsigned long)p->got, (unsigned long)p->want,
                    (unsigned long)p->rounds);
    }
}

/* What preempt_el0_irq_exit() did wrong, or NULL. The flag and the masks there
 * do not show in what the tasks do. The three fault counts are of the whole
 * boot; `calls_before` is the count of calls when the test began. */
#if defined(SECONDARY_PREEMPT)
static uint64_t ep_exit_calls(void)
{
    return __atomic_load_n(&preempt_el0_counts.calls, __ATOMIC_RELAXED);
}

static const char *ep_exit_path_error(uint64_t calls_before)
{
    uint64_t calls = ep_exit_calls() - calls_before;
    uint64_t flag_set = __atomic_load_n(&preempt_el0_counts.flag_set, __ATOMIC_RELAXED);
    uint64_t masked = __atomic_load_n(&preempt_el0_counts.masked, __ATOMIC_RELAXED);
    uint64_t open_return = __atomic_load_n(&preempt_el0_counts.open_return, __ATOMIC_RELAXED);
    uart_printf("[el0-preempt] exit path: %lu schedule() calls, %lu with the flag still set, "
                "%lu with IRQs masked; %lu returns with IRQs open or another DAIF\n",
                (unsigned long)calls, (unsigned long)flag_set, (unsigned long)masked,
                (unsigned long)open_return);
    if (flag_set != 0) {
        return "preempt_el0_irq_exit() did not clear reschedule_pending (#1673)";
    }
    if (masked != 0) {
        return "preempt_el0_irq_exit() called schedule() with IRQs masked (#1673)";
    }
    if (open_return != 0) {
        return "preempt_el0_irq_exit() did not return with the DAIF it was called with (#1673)";
    }
    if (calls < EP_PREEMPTIONS) {
        return "the EL0 loops were not preempted through preempt_el0_irq_exit() (#1673)";
    }
    return NULL;
}
#else   /* the tick calls schedule() inside the ISR */
static uint64_t ep_exit_calls(void)
{
    return 0;
}

static const char *ep_exit_path_error(uint64_t calls_before)
{
    (void)calls_before;
    return NULL;
}
#endif

/* Test (#1673): an EL0 task finds all its registers as it left them after each
 * preemption, also when it goes on on another CPU. On both CPUs it shares the
 * CPU with another such task, which holds other values. */
static void test_el0_registers_kept_when_preempted(void)
{
    if (!cpu_is_online(1) || !cpu_is_online(2)) {
        TEST_IGNORE_MESSAGE("needs CPUs 1 and 2 running");
    }
    struct ep_prog mover = { 0 }, first = { 0 }, second = { 0 };
    uint64_t before = 0, after = 0;
    uint64_t exit_calls = ep_exit_calls();
    const char *err = NULL;

    if (!ep_create(&mover, 0, 1) || !ep_create(&first, 1, 1) || !ep_create(&second, 2, 2)) {
        err = "could not create the EL0 tasks";
    } else {
        /* `first` shares CPU 1 with `mover`: it starts only if that is
         * preempted, which ep_interleave() checks. */
        bool all_queued = ep_queue(&mover);
        all_queued = ep_queue(&first) && all_queued;
        all_queued = ep_queue(&second) && all_queued;
        err = all_queued ? ep_interleave(&mover, &first, &before)
                         : "a CPU of the test stopped";
    }
    if (!err) {
        struct ep_move m = { &mover, 1, 2 };
        if (test_wait_until("EL0 loop moved", ep_moved, &m, EP_WAIT) < 0) {
            err = "the preempted EL0 loop could not be moved to another CPU";
        } else {
            err = ep_interleave(&mover, &second, &after);
        }
        if (!err && __atomic_load_n(&mover.t->assigned_cpu, __ATOMIC_ACQUIRE) != 2) {
            err = "the EL0 loop did not stay on the CPU it was moved to";
        }
    }
    /* A task that was created but never queued has to be ended here. */
    struct ep_prog *all[] = { &mover, &first, &second };
    bool ended = true;
    bool queued = second.t != NULL;     /* created last: then all were queued */
    for (uint32_t i = 0; i < 3; i++) {
        if (all[i]->t) {
            all[i]->p->stop = 1;
        }
    }
    for (uint32_t i = 0; i < 3; i++) {
        if (all[i]->t && !queued) {
            all[i]->t->state = TASK_TERMINATED;
            task_destroy(all[i]->t);
        } else {
            ended = ep_stop(all[i]) && ended;
        }
    }
    uart_printf("[el0-preempt] registers: preempted %lu times on CPU 1, %lu on CPU 2; "
                "%lu, %lu and %lu comparisons\n",
                (unsigned long)before, (unsigned long)after,
                (unsigned long)ep_pages[0].p.rounds, (unsigned long)ep_pages[1].p.rounds,
                (unsigned long)ep_pages[2].p.rounds);
    ep_print_bad("moved loop", &ep_pages[0].p);
    ep_print_bad("loop on CPU 1", &ep_pages[1].p);
    ep_print_bad("loop on CPU 2", &ep_pages[2].p);
    const char *exit_err = ep_exit_path_error(exit_calls);
    TEST_ASSERT_TRUE_MESSAGE(!ep_pages[0].p.bad && !ep_pages[1].p.bad && !ep_pages[2].p.bad,
        "a preempted EL0 task resumed with a wrong register (#1673)");
    TEST_ASSERT_TRUE_MESSAGE(err == NULL, err ? err : "");
    TEST_ASSERT_TRUE_MESSAGE(exit_err == NULL, exit_err ? exit_err : "");
    TEST_ASSERT_TRUE_MESSAGE(ended, "an EL0 loop did not end");
}

#else /* x86-64, or no hardware tick that preempts tasks */

#if defined(PLATFORM_X86_64)
#define EP_WHY_NOT  "x86-64 has no user mode"
#else
#define EP_WHY_NOT  "this build has no hardware tick that preempts tasks"
#endif

static void test_el0_loop_shares_its_cpu(void)
{
    TEST_IGNORE_MESSAGE(EP_WHY_NOT);
}

static void test_el0_loop_can_be_killed(void)
{
    TEST_IGNORE_MESSAGE(EP_WHY_NOT);
}

static void test_el0_loop_killed_while_queued(void)
{
    TEST_IGNORE_MESSAGE(EP_WHY_NOT);
}

static void test_el0_registers_kept_when_preempted(void)
{
    TEST_IGNORE_MESSAGE(EP_WHY_NOT);
}

#endif

int test_suite_el0_preempt(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_el0_loop_shares_its_cpu);
    RUN_TEST(test_el0_loop_can_be_killed);
    RUN_TEST(test_el0_loop_killed_while_queued);
    RUN_TEST(test_el0_registers_kept_when_preempted);
    return UNITY_END();
}

#endif /* ENABLE_BOOT_TESTS */
