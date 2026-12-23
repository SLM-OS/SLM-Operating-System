/*
 * test_cpu_par.c - loops split over the CPUs (#1170, cpu_par.h) and the SLM
 * forward pass on top of them.
 *
 * The first half tests the pool with a loop that records who did what: every
 * item once, whoever calls and from wherever, and what happens when a worker
 * is slow, preempted, killed, terminated or on a CPU that stops, or when the
 * caller itself is terminated. The second half runs the small real model
 * (scripts/fixtures/slm/tiny_qwen2.gguf): the logits must have the same bits
 * for any number of threads, and stopped, disconnected and killed prompts
 * must leave the pool usable.
 *
 * A CPU that stops is simulated: its task masks IRQs, opens and ends a fault
 * dump as every fatal exception does, and spins until the test lets it go. The
 * task then exits without going back into the pool, as after a real fault.
 * FAULT_DUMP_SELFTEST=ON kernels have a test that really stops the CPUs.
 */

#include "unity.h"
#include "test_harness.h"

#if defined(ENABLE_BOOT_TESTS)

#include "arch.h"
#include "cpu_par.h"
#include "fault_dump.h"
#include "kill_defer.h"
#include "lua_slm.h"
#include "sched.h"
#include "sched_diag.h"
#include "shell.h"
#include "shell_internal.h"
#include "slm_ffi.h"
#include "race_points_s3.h"
#include "smp.h"
#include "task.h"
#include "test_wait.h"
#include "timer.h"
#include "uart.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* runtime/src/inference/par.rs, runtime/src/slm/golden.rs (tests only). */
extern void rust_slm_test_par_grain(size_t bytes);
extern uint32_t rust_slm_test_par_later_chunks(void);
extern int32_t rust_slm_golden_threads(uint32_t model, const uint8_t *rec,
                                       size_t rec_len, const uint32_t *threads,
                                       size_t n, size_t steps);
extern int32_t rust_slm_golden_open_greedy(uint32_t model, uint32_t max_ctx);
extern const uint8_t slm_golden_tiny_start[], slm_golden_tiny_end[];
extern const uint8_t slm_golden_greedy_start[], slm_golden_greedy_end[];

/* The CPUs of the tests that place tasks: the caller's and the worker's. */
#define CALLER_CPU  1u
#define WORKER_CPU  2u
/* CPUs 0 to n - 1, running: a configured CPU may not have started (#1692). */
#define NEED_CPUS(n) do { \
        for (uint32_t need = 0; need < (n); need++) { \
            if (!cpu_is_online(need)) { TEST_IGNORE_MESSAGE("needs " #n " running CPUs"); } \
        } \
    } while (0)

/* ---- The loop under test ---- */

#define ITEMS 96u

/* Static: workers of a terminated caller still write here (cpu_par.h). */
struct board {
    uint32_t out[ITEMS];
    uint32_t runs[ITEMS];       /* times the item was done */
    uint32_t cpu[ITEMS];        /* where it was done last */
    uint32_t lane_busy[MAX_CPUS + 1u];
    uint32_t lane_clash;        /* two calls with one lane at a time */
    uint64_t fpcr_diff;         /* a lane's FPCR differs from the caller's */
};
static struct board board, board2;

/* The worker of `cpu` stops inside its first item until released. Every other
 * lane waits in its own first item for that, so the worker surely gets one;
 * with HOLD_ALL it then waits for the release too. */
enum hold_mode {
    HOLD_NONE = 0, HOLD_SPIN, HOLD_ALL, HOLD_FAULT,
    /* These really stop the CPU. */
    HOLD_PAGE_FAULT, HOLD_BREAKPOINT, HOLD_STACK_PANIC,
};
static struct {
    volatile uint32_t mode;
    volatile uint32_t cpu;
    volatile bool held;
    volatile bool missed;       /* it did not come within 5 s */
    volatile bool release;
} hold;

struct loop_ctx {
    struct board *b;
    uint32_t salt;
    uint32_t fail_at;
    uint64_t fpcr;
};

static uint32_t item_value(uint32_t salt, uint32_t i)
{
    return (i + 1u) * 2654435761u ^ salt;
}

static uint64_t read_fpcr(void)
{
#if defined(PLATFORM_X86_64)
    return 0;
#else
    uint64_t v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
#endif
}

/* A caller that waits for a live worker must do so for longer than any limit in
 * cpu_par.c on waiting for another task's worker (PAR_TAKEOVER_MS, 1 s). The
 * 2 s that `slm unload` waits for a dead caller's worker (DEAD_OP_WAIT_MS) is
 * longer: that limit used here by mistake would go unnoticed. */
#define PATIENCE_MS     1200u

static bool past(uint64_t since, uint64_t ms)
{
    return timer_get_count() - since > ms * timer_get_frequency() / 1000u;
}

#if defined(FAULT_DUMP_SELFTEST)
static void stop_this_cpu(uint32_t mode)
{
    if (mode == HOLD_PAGE_FAULT) {
        (void)*(volatile uint64_t *)(uintptr_t)0x00007F0000000000ULL;
    } else if (mode == HOLD_BREAKPOINT) {
#if defined(PLATFORM_X86_64)
        __asm__ volatile("int3");
#else
        __asm__ volatile("brk #0x7");
#endif
    } else if (mode == HOLD_STACK_PANIC) {
        /* schedule() finds SP below the stack, after it made the next task
         * current. Another task of this CPU makes sure there is a switch. */
        struct task *me = task_current();
        me->stack_base = me->stack_top;
        for (;;) {
            yield();
        }
    }
}
#endif

static void hold_here(uint32_t lane)
{
    const uint64_t t0 = timer_get_count();
    if (lane == 0 || cpu_id() != hold.cpu) {
        while (!hold.held && !hold.missed) {
            if (past(t0, 5000u)) {
                hold.missed = true;
            }
        }
        while (hold.mode == HOLD_ALL && !hold.release && !past(t0, 20000u)) {
        }
        return;
    }
    if (hold.held) {
        return;
    }
    if (hold.mode == HOLD_FAULT) {
        const irq_flags_t flags = irq_save();
        (void)fault_dump_begin();
        fault_dump_end();
        hold.held = true;
        while (!hold.release && !past(t0, 20000u)) {
        }
        irq_restore(flags);
        task_exit();
    }
    hold.held = true;
#if defined(FAULT_DUMP_SELFTEST)
    stop_this_cpu(hold.mode);
#endif
    while (!hold.release && !past(t0, 20000u)) {
    }
}

static bool loop_fn(const void *arg, uint32_t begin, uint32_t end, uint32_t lane)
{
    const struct loop_ctx *c = arg;
    struct board *b = c->b;
    if (__atomic_exchange_n(&b->lane_busy[lane], 1u, __ATOMIC_ACQ_REL) != 0) {
        b->lane_clash = 1u;
    }
    if (read_fpcr() != c->fpcr) {
        b->fpcr_diff = 1u;
    }
    bool ok = true;
    for (uint32_t i = begin; i < end; i++) {
        if (hold.mode != HOLD_NONE) {
            hold_here(lane);
        }
        if (i == c->fail_at) {
            ok = false;
            break;
        }
        b->out[i] = item_value(c->salt, i);
        b->cpu[i] = cpu_id();
        __atomic_fetch_add(&b->runs[i], 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&b->lane_busy[lane], 0u, __ATOMIC_RELEASE);
    return ok;
}

static bool run_loop(struct board *b, uint32_t salt, uint32_t n, uint32_t chunk)
{
    memset(b, 0, sizeof(*b));
    const struct loop_ctx c = {
        .b = b, .salt = salt, .fail_at = UINT32_MAX, .fpcr = read_fpcr(),
    };
    return cpu_par_for(loop_fn, &c, sizeof(c), n, chunk);
}

/* Every item right, and done `once` or at least once; nothing past n. */
static bool board_ok(const struct board *b, uint32_t salt, uint32_t n, bool once)
{
    for (uint32_t i = 0; i < ITEMS; i++) {
        const uint32_t runs = b->runs[i];
        if (i >= n ? runs != 0 : (runs == 0 || (once && runs != 1u) ||
                                  b->out[i] != item_value(salt, i))) {
            uart_printf("  cpu_par: item %u of %u: %u runs, 0x%x, want 0x%x\n",
                        i, n, runs, b->out[i], item_value(salt, i));
            return false;
        }
    }
    return b->fpcr_diff == 0 && (!once || b->lane_clash == 0);
}

static bool ran_on(const struct board *b, uint32_t cpu)
{
    for (uint32_t i = 0; i < ITEMS; i++) {
        if (b->runs[i] != 0 && b->cpu[i] == cpu) {
            return true;
        }
    }
    return false;
}

static struct cpu_par_stats stats_now(void)
{
    static struct cpu_par_stats s;
    cpu_par_get_stats(&s);
    return s;
}

static bool nobody_awake(void *ctx)
{
    (void)ctx;
    const struct cpu_par_stats s = stats_now();
    return s.asleep == s.workers;
}

/* ---- A caller in its own task ---- */

static struct {
    uint32_t want;
    uint32_t salt;
    volatile uint32_t lanes;
    volatile bool ok;
    volatile bool begun;
    volatile bool done;
    struct task *task;
    uint32_t generation;
} caller;

static void caller_entry(void *arg)
{
    (void)arg;
    caller.lanes = cpu_par_begin(caller.want);
    caller.begun = true;
    caller.ok = run_loop(&board, caller.salt, ITEMS, 1u);
    cpu_par_end();
    caller.done = true;
}

static struct task *start_task(const char *name, void (*entry)(void *), void *arg,
                               uint32_t cpu, uint8_t priority)
{
    struct task *t = task_create_with_priority(name, entry, arg, priority);
    if (t != NULL) {
        task_set_affinity(t, cpu);
        scheduler_add_task(t);
    }
    return t;
}

static void start_caller_on(uint32_t cpu, uint32_t want, uint32_t salt)
{
    caller.want = want;
    caller.salt = salt;
    caller.lanes = 0;
    caller.ok = caller.begun = caller.done = false;
    caller.task = task_create("par_caller", caller_entry, NULL);
    TEST_ASSERT_NOT_NULL(caller.task);
    caller.generation = caller.task->generation;
    task_set_affinity(caller.task, cpu);
    scheduler_add_task(caller.task);
}

static void start_caller(uint32_t want, uint32_t salt)
{
    start_caller_on(CALLER_CPU, want, salt);
}

static void hold_begin(enum hold_mode mode, uint32_t cpu)
{
    hold.cpu = cpu;
    hold.held = hold.missed = hold.release = false;
    __atomic_store_n(&hold.mode, (uint32_t)mode, __ATOMIC_RELEASE);
}

/* A caller on CALLER_CPU whose loop is stuck in the worker of WORKER_CPU. */
static void start_held_caller(enum hold_mode mode, uint32_t salt)
{
    hold_begin(mode, WORKER_CPU);
    start_caller(MAX_CPUS, salt);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("worker held", &hold.held, TEST_WAIT_S(5)) >= 0,
                             "the worker never got an item");
}

static void expect_caller_done(uint32_t salt, bool once)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("caller done", &caller.done, TEST_WAIT_S(10)) >= 0,
                             "the caller never came back from the loop");
    TEST_ASSERT_TRUE(caller.ok);
    TEST_ASSERT_TRUE_MESSAGE(board_ok(&board, salt, ITEMS, once), "wrong items");
}

/* A plain threaded loop from this task: the pool still works, with a worker
 * on `cpu` again. */
static void expect_pool_works(uint32_t cpu)
{
    hold_begin(HOLD_SPIN, cpu);
    hold.release = true;
    TEST_ASSERT_TRUE(cpu_par_begin(MAX_CPUS) > 1u);
    const bool ok = run_loop(&board, 77u, ITEMS, 1u);
    cpu_par_end();
    hold.mode = HOLD_NONE;
    TEST_ASSERT_FALSE_MESSAGE(hold.missed, "the worker of that CPU took no item for 5 s");
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE(board_ok(&board, 77u, ITEMS, true));
    TEST_ASSERT_TRUE_MESSAGE(ran_on(&board, cpu), "no worker on that CPU");
}

/* ---- Pool tests ---- */

static void test_every_item_once_for_any_split(void)
{
    static const uint32_t sizes[] = { 0u, 1u, 2u, 3u, 5u, 31u, ITEMS };
    static const uint32_t chunks[] = { 0u, 1u, 2u, 7u, ITEMS, UINT32_MAX };
    const uint32_t max = cpu_par_max_lanes();
    TEST_ASSERT_EQUAL_UINT32(cpus_online, max); /* this suite runs on CPU 0 */
    uint32_t salt = 0;
    for (uint32_t want = 0; want <= MAX_CPUS + 2u; want++) {
        const uint32_t lanes = cpu_par_begin(want);
        const uint32_t expect = want < 1u ? 1u : want < max ? want : max;
        bool ok = lanes == expect && cpu_par_lanes() == expect;
        for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
                salt++;
                ok = ok && run_loop(&board, salt, sizes[s], chunks[c]) &&
                     board_ok(&board, salt, sizes[s], true);
            }
        }
        cpu_par_end();
        TEST_ASSERT_TRUE(ok);
        TEST_ASSERT_EQUAL_UINT32(1u, cpu_par_lanes());
    }
}

static void test_all_cpus_take_part(void)
{
    NEED_CPUS(2u);
    for (uint32_t cpu = 1; cpu < cpu_count; cpu++) {
        if (!cpu_is_online(cpu)) {
            continue;
        }
        /* All asleep, so that each has to be woken: a worker that is not wakes
         * by itself only after a minute (PAR_SLEEP_MS). */
        TEST_ASSERT_TRUE(test_wait_until("workers asleep", nobody_awake, NULL,
                                         TEST_WAIT_S(2)) >= 0);
        expect_pool_works(cpu);
    }
}

static void test_a_failed_item_fails_the_loop(void)
{
    (void)cpu_par_begin(MAX_CPUS);
    memset(&board, 0, sizeof(board));
    const struct loop_ctx c = {
        .b = &board, .salt = 1u, .fail_at = 40u, .fpcr = read_fpcr(),
    };
    const bool failed = !cpu_par_for(loop_fn, &c, sizeof(c), ITEMS, 1u);
    const bool next = run_loop(&board, 2u, ITEMS, 1u);
    cpu_par_end();
    TEST_ASSERT_TRUE(failed);
    TEST_ASSERT_TRUE(next && board_ok(&board, 2u, ITEMS, true));
}

/* No pool, IRQs masked, and a second begin inside the first. */
static void test_serial_cases_and_nesting(void)
{
    cpu_par_reset_stats();
    TEST_ASSERT_TRUE(run_loop(&board, 3u, ITEMS, 1u));
    bool serial = board_ok(&board, 3u, ITEMS, true);

    irq_flags_t flags = irq_save();
    const uint32_t masked = cpu_par_begin(MAX_CPUS);
    (void)run_loop(&board, 4u, ITEMS, 1u);
    cpu_par_end();
    irq_restore(flags);
    serial = serial && board_ok(&board, 4u, ITEMS, true);

    const uint32_t outer = cpu_par_begin(2u);
    flags = irq_save();
    (void)run_loop(&board, 5u, ITEMS, 1u);      /* pool held, IRQs masked now */
    irq_restore(flags);
    serial = serial && board_ok(&board, 5u, ITEMS, true);
    const uint32_t loops = stats_now().loops;
    const uint32_t inner = cpu_par_begin(MAX_CPUS);
    cpu_par_end();
    const uint32_t after_inner = cpu_par_lanes();
    cpu_par_end();

    TEST_ASSERT_TRUE(serial);
    TEST_ASSERT_EQUAL_UINT32(1u, masked);
    TEST_ASSERT_EQUAL_UINT32(0u, loops);
    TEST_ASSERT_EQUAL_UINT32(outer, inner);
    TEST_ASSERT_EQUAL_UINT32(outer, after_inner);
    TEST_ASSERT_EQUAL_UINT32(1u, cpu_par_lanes());
}

/* The caller on a secondary: that CPU's worker is left out. */
static void test_caller_on_a_secondary(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_caller(MAX_CPUS, 6u);
    expect_caller_done(6u, true);
    const struct cpu_par_stats s = stats_now();
    TEST_ASSERT_EQUAL_UINT32(cpus_online - 1u, caller.lanes);
    TEST_ASSERT_EQUAL_UINT32(1u, s.loops);
    TEST_ASSERT_EQUAL_UINT32(0u, s.chunks[CALLER_CPU]);
    TEST_ASSERT_FALSE(ran_on(&board, 0u));
}

/* A caller that moves onto the CPU of one of its workers in mid-step. */
static struct {
    uint32_t want;
    volatile bool moved;
    volatile bool ok;
    volatile uint32_t chunks_there;
    volatile uint32_t shared;       /* loops posted to any worker after that */
    volatile bool done;
} mover;

static void mover_entry(void *arg)
{
    (void)arg;
    (void)cpu_par_begin(mover.want);
    bool ok = run_loop(&board, 7u, ITEMS, 1u) && board_ok(&board, 7u, ITEMS, true);
    (void)sched_set_task_affinity(task_current(), WORKER_CPU);
    for (uint32_t i = 0; i < 500u && cpu_id() != WORKER_CPU; i++) {
        task_sleep_ms(1);
    }
    mover.moved = cpu_id() == WORKER_CPU;
    const struct cpu_par_stats before = stats_now();
    for (uint32_t i = 0; i < 50u; i++) {
        ok = ok && run_loop(&board, 8u + i, ITEMS, 1u) &&
             board_ok(&board, 8u + i, ITEMS, true);
    }
    const struct cpu_par_stats after = stats_now();
    mover.chunks_there = after.chunks[WORKER_CPU] - before.chunks[WORKER_CPU];
    mover.shared = after.loops - before.loops;
    cpu_par_end();
    mover.ok = ok;
    mover.done = true;
}

static void test_caller_migrates_in_a_step(void)
{
    NEED_CPUS(3u);
    /* With two lanes the only worker is the one of the CPU it moves to, so
     * nobody is left to share a loop with. */
    static const uint32_t wants[] = { 2u, MAX_CPUS };
    for (uint32_t i = 0; i < 2u; i++) {
        memset(&mover, 0, sizeof(mover));
        mover.want = wants[i];
        TEST_ASSERT_NOT_NULL(start_task("par_mover", mover_entry, NULL, CALLER_CPU,
                                        TASK_PRIORITY_NORMAL));
        TEST_ASSERT_TRUE(test_wait_flag("mover done", &mover.done, TEST_WAIT_S(10)) >= 0);
        TEST_ASSERT_TRUE_MESSAGE(mover.moved, "the task did not change its CPU");
        TEST_ASSERT_TRUE(mover.ok);
        TEST_ASSERT_EQUAL_UINT32(0u, mover.chunks_there);
        TEST_ASSERT_EQUAL_UINT32(wants[i] > 2u && cpus_online > 3u ? 50u : 0u, mover.shared);
    }
}

/* One pool: a second task runs its loops alone meanwhile, and both are right. */
struct rival {
    struct board *b;
    uint32_t cpu;
    volatile bool ok;
    volatile bool done;
};

static void rival_entry(void *arg)
{
    struct rival *r = arg;
    bool ok = true;
    for (uint32_t i = 0; i < 300u && ok; i++) {
        (void)cpu_par_begin(MAX_CPUS);
        for (uint32_t k = 0; k < 4u; k++) {
            const uint32_t salt = r->cpu * 100000u + i * 8u + k;
            ok = ok && run_loop(r->b, salt, ITEMS, 1u) && board_ok(r->b, salt, ITEMS, true);
        }
        cpu_par_end();
    }
    r->ok = ok;
    r->done = true;
}

static void test_two_callers_share_one_pool(void)
{
    NEED_CPUS(3u);
    static struct rival a, b;
    a = (struct rival){ .b = &board, .cpu = 1u };
    b = (struct rival){ .b = &board2, .cpu = 2u };
    cpu_par_reset_stats();
    TEST_ASSERT_NOT_NULL(start_task("par_a", rival_entry, &a, 1u, TASK_PRIORITY_NORMAL));
    TEST_ASSERT_NOT_NULL(start_task("par_b", rival_entry, &b, 2u, TASK_PRIORITY_NORMAL));
    TEST_ASSERT_TRUE(test_wait_flag("caller a", &a.done, TEST_WAIT_S(20)) >= 0);
    TEST_ASSERT_TRUE(test_wait_flag("caller b", &b.done, TEST_WAIT_S(20)) >= 0);
    const struct cpu_par_stats s = stats_now();
    uart_printf("  cpu_par two callers: %u steps with the pool, %u without, %u loops shared\n",
                s.steps, s.busy, s.loops);
    TEST_ASSERT_TRUE(a.ok && b.ok);
    TEST_ASSERT_EQUAL_UINT32(600u, s.steps + s.busy);
    TEST_ASSERT_TRUE(s.busy > 0);
    TEST_ASSERT_EQUAL_UINT32(0u, s.lost);
}

static void test_isolated_cpu_is_left_out(void)
{
    NEED_CPUS(3u);
    const uint32_t before = cpu_par_max_lanes();
    TEST_ASSERT_EQUAL_INT(0, sched_isolate_core(WORKER_CPU));
    const uint32_t max = cpu_par_max_lanes();
    const uint32_t lanes = cpu_par_begin(MAX_CPUS);
    const bool ok = run_loop(&board, 9u, ITEMS, 1u) && board_ok(&board, 9u, ITEMS, true);
    cpu_par_end();
    const bool there = ran_on(&board, WORKER_CPU);
    (void)sched_unisolate_core(WORKER_CPU);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_FALSE(there);
    TEST_ASSERT_EQUAL_UINT32(before - 1u, max);
    TEST_ASSERT_EQUAL_UINT32(before - 1u, lanes);
}

/* Asleep after a step, and in a long serial part of one; awake again for the
 * next loop. */
static void test_workers_sleep_when_idle(void)
{
    NEED_CPUS(2u);
    expect_pool_works(1u);
    TEST_ASSERT_TRUE(test_wait_until("workers asleep after the step", nobody_awake, NULL,
                                     TEST_WAIT_S(2)) >= 0);
    const uint32_t naps = stats_now().naps;
    task_sleep_ms(50);
    TEST_ASSERT_TRUE_MESSAGE(nobody_awake(NULL), "a worker woke with nothing to do");
    TEST_ASSERT_EQUAL_UINT32(naps, stats_now().naps);

    (void)cpu_par_begin(MAX_CPUS);
    bool ok = run_loop(&board, 10u, ITEMS, 1u);
    const bool slept = test_wait_until("workers asleep in a serial gap", nobody_awake, NULL,
                                       TEST_WAIT_S(2)) >= 0;
    hold_begin(HOLD_SPIN, 1u);
    hold.release = true;
    ok = ok && run_loop(&board, 11u, ITEMS, 1u) && board_ok(&board, 11u, ITEMS, true);
    hold.mode = HOLD_NONE;
    cpu_par_end();
    TEST_ASSERT_TRUE(slept);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE_MESSAGE(ran_on(&board, 1u), "the sleeping worker was not woken");
}

/* ---- One long step: other tasks and the idle loop still get the CPUs ---- */

static volatile bool stop_all;
static volatile uint32_t ticks_seen[MAX_CPUS];
static volatile bool busy_done, busy_ok;

static void ticker_entry(void *arg)
{
    const uint32_t cpu = (uint32_t)(uintptr_t)arg;
    while (!stop_all) {
        ticks_seen[cpu]++;
        task_sleep_ms(5);
    }
}

static void busy_entry(void *arg)
{
    (void)arg;
    bool ok = true;
    uint32_t salt = 0;
    (void)cpu_par_begin(MAX_CPUS);
    while (!stop_all && ok) {
        salt++;
        ok = run_loop(&board, salt, ITEMS, 1u) && board_ok(&board, salt, ITEMS, true);
    }
    cpu_par_end();
    busy_ok = ok;
    busy_done = true;
}

/* A window longer than the limit of 1 s; whether every CPU ran its other task
 * and, but for the first two, its idle loop often enough. */
static bool others_ran(void)
{
    /* A CPU that reaches its idle loop has let its lower tasks run. */
    uint32_t seen[MAX_CPUS], ticks[MAX_CPUS];
    uint64_t since[MAX_CPUS], worst[MAX_CPUS];
    const uint64_t t0 = timer_get_count();
    for (uint32_t c = 0; c < MAX_CPUS; c++) {
        seen[c] = sched_diag[c].idle_loops;
        ticks[c] = ticks_seen[c];
        since[c] = t0;
        worst[c] = 0;
    }
    while (!past(t0, 1200u)) {
        for (uint32_t c = WORKER_CPU; c < cpu_count; c++) {
            const uint64_t now = timer_get_count();
            if (now - since[c] > worst[c]) {
                worst[c] = now - since[c];
            }
            if (sched_diag[c].idle_loops != seen[c]) {
                seen[c] = sched_diag[c].idle_loops;
                since[c] = now;
            }
        }
        task_sleep_ms(2);
    }
    bool ok = true;
    for (uint32_t c = 0; c < cpu_count; c++) {
        if (!cpu_is_online(c)) {
            continue;
        }
        const uint32_t ran = ticks_seen[c] - ticks[c];
        const uint64_t ms = worst[c] * 1000u / timer_get_frequency();
        uart_printf("  cpu_par long step: CPU %u other task ran %u times, idle loop "
                    "last at most %u ms ago\n", c, ran, (uint32_t)ms);
        ok = ok && ran >= 20u && ms < 1000u;
    }
    return ok;
}

static void test_others_run_during_a_long_step(void)
{
    NEED_CPUS(3u);
    stop_all = busy_done = busy_ok = false;
    cpu_par_reset_stats();
    for (uint32_t c = 0; c < cpu_count; c++) {
        ticks_seen[c] = 0;
        if (!cpu_is_online(c)) {
            continue;
        }
        TEST_ASSERT_NOT_NULL(start_task("par_tick", ticker_entry, (void *)(uintptr_t)c, c,
                                        TASK_PRIORITY_NORMAL));
    }
    TEST_ASSERT_NOT_NULL(start_task("par_busy", busy_entry, NULL, CALLER_CPU,
                                    TASK_PRIORITY_NORMAL));
    /* A host that is short of CPUs can stop a vCPU for a second, which looks
     * the same; a pool that starves the others does it in every window. */
    bool ran = false;
    for (uint32_t i = 0; i < 3u && !ran; i++) {
        ran = others_ran();
    }
    const int shell_rc = shell_execute("slm threads");
    stop_all = true;
    const bool ended = test_wait_flag("busy caller done", &busy_done, TEST_WAIT_S(10)) >= 0;
    task_sleep_ms(20);          /* the tickers leave */
    TEST_ASSERT_TRUE(ended && busy_ok);
    TEST_ASSERT_EQUAL_INT(0, shell_rc);
    TEST_ASSERT_TRUE_MESSAGE(ran, "a CPU's other task or its idle loop starved");
}

/* ---- Workers that are slow, killed, terminated, or on a stopped CPU ---- */

/* Alive for long is not dead: the caller waits, and nothing is done twice. */
static void test_slow_worker_is_waited_for(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_held_caller(HOLD_SPIN, 12u);
    task_sleep_ms(PATIENCE_MS);
    const bool early = caller.done;
    hold.release = true;
    expect_caller_done(12u, true);
    hold.mode = HOLD_NONE;
    TEST_ASSERT_FALSE_MESSAGE(early, "the caller gave up on a live worker");
    TEST_ASSERT_EQUAL_UINT32(0u, stats_now().lost);
}

/* A higher-priority task on the worker's CPU, spinning. */
static struct {
    volatile bool lose_cpu;
    volatile bool in;
    volatile bool out;
    volatile bool gone;
} hog;

static void hog_entry(void *arg)
{
    (void)arg;
    const uint64_t t0 = timer_get_count();
    irq_flags_t flags = 0;
    const bool lose = hog.lose_cpu;
    if (lose) {
        flags = irq_save();
        (void)fault_dump_begin();
        fault_dump_end();
    }
    hog.in = true;
    while (!hog.out && !past(t0, 20000u)) {
    }
    if (lose) {
        irq_restore(flags);
    }
    hog.gone = true;
}

static void start_hog(bool lose_cpu)
{
    hog.lose_cpu = lose_cpu;
    hog.in = hog.out = hog.gone = false;
    TEST_ASSERT_NOT_NULL(start_task("par_hog", hog_entry, NULL, WORKER_CPU,
                                    TASK_PRIORITY_HIGH));
    TEST_ASSERT_TRUE(test_wait_flag("hog on the CPU", &hog.in, TEST_WAIT_S(5)) >= 0);
}

/* Preempted in mid-chunk: READY, on no CPU, not running for PATIENCE_MS, and still
 * alive. The caller's CPU serves other tasks meanwhile, a lower one too. */
static void test_preempted_worker_is_waited_for(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    stop_all = false;
    ticks_seen[CALLER_CPU] = 0;
    TEST_ASSERT_NOT_NULL(start_task("par_low", ticker_entry, (void *)(uintptr_t)CALLER_CPU,
                                    CALLER_CPU, TASK_PRIORITY_LOW));
    start_held_caller(HOLD_SPIN, 13u);
    start_hog(false);
    hold.release = true;        /* only the preemption stops the worker now */
    const uint32_t before = ticks_seen[CALLER_CPU];
    task_sleep_ms(PATIENCE_MS);
    const uint32_t ran = ticks_seen[CALLER_CPU] - before;
    const bool early = caller.done;
    hog.out = true;
    expect_caller_done(13u, true);
    hold.mode = HOLD_NONE;
    stop_all = true;
    task_sleep_ms(20);
    TEST_ASSERT_FALSE_MESSAGE(early, "the caller gave up on a preempted worker");
    TEST_ASSERT_EQUAL_UINT32(0u, stats_now().lost);
    TEST_ASSERT_TRUE_MESSAGE(ran >= 20u, "the waiting caller kept its CPU");
}

static struct {
    struct task *task;
    uint32_t generation;
    bool lua;
    volatile int rc;
    volatile bool done;
} killer;

static void killer_entry(void *arg)
{
    (void)arg;
    if (killer.lua) {
        char script[48];
        (void)uart_snprintf(script, sizeof(script), "assert(slm.task_kill(%u))",
                            killer.task->id);
        lua_State *L = lua_slm_newstate_admin();
        killer.rc = L != NULL ? lua_slm_dostring(L, script) : -1;
        if (L != NULL) {
            lua_slm_close(L);
        }
    } else {
        char num[12];
        (void)uart_snprintf(num, sizeof(num), "%u", killer.task->id);
        char verb[] = "kill";
        char *argv[2] = { verb, num };
        killer.rc = cmd_kill(2, argv);
    }
    killer.done = true;
}

static bool worker_kill_pending(void *ctx)
{
    (void)ctx;
    return kill_defer_pending_for_test(killer.task, killer.generation);
}

/* `kill` or slm.task_kill of a worker in mid-chunk: the kill waits for the
 * chunk, nothing is lost, and the next step has a new worker. */
static void kill_a_worker(bool lua, uint32_t salt)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_held_caller(HOLD_SPIN, salt);
    killer.task = cpu_par_worker_for_test(WORKER_CPU);
    TEST_ASSERT_NOT_NULL(killer.task);
    killer.generation = killer.task->generation;
    killer.lua = lua;
    killer.done = false;
    TEST_ASSERT_NOT_NULL(start_task("par_killer", killer_entry, NULL, 0u,
                                    TASK_PRIORITY_NORMAL));
    TEST_ASSERT_TRUE(test_wait_until("kill requested", worker_kill_pending, NULL,
                                     TEST_WAIT_S(3)) >= 0);
    task_sleep_ms(50);
    const bool early = killer.done || caller.done;
    hold.release = true;
    expect_caller_done(salt, true);
    TEST_ASSERT_TRUE(test_wait_flag("kill done", &killer.done, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_FALSE(early);
    TEST_ASSERT_EQUAL_INT(0, killer.rc);
    TEST_ASSERT_TRUE(killer.task->generation != killer.generation);
    TEST_ASSERT_EQUAL_UINT32(0u, stats_now().lost);
    TEST_ASSERT_NULL(cpu_par_worker_for_test(WORKER_CPU));
    expect_pool_works(WORKER_CPU);
    TEST_ASSERT_NOT_NULL(cpu_par_worker_for_test(WORKER_CPU));
}

static void test_worker_shell_kill(void)
{
    kill_a_worker(false, 14u);
}

static void test_worker_lua_kill(void)
{
    kill_a_worker(true, 15u);
}

static void expect_redone_once(uint32_t salt)
{
    expect_caller_done(salt, false);
    TEST_ASSERT_EQUAL_UINT32(1u, stats_now().lost);
    /* The held item was never finished by the worker, so once: by the caller.
     * The others were done twice. */
    uint32_t once = 0;
    for (uint32_t i = 0; i < ITEMS; i++) {
        once += board.runs[i] == 1u ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(1u, once);
}

/* task_kill() itself does not wait for the chunk: the worker is gone in the
 * middle of it. */
static void test_worker_terminated_in_a_chunk(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_held_caller(HOLD_SPIN, 16u);
    struct task *w = cpu_par_worker_for_test(WORKER_CPU);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(w, w->generation));
    expect_redone_once(16u);
    hold.mode = HOLD_NONE;
    expect_pool_works(WORKER_CPU);
}

/* The worker's CPU stops while it runs the worker: the caller comes back while
 * that CPU is still stopped. */
static void test_worker_cpu_stops(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_held_caller(HOLD_FAULT, 17u);
    expect_redone_once(17u);
    /* Out of the pool. */
    TEST_ASSERT_EQUAL_UINT32(1u << WORKER_CPU, stats_now().lost_cpus);
    hold.mode = HOLD_NONE;
    const uint32_t lanes = cpu_par_begin(MAX_CPUS);
    const bool ok = run_loop(&board, 18u, ITEMS, 1u) && board_ok(&board, 18u, ITEMS, true);
    cpu_par_end();
    hold.release = true;
    task_sleep_ms(50);          /* the stopped task exits */
    cpu_par_cpu_back_for_test(WORKER_CPU);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_UINT32(cpus_online - 1u, lanes);
    expect_pool_works(WORKER_CPU);
}

/* The CPU stops in another task while the worker is preempted in mid-chunk.
 * That worker could still be moved and run, so the caller takes it off. */
static void test_cpu_stops_with_the_worker_preempted(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_held_caller(HOLD_SPIN, 19u);
    struct task *w = cpu_par_worker_for_test(WORKER_CPU);
    TEST_ASSERT_NOT_NULL(w);
    const uint32_t generation = w->generation;
    start_hog(true);
    expect_redone_once(19u);
    const bool gone = w->generation != generation || w->state == TASK_TERMINATED;
    hold.release = true;
    hog.out = true;
    TEST_ASSERT_TRUE(test_wait_flag("hog gone", &hog.gone, TEST_WAIT_S(5)) >= 0);
    hold.mode = HOLD_NONE;
    cpu_par_cpu_back_for_test(WORKER_CPU);
    TEST_ASSERT_TRUE_MESSAGE(gone, "the stranded worker could still run");
    expect_pool_works(WORKER_CPU);
}

#if defined(FAULT_DUMP_SELFTEST)
/* Real stops, one CPU after the other, each with its worker in mid-chunk. The
 * caller, on CPU 0, comes back every time, and goes on with fewer CPUs. */
static void test_workers_on_cpus_that_stop(void)
{
    NEED_CPUS(4u);
    static const enum hold_mode how[] = {
        HOLD_PAGE_FAULT, HOLD_BREAKPOINT, HOLD_STACK_PANIC,
    };
    cpu_par_reset_stats();
    stop_all = false;
    TEST_ASSERT_NOT_NULL(start_task("par_other", ticker_entry, (void *)(uintptr_t)3u, 3u,
                                    TASK_PRIORITY_NORMAL));
    for (uint32_t i = 0; i < 3u; i++) {
        const uint32_t cpu = i + 1u;
        const uint32_t dumps = fault_dump_completed();
        hold_begin(how[i], cpu);
        start_caller_on(0u, MAX_CPUS, 30u + i);
        expect_caller_done(30u + i, false);
        hold.mode = HOLD_NONE;
        const struct cpu_par_stats s = stats_now();
        uart_printf("  cpu_par stop %u: CPU %u stopped, %u lanes, lost CPUs 0x%x, "
                    "%u loops redone\n", i, cpu, caller.lanes, s.lost_cpus, s.lost);
        TEST_ASSERT_TRUE(hold.held);
        TEST_ASSERT_EQUAL_UINT32(dumps + 1u, fault_dump_completed());
        TEST_ASSERT_EQUAL_UINT32(cpu_count - i, caller.lanes);
        TEST_ASSERT_EQUAL_UINT32(i + 1u, s.lost);
        TEST_ASSERT_EQUAL_UINT32((2u << cpu) - 2u, s.lost_cpus);
    }
    start_caller_on(0u, MAX_CPUS, 40u);
    expect_caller_done(40u, true);
    TEST_ASSERT_EQUAL_UINT32(cpu_count - 3u, caller.lanes);
}
#endif

/* The caller is terminated in mid-loop with a worker still in a chunk: the
 * next caller waits for that chunk before it uses the pool. */
static void test_caller_terminated_in_a_loop(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    start_held_caller(HOLD_SPIN, 20u);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(caller.task, caller.generation));
    TEST_ASSERT_FALSE(caller.done);
    start_caller(MAX_CPUS, 21u);
    task_sleep_ms(100);
    const bool early = caller.begun;
    hold.release = true;
    expect_caller_done(21u, true);
    hold.mode = HOLD_NONE;
    TEST_ASSERT_FALSE_MESSAGE(early, "the pool was reused under a running worker");
    const struct cpu_par_stats s = stats_now();
    TEST_ASSERT_EQUAL_UINT32(1u, s.reclaimed);
    TEST_ASSERT_EQUAL_UINT32(0u, s.lost);
    TEST_ASSERT_EQUAL_UINT32(cpus_online - 1u, caller.lanes);
}

static bool caller_gone(void *ctx)
{
    (void)ctx;
    const struct task *t = caller.task;
    return __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != caller.generation ||
           (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED &&
            __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0);
}

/* The rest of a dead caller's loop is not done: each worker finishes the item
 * it is in and takes no other. */
static void test_dead_callers_loop_stops_early(void)
{
    NEED_CPUS(3u);
    start_held_caller(HOLD_ALL, 22u);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(caller.task, caller.generation));
    TEST_ASSERT_TRUE(test_wait_until("caller gone", caller_gone, NULL, TEST_WAIT_S(5)) >= 0);
    const bool early = cpu_par_stop_dead_loop(1u);
    hold.release = true;
    const bool stopped = cpu_par_stop_dead_loop(5000u);
    hold.mode = HOLD_NONE;
    uint32_t runs = 0;
    for (uint32_t i = 0; i < ITEMS; i++) {
        runs += board.runs[i];
    }
    uart_printf("  cpu_par dead caller: %u of %u items done\n", runs, ITEMS);
    TEST_ASSERT_FALSE_MESSAGE(early, "stopped under a running worker");
    TEST_ASSERT_TRUE(stopped);
    /* All CPUs but the caller's and CPU 0 have a worker. */
    TEST_ASSERT_TRUE(runs >= 1u && runs <= cpu_count - 2u);
    expect_pool_works(WORKER_CPU);
}

/* Start a caller, let it stop at `point` in the pool's code, terminate it. */
static void kill_caller_at(enum cpu_par_hold point, uint32_t salt)
{
    cpu_par_hold_for_test(point);
    start_caller(MAX_CPUS, salt);
    bool held = false;
    const uint64_t t0 = timer_get_count();
    while (!held && !past(t0, 5000u)) {
        held = cpu_par_held_for_test();
        task_sleep_ms(1);
    }
    const int rc = held ? task_kill(caller.task, caller.generation) : -99;
    cpu_par_hold_for_test(CPU_PAR_HOLD_NONE);
    TEST_ASSERT_TRUE_MESSAGE(held, "the caller never got there");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, rc);
    /* Killed with IRQs masked, it runs on until its next tick, and may even
     * finish by then. */
    TEST_ASSERT_TRUE(!caller.done || point == CPU_PAR_HOLD_SPAWN);
}

/* Terminated in begin, in end and while it creates a worker: the pool is taken
 * back by the next caller, or by cpu_par_stop_dead_loop(), with every lane. */
static void test_caller_terminated_in_begin_and_end(void)
{
    NEED_CPUS(3u);
    static const enum cpu_par_hold at[] = {
        CPU_PAR_HOLD_BEGIN, CPU_PAR_HOLD_END, CPU_PAR_HOLD_SPAWN,
    };
    expect_pool_works(WORKER_CPU);      /* its worker exists */
    for (uint32_t i = 0; i < 2u * sizeof(at) / sizeof(at[0]); i++) {
        const enum cpu_par_hold point = at[i / 2u];
        const bool by_begin = (i & 1u) == 0;
        if (point == CPU_PAR_HOLD_SPAWN) {
            struct task *w = cpu_par_worker_for_test(WORKER_CPU);
            TEST_ASSERT_NOT_NULL(w);
            TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(w, w->generation));
        }
        cpu_par_reset_stats();
        kill_caller_at(point, 50u + i);
        const struct task *const w = cpu_par_worker_for_test(WORKER_CPU);
        const uint32_t generation = w != NULL ? w->generation : 0u;
        const uint32_t dead = caller.done ? 0u : 1u;
        if (!by_begin) {
            TEST_ASSERT_TRUE(cpu_par_stop_dead_loop(1000u));
            TEST_ASSERT_TRUE(stats_now().reclaimed == dead || point == CPU_PAR_HOLD_SPAWN);
        }
        start_caller(MAX_CPUS, 60u + i);
        expect_caller_done(60u + i, true);
        TEST_ASSERT_TRUE(stats_now().reclaimed == dead || point == CPU_PAR_HOLD_SPAWN);
        TEST_ASSERT_EQUAL_UINT32(cpus_online - 1u, caller.lanes);
        expect_pool_works(WORKER_CPU);
        /* Also the worker that the dead caller was creating is that one. */
        TEST_ASSERT_NOT_NULL(w);
        TEST_ASSERT_EQUAL_PTR(w, cpu_par_worker_for_test(WORKER_CPU));
        TEST_ASSERT_EQUAL_UINT32(generation, w->generation);
    }
}

/* No memory or task slot for a worker: the loops run on the CPUs there are,
 * and creation is tried again after a while, not at every step (a token). */
static void test_worker_cannot_be_created(void)
{
    NEED_CPUS(3u);
    expect_pool_works(WORKER_CPU);
    struct task *w = cpu_par_worker_for_test(WORKER_CPU);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(w, w->generation));
    cpu_par_reset_stats();
    cpu_par_hold_for_test(CPU_PAR_REFUSE_SPAWN);
    bool ok = true;
    for (uint32_t k = 0; ok && k < 20u; k++) {
        (void)cpu_par_begin(MAX_CPUS);
        ok = run_loop(&board, k, ITEMS, 1u) && board_ok(&board, k, ITEMS, true) &&
             !ran_on(&board, WORKER_CPU);
        cpu_par_end();
    }
    const uint32_t failures = stats_now().spawn_failures;
    cpu_par_hold_for_test(CPU_PAR_HOLD_NONE);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_UINT32(1u, failures);
    /* The next try comes 2 s after the failure. */
    const uint64_t t0 = timer_get_count();
    while (cpu_par_worker_for_test(WORKER_CPU) == NULL && !past(t0, 10000u)) {
        task_sleep_ms(200);
        (void)cpu_par_begin(MAX_CPUS);
        (void)run_loop(&board, 1u, ITEMS, 1u);
        cpu_par_end();
    }
    TEST_ASSERT_FALSE_MESSAGE(past(t0, 9000u), "the worker was never created again");
    expect_pool_works(WORKER_CPU);
}

/* The CPU stops after the step chose it and before its worker exists: the
 * refused worker is freed, and the loop runs on the others (#1692). */
static void test_worker_refused_by_its_cpu(void)
{
    NEED_CPUS(3u);
    expect_pool_works(WORKER_CPU);
    struct task *w = cpu_par_worker_for_test(WORKER_CPU);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(w, w->generation));
    cpu_par_reset_stats();
    (void)cpu_par_begin(MAX_CPUS);
    smp_set_cpu_online(WORKER_CPU, false);
    const bool ok = run_loop(&board, 7u, ITEMS, 1u) && board_ok(&board, 7u, ITEMS, true) &&
                    !ran_on(&board, WORKER_CPU);
    smp_set_cpu_online(WORKER_CPU, true);
    cpu_par_end();
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_UINT32(1u, stats_now().spawn_failures);
    TEST_ASSERT_NULL(cpu_par_worker_for_test(WORKER_CPU));
    task_sleep_ms(2100);        /* the next try comes 2 s after the failure */
    expect_pool_works(WORKER_CPU);
}

/* A live task that waits for a dead caller's worker, to take the pool over,
 * does not make the pool look clean. */
static void test_stop_dead_loop_during_a_takeover(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    TEST_ASSERT_TRUE(cpu_par_stop_dead_loop(0u));       /* nothing to stop */
    start_held_caller(HOLD_SPIN, 70u);
    TEST_ASSERT_TRUE_MESSAGE(cpu_par_stop_dead_loop(0u), "waited for a live caller");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(caller.task, caller.generation));
    TEST_ASSERT_FALSE(cpu_par_stop_dead_loop(30u));     /* nobody took it over yet */
    start_caller(MAX_CPUS, 71u);
    task_sleep_ms(100);
    const bool early = caller.begun;
    const bool clean = cpu_par_stop_dead_loop(30u);
    hold.release = true;
    const bool later = cpu_par_stop_dead_loop(5000u);
    expect_caller_done(71u, true);
    hold.mode = HOLD_NONE;
    TEST_ASSERT_FALSE(early);
    TEST_ASSERT_FALSE_MESSAGE(clean, "a dead caller's worker was still running");
    TEST_ASSERT_TRUE(later);
    TEST_ASSERT_EQUAL_UINT32(1u, stats_now().reclaimed);
}

/* A dead caller's worker that never finishes: the next caller waits for it
 * once and for a limited time, runs its loops alone, and so do later ones,
 * without that wait. Once the worker is done the pool is whole again. */
static void test_next_caller_with_a_stuck_worker(void)
{
    NEED_CPUS(3u);
    start_held_caller(HOLD_SPIN, 90u);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(caller.task, caller.generation));
    start_caller(MAX_CPUS, 91u);
    expect_caller_done(91u, true);
    TEST_ASSERT_EQUAL_UINT32(1u, caller.lanes);
    const uint64_t t0 = timer_get_count();
    bool alone = true;
    for (uint32_t k = 0; k < 20u; k++) {
        alone = cpu_par_begin(MAX_CPUS) == 1u && alone;
        cpu_par_end();
    }
    const bool slow = past(t0, 500u);
    hold.release = true;
    TEST_ASSERT_TRUE(alone);
    TEST_ASSERT_FALSE_MESSAGE(slow, "every step waited for the stuck worker");
    TEST_ASSERT_TRUE(cpu_par_stop_dead_loop(5000u));
    hold.mode = HOLD_NONE;
    expect_pool_works(WORKER_CPU);
}

#if defined(CONFIG_RACE_INJECT)
/* The caller is killed after it took the `asleep` of the first worker it
 * wakes, before the wake (#1772). The worker must still be woken: it is back
 * asleep, marked so, long before its own PAR_SLEEP_MS is over. */
static void test_caller_killed_while_it_wakes_a_worker(void)
{
    NEED_CPUS(3u);
    for (uint32_t round = 0; round < 3u; round++) {
        expect_pool_works(WORKER_CPU);
        uint64_t t0 = timer_get_count();
        while (!cpu_par_asleep_for_test(WORKER_CPU) && !past(t0, 5000u)) {
            task_sleep_ms(1);
        }
        TEST_ASSERT_TRUE_MESSAGE(cpu_par_asleep_for_test(WORKER_CPU), "the worker stays awake");

        /* Several ticks, so that with interrupts on the kill ends the caller. */
        race_inject_arm(RI_S3_PAR_WAKE, 50000u, 1u, CALLER_CPU);
        start_caller(MAX_CPUS, 92u);
        t0 = timer_get_count();
        while (race_inject_delays(RI_S3_PAR_WAKE) == 0 && !past(t0, 5000u)) {
            __asm__ volatile("" ::: "memory");
        }
        const bool held = race_inject_delays(RI_S3_PAR_WAKE) != 0;
        const bool in_window = held && !cpu_par_asleep_for_test(WORKER_CPU);
        const int rc = task_kill(caller.task, caller.generation);
        race_inject_disarm(RI_S3_PAR_WAKE);
        const bool stopped = cpu_par_stop_dead_loop(5000u);

        t0 = timer_get_count();
        while (!cpu_par_asleep_for_test(WORKER_CPU) && !past(t0, 5000u)) {
            task_sleep_ms(1);
        }
        const bool back = cpu_par_asleep_for_test(WORKER_CPU);
        uart_printf("  caller killed at a wake: in_window=%d kill rc=%d worker back=%d\n",
                    (int)in_window, rc, (int)back);
        if (!back) {
            task_sleep_wake(cpu_par_worker_for_test(WORKER_CPU));   /* what the caller owed it */
        }
        TEST_ASSERT_TRUE(in_window);
        TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, rc);
        TEST_ASSERT_TRUE(stopped);
        TEST_ASSERT_TRUE_MESSAGE(back, "the worker was never woken");
    }
    expect_pool_works(WORKER_CPU);
}
#endif

/* Workers killed all the time, both ways, at whatever they are doing. A test
 * goes on until enough kills hit a worker, some of them in a loop, or `ms`. */
static volatile bool chaos_done;
static volatile uint32_t chaos_kills;

static void chaos_entry(void *arg)
{
    (void)arg;
    uint32_t rnd = 1170u;
    while (!stop_all) {
        rnd = rnd * 1664525u + 1013904223u;
        struct task *w = cpu_par_worker_for_test(1u + (rnd >> 16) % (cpu_count - 1u));
        if (w != NULL) {
            const uint32_t generation = w->generation;
            const int rc = (rnd >> 28) & 1u ? task_kill(w, generation)
                                           : task_kill_deferring(w, generation);
            chaos_kills += rc == TASK_KILL_OK ? 1u : 0u;
        }
        task_sleep_ms(1u + (rnd >> 24) % 4u);
    }
    chaos_done = true;
}

/* Until enough kills hit a loop, or `ms`. On a busy host the time can end it with
 * no loop redone, which is no failure: test_worker_terminated_in_a_chunk makes
 * that case happen every time. */
static bool chaos_goes_on(uint64_t t0, uint32_t kills, uint32_t redone, uint32_t ms)
{
    return (chaos_kills < kills || stats_now().lost < redone) && !past(t0, ms);
}

static void test_workers_killed_at_random(void)
{
    NEED_CPUS(3u);
    cpu_par_reset_stats();
    stop_all = chaos_done = false;
    chaos_kills = 0;
    TEST_ASSERT_NOT_NULL(start_task("par_chaos", chaos_entry, NULL, CALLER_CPU,
                                    TASK_PRIORITY_HIGH));
    const uint64_t t0 = timer_get_count();
    uint32_t loops = 0;
    bool ok = true;
    /* Not every redone loop had an item missing: the worker may have died after
     * its last one. So several. */
    while (ok && chaos_goes_on(t0, 60u, 6u, 3000u)) {
        (void)cpu_par_begin(MAX_CPUS);
        for (uint32_t k = 0; ok && k < 8u; k++) {
            loops++;
            ok = run_loop(&board, loops, ITEMS, 1u) && board_ok(&board, loops, ITEMS, false);
        }
        cpu_par_end();
    }
    stop_all = true;
    TEST_ASSERT_TRUE(test_wait_flag("chaos done", &chaos_done, TEST_WAIT_S(10)) >= 0);
    const struct cpu_par_stats s = stats_now();
    uart_printf("  cpu_par random kills: %u kills in %u loops, %u loops redone, "
                "%u workers created\n", chaos_kills, loops, s.lost, s.spawned);
    TEST_ASSERT_TRUE_MESSAGE(ok, "a loop with a killed worker was wrong");
    TEST_ASSERT_TRUE(chaos_kills >= 20u);
    TEST_ASSERT_TRUE(s.spawned >= 20u);
    expect_pool_works(WORKER_CPU);
}

/* ---- The forward pass ---- */

/* Each step runs the model once on one thread and once for each of `threads`.
 * x86-64 computes floats in software, 0.1 to 0.2 s for a run, so these are few;
 * the host test (golden.rs) compares all 11 steps of the recording. */
#define GOLDEN_STEPS 4u
static const uint32_t all_cpus = MAX_CPUS;

static int32_t golden_steps(const uint32_t *threads, size_t n, size_t steps)
{
    return rust_slm_golden_threads(0u, slm_golden_greedy_start,
                                   (size_t)(slm_golden_greedy_end - slm_golden_greedy_start),
                                   threads, n, steps);
}

static int32_t golden_threads(const uint32_t *threads, size_t n)
{
    return golden_steps(threads, n, GOLDEN_STEPS);
}

/* The model in slot 0; ops split down to single rows and heads. */
static void load_tiny(void)
{
    for (uint32_t i = 0; i < 4u; i++) {
        (void)rust_slm_session_close(i);
    }
    rust_slm_test_reset();
    TEST_ASSERT_EQUAL_INT(0, rust_slm_load((const uint8_t *)"tiny-qwen2", slm_golden_tiny_start,
                                           (size_t)(slm_golden_tiny_end - slm_golden_tiny_start)));
    rust_slm_test_par_grain(1u);
}

static void unload_tiny(void)
{
    rust_slm_test_par_grain(0u);
    for (uint32_t i = 0; i < 4u; i++) {
        (void)rust_slm_session_close(i);
    }
    rust_slm_test_reset();
}

static struct {
    volatile int32_t rc;
    volatile bool done;
} unload;

static void unload_entry(void *arg)
{
    (void)arg;
    unload.rc = rust_slm_unload(0u);
    unload.done = true;
}

/* Count frees of the tiny model's weights. The number of free pages does not
 * tell: tasks of other suites end at any time and give their stacks back. */
static void watch_the_model(void)
{
    const size_t size = (size_t)(slm_golden_tiny_end - slm_golden_tiny_start);
    slm_watch_frees_for_test((size + 4095u) / 4096u);
}

static void start_unload(void)
{
    unload.rc = -99;
    unload.done = false;
    TEST_ASSERT_NOT_NULL(start_task("par_unload", unload_entry, NULL, 0u,
                                    TASK_PRIORITY_NORMAL));
}

/* `slm unload` while a worker is in a chunk. The worker stands for one that
 * reads the model: the pool does not know what a loop reads. A dead caller's
 * worker keeps the pages until it is done, or for good if that takes too long;
 * a live caller's is on another model and is not waited for. */
static void test_unload_waits_for_a_dead_callers_worker(void)
{
    NEED_CPUS(3u);
    for (uint32_t round = 0; round < 3u; round++) {
        const bool dead = round < 2u, too_long = round == 1u;
        load_tiny();
        start_held_caller(HOLD_SPIN, 80u + round);
        if (dead) {
            TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(caller.task, caller.generation));
        }
        watch_the_model();
        start_unload();
        if (dead) {
            task_sleep_ms(100);
        } else {
            (void)test_wait_flag("unload beside a live caller", &unload.done, TEST_WAIT_S(5));
        }
        const bool early = unload.done;
        const bool freed_early = slm_watched_frees_for_test() != 0;
        if (too_long) {
            TEST_ASSERT_TRUE(test_wait_flag("unload gave up", &unload.done, TEST_WAIT_S(5)) >= 0);
        }
        hold.release = true;
        TEST_ASSERT_TRUE(test_wait_flag("unload done", &unload.done, TEST_WAIT_S(5)) >= 0);
        const bool freed = slm_watched_frees_for_test() != 0;
        uart_printf("  cpu_par unload, %s caller%s: %s while the worker ran, then %s\n",
                    dead ? "dead" : "live", too_long ? ", worker stuck" : "",
                    freed_early ? "freed" : "kept", freed ? "freed" : "kept");
        if (!dead) {
            expect_caller_done(80u + round, true);
        }
        hold.mode = HOLD_NONE;
        TEST_ASSERT_EQUAL_INT(0, unload.rc);
        TEST_ASSERT_EQUAL_INT(dead ? 0 : 1, early ? 1 : 0);
        TEST_ASSERT_TRUE_MESSAGE(freed_early == !dead, "freed under a running worker");
        TEST_ASSERT_TRUE(freed == !too_long);
        expect_pool_works(WORKER_CPU);
    }
    unload_tiny();
}

static void test_logits_same_bits_for_any_threads(void)
{
    /* 64 is the most `--threads` takes. */
    static const uint32_t threads[] = { 2u, 3u, 4u, 64u };
    const uint32_t n = sizeof(threads) / sizeof(threads[0]);
    load_tiny();
    for (uint32_t mode = 0; mode < 2u; mode++) {
        if (!cpu_par_set_wait(mode == 0 ? CPU_PAR_WAIT_SPIN : CPU_PAR_WAIT_WFE)) {
            continue;
        }
        cpu_par_reset_stats();
        const int32_t rc = golden_threads(threads, n);
        const struct cpu_par_stats s = stats_now();
        (void)cpu_par_set_wait(CPU_PAR_WAIT_SPIN);
        uart_printf("  cpu_par logits, %s: rc %d, %u threaded steps, %u loops shared, "
                    "%u posts taken back\n", mode == 0 ? "spin" : "wfe", (int)rc, s.steps,
                    s.loops, s.revoked);
        TEST_ASSERT_EQUAL_INT(0, rc);
        if (cpu_count > 1u) {
            /* All of them, and none of the one-thread steps. */
            TEST_ASSERT_EQUAL_UINT32(n * GOLDEN_STEPS, s.steps);
            TEST_ASSERT_TRUE(s.loops >= s.steps);
        }
    }
    unload_tiny();
}

/* The real grain, which leaves the small ops of this model whole and gives the
 * larger ones chunks of 56 to 113 rows and a shorter last one (golden.rs has
 * the sizes): a chunk that starts at the wrong row shows only here. */
static void test_logits_same_bits_with_many_rows_per_chunk(void)
{
    NEED_CPUS(2u);
    static const uint32_t threads = 4u;
    load_tiny();
    rust_slm_test_par_grain(0u);
    (void)rust_slm_test_par_later_chunks();
    const int32_t rc = golden_steps(&threads, 1u, 2u);
    const uint32_t later = rust_slm_test_par_later_chunks();
    uart_printf("  cpu_par logits, real grain: rc %d, %u later chunks of several rows\n",
                (int)rc, later);
    unload_tiny();
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(later > 0);
}

struct golden_job {
    volatile int32_t rc;
    volatile bool done;
};

static void golden_entry(void *arg)
{
    struct golden_job *j = arg;
    j->rc = golden_threads(&all_cpus, 1u);
    j->done = true;
}

/* From a secondary, and from two tasks at once. */
static void test_logits_from_secondary_and_two_tasks(void)
{
    NEED_CPUS(3u);
    static struct golden_job a, b;
    load_tiny();
    cpu_par_reset_stats();
    a = (struct golden_job){ .rc = -99 };
    TEST_ASSERT_NOT_NULL(start_task("par_gold", golden_entry, &a, CALLER_CPU,
                                    TASK_PRIORITY_NORMAL));
    TEST_ASSERT_TRUE(test_wait_flag("golden on a secondary", &a.done, TEST_WAIT_S(30)) >= 0);
    const struct cpu_par_stats s = stats_now();
    TEST_ASSERT_EQUAL_INT(0, a.rc);
    TEST_ASSERT_TRUE(s.loops > 0);
    TEST_ASSERT_EQUAL_UINT32(0u, s.chunks[CALLER_CPU]);

    a = b = (struct golden_job){ .rc = -99 };
    TEST_ASSERT_NOT_NULL(start_task("par_gold1", golden_entry, &a, 1u, TASK_PRIORITY_NORMAL));
    TEST_ASSERT_NOT_NULL(start_task("par_gold2", golden_entry, &b, 2u, TASK_PRIORITY_NORMAL));
    TEST_ASSERT_TRUE(test_wait_flag("golden a", &a.done, TEST_WAIT_S(60)) >= 0);
    TEST_ASSERT_TRUE(test_wait_flag("golden b", &b.done, TEST_WAIT_S(60)) >= 0);
    TEST_ASSERT_EQUAL_INT(0, a.rc);
    TEST_ASSERT_EQUAL_INT(0, b.rc);
    unload_tiny();
}

/* Prompts through the production call. Short, for x86-64 (GOLDEN_STEPS): a few
 * steps of prefill and of decode, for kills to land in both. */
#define PROMPT_TOKENS 5u
#define END_AT 2u
static struct {
    uint32_t session;
    uint32_t ids[64];
    volatile uint32_t count;
    volatile uint32_t end_at;       /* tokens after which `end_how` ends it */
    volatile uint32_t end_how;      /* 1 slm stop, 2 the poll: closed, Ctrl-C */
    volatile int32_t rc;
    volatile bool done;
} prompt;

static int32_t prompt_cb(void *user, uint32_t id, const uint8_t *bytes, size_t len)
{
    (void)user;
    (void)bytes;
    (void)len;
    if (prompt.count < 64u) {
        prompt.ids[prompt.count] = id;
    }
    prompt.count++;
    if (prompt.end_how == 1u && prompt.count == prompt.end_at) {
        (void)rust_slm_stop(prompt.session);
    }
    return 1;
}

static int32_t prompt_poll(void *user)
{
    (void)user;
    return prompt.end_how == 2u && prompt.count >= prompt.end_at ? 1 : 0;
}

static int32_t run_prompt(uint32_t session, uint32_t end_how)
{
    (void)rust_slm_session_reset(session);
    prompt.session = session;
    prompt.count = 0;
    prompt.end_at = END_AT;
    prompt.end_how = end_how;
    return rust_slm_prompt_ex(session, (const uint8_t *)"The", 3u, SLM_PROMPT_RAW,
                              PROMPT_TOKENS, prompt_cb, prompt_poll, NULL);
}

static uint32_t want_ids[64], want_count;

/* -1 on failure, which every prompt on it then reports. */
static int32_t open_session(uint32_t threads)
{
    const int32_t s = rust_slm_golden_open_greedy(0u, 64u);
    return s >= 0 && rust_slm_session_configure((uint32_t)s, SLM_GPU_CPU, threads) == 0
               ? s : -1;
}

/* The same tokens as one thread gave. */
static void expect_full_prompt(uint32_t session)
{
    TEST_ASSERT_EQUAL_INT(0, run_prompt(session, 0u));
    TEST_ASSERT_EQUAL_UINT32(want_count, prompt.count);
    TEST_ASSERT_EQUAL_MEMORY(want_ids, prompt.ids, want_count * sizeof(want_ids[0]));
}

static void load_tiny_with_reference(void)
{
    load_tiny();
    const int32_t one = open_session(1u);
    TEST_ASSERT_EQUAL_INT(0, run_prompt((uint32_t)one, 0u));
    want_count = prompt.count;
    memcpy(want_ids, prompt.ids, sizeof(want_ids));
    TEST_ASSERT_TRUE_MESSAGE(want_count > END_AT && want_count <= 64u,
                             "the prompt is too short for these tests");
    TEST_ASSERT_EQUAL_INT(0, rust_slm_session_close((uint32_t)one));
}

static void test_prompts_stop_and_two_sessions(void)
{
    load_tiny_with_reference();
    const uint32_t a = (uint32_t)open_session(4u), b = (uint32_t)open_session(3u);
    cpu_par_reset_stats();
    for (uint32_t how = 1u; how <= 2u; how++) {
        TEST_ASSERT_EQUAL_INT(0, run_prompt(a, how));
        TEST_ASSERT_EQUAL_UINT32(END_AT, prompt.count);
        TEST_ASSERT_EQUAL_MEMORY(want_ids, prompt.ids, END_AT * sizeof(want_ids[0]));
        TEST_ASSERT_EQUAL_UINT32(1u, cpu_par_lanes());
        expect_full_prompt(b);
        expect_full_prompt(a);
    }
    TEST_ASSERT_TRUE(cpu_count < 2u || stats_now().loops > 0);
    TEST_ASSERT_TRUE(test_wait_until("workers asleep after the prompts", nobody_awake, NULL,
                                     TEST_WAIT_S(2)) >= 0);
    unload_tiny();
}

static void prompt_entry(void *arg)
{
    prompt.rc = run_prompt((uint32_t)(uintptr_t)arg, 0u);
    prompt.done = true;
}

/* A prompt killed by force in a forward step because its workers do not
 * finish (#1641): another session's prompt runs, with the same tokens, and
 * `slm unload` keeps the model until the workers are out of it. */
static void test_forced_kill_with_workers_in_the_model(void)
{
    NEED_CPUS(3u);
    load_tiny_with_reference();
    const int32_t lost = open_session(4u), other = open_session(4u);
    TEST_ASSERT_TRUE(lost >= 0 && other >= 0);
    cpu_par_hold_for_test(CPU_PAR_HOLD_WORKER);
    prompt.done = false;
    struct task *t = task_create("par_prompt", prompt_entry, (void *)(uintptr_t)lost);
    TEST_ASSERT_NOT_NULL(t);
    const uint32_t generation = t->generation;
    task_set_affinity(t, CALLER_CPU);
    scheduler_add_task(t);
    uint64_t t0 = timer_get_count();
    while (!cpu_par_held_for_test() && !past(t0, 5000u)) {
        task_sleep_ms(1);
    }
    const bool held = cpu_par_held_for_test();
    const int rc = task_kill_deferring_wait(t, generation, 100u);
    const bool finished = prompt.done;

    t0 = timer_get_count();
    const int32_t next = held ? run_prompt((uint32_t)other, 0u) : -99;
    const uint32_t ms = (uint32_t)((timer_get_count() - t0) * 1000u / timer_get_frequency());
    const bool same = prompt.count == want_count &&
                      memcmp(want_ids, prompt.ids, want_count * sizeof(want_ids[0])) == 0;
    const int32_t closed = rust_slm_session_close((uint32_t)lost) |
                           rust_slm_session_close((uint32_t)other);
    watch_the_model();
    start_unload();
    task_sleep_ms(100);
    const bool early = unload.done || slm_watched_frees_for_test() != 0;
    cpu_par_hold_for_test(CPU_PAR_HOLD_NONE);
    TEST_ASSERT_TRUE(test_wait_flag("unload done", &unload.done, TEST_WAIT_S(5)) >= 0);
    const bool freed = slm_watched_frees_for_test() != 0;
    uart_printf("  cpu_par forced kill: held %d, kill %d, next prompt %d in %u ms, unload %d: "
                "%s while the workers ran, then %s\n", held, rc, (int)next, ms,
                (int)unload.rc, early ? "freed" : "kept", freed ? "freed" : "kept");
    TEST_ASSERT_TRUE_MESSAGE(held, "no worker got into the forward step");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_FORCED, rc);
    TEST_ASSERT_FALSE(finished);
    TEST_ASSERT_EQUAL_INT(0, next);
    TEST_ASSERT_TRUE_MESSAGE(same, "wrong tokens beside the stuck workers");
    TEST_ASSERT_EQUAL_INT(0, closed);
    TEST_ASSERT_EQUAL_INT(0, unload.rc);
    TEST_ASSERT_FALSE_MESSAGE(early, "freed under a running worker");
    TEST_ASSERT_TRUE(freed);
    expect_pool_works(WORKER_CPU);
    unload_tiny();
}

/* A threaded prompt killed at varying points: the next one runs, with the same
 * tokens, and the pool is free. */
#define KILLS 6u
static void test_threaded_prompt_killed(void)
{
    NEED_CPUS(2u);
    load_tiny_with_reference();
    const uint32_t s = (uint32_t)open_session(4u);
    /* How long a whole prompt takes, to spread the kills over it. */
    uint64_t t0 = timer_get_count();
    expect_full_prompt(s);
    const uint64_t whole = timer_get_count() - t0;
    cpu_par_reset_stats();
    uint32_t inside = 0, by_time = 0;
    for (uint32_t i = 0; i < KILLS; i++) {
        prompt.done = false;
        prompt.count = 0;
        struct task *t = task_create("par_prompt", prompt_entry, (void *)(uintptr_t)s);
        TEST_ASSERT_NOT_NULL(t);
        const uint32_t generation = t->generation;
        task_set_affinity(t, CALLER_CPU);
        t0 = timer_get_count();
        scheduler_add_task(t);
        /* Even: at a point in time, which can be in the prefill. Odd: after a
         * number of tokens, so that some kills are in the decode however the
         * times vary. */
        if ((i & 1u) == 0) {
            while (timer_get_count() - t0 < whole * i / KILLS) {
            }
        } else {
            while (__atomic_load_n(&prompt.count, __ATOMIC_RELAXED) < (i + 1u) / 2u &&
                   !past(t0, 5000u)) {
            }
        }
        const int rc = task_kill_deferring(t, generation);
        TEST_ASSERT_TRUE(rc == TASK_KILL_OK || rc == TASK_KILL_GONE || rc == TASK_KILL_ALREADY);
        const bool in_decode = !prompt.done && prompt.count > 0;
        inside += in_decode ? 1u : 0u;
        by_time += in_decode && (i & 1u) == 0 ? 1u : 0u;
        expect_full_prompt(s);
    }
    const struct cpu_par_stats st = stats_now();
    uart_printf("  cpu_par killed prompts: %u of %u in the decode (%u by time), "
                "a whole one %u ms, %u pools reclaimed\n", inside, KILLS, by_time,
                (uint32_t)(whole * 1000u / timer_get_frequency()), st.reclaimed);
    TEST_ASSERT_TRUE(inside > 0);
    /* Every step had the pool: no prompt ran on one CPU unnoticed. */
    TEST_ASSERT_TRUE(st.steps > 0);
    TEST_ASSERT_EQUAL_UINT32(0u, st.busy);
    /* The prompt ends between two steps, so the pool was never left claimed. */
    TEST_ASSERT_EQUAL_UINT32(0u, st.reclaimed);
    TEST_ASSERT_EQUAL_UINT32(0u, st.lost);
    unload_tiny();
}

/* The model's own loops with workers dying under them. */
static void test_logits_with_workers_killed(void)
{
    NEED_CPUS(3u);
    load_tiny();
    cpu_par_reset_stats();
    stop_all = chaos_done = false;
    chaos_kills = 0;
    TEST_ASSERT_NOT_NULL(start_task("par_chaos", chaos_entry, NULL, CALLER_CPU,
                                    TASK_PRIORITY_HIGH));
    int32_t rc = 0;
    const uint64_t t0 = timer_get_count();
    while (rc == 0 && chaos_goes_on(t0, 20u, 2u, 2000u)) {
        rc = golden_threads(&all_cpus, 1u);
    }
    stop_all = true;
    TEST_ASSERT_TRUE(test_wait_flag("chaos done", &chaos_done, TEST_WAIT_S(10)) >= 0);
    uart_printf("  cpu_par logits under kills: rc %d, %u kills, %u loops redone\n",
                (int)rc, chaos_kills, stats_now().lost);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(chaos_kills > 0);
    unload_tiny();
}

int test_suite_cpu_par(void)
{
    UnityBegin("Loops and the SLM forward pass on several CPUs (#1170)");

    RUN_TEST(test_every_item_once_for_any_split);
    RUN_TEST(test_all_cpus_take_part);
    RUN_TEST(test_a_failed_item_fails_the_loop);
    RUN_TEST(test_serial_cases_and_nesting);
    RUN_TEST(test_caller_on_a_secondary);
    RUN_TEST(test_caller_migrates_in_a_step);
    RUN_TEST(test_two_callers_share_one_pool);
    RUN_TEST(test_isolated_cpu_is_left_out);
    RUN_TEST(test_workers_sleep_when_idle);
    RUN_TEST(test_others_run_during_a_long_step);
    RUN_TEST(test_slow_worker_is_waited_for);
    RUN_TEST(test_preempted_worker_is_waited_for);
    RUN_TEST(test_worker_shell_kill);
    RUN_TEST(test_worker_lua_kill);
    RUN_TEST(test_worker_terminated_in_a_chunk);
    RUN_TEST(test_worker_cpu_stops);
    RUN_TEST(test_cpu_stops_with_the_worker_preempted);
    RUN_TEST(test_caller_terminated_in_a_loop);
    RUN_TEST(test_dead_callers_loop_stops_early);
    RUN_TEST(test_caller_terminated_in_begin_and_end);
    RUN_TEST(test_worker_cannot_be_created);
    RUN_TEST(test_worker_refused_by_its_cpu);
    RUN_TEST(test_stop_dead_loop_during_a_takeover);
    RUN_TEST(test_next_caller_with_a_stuck_worker);
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_caller_killed_while_it_wakes_a_worker);
#endif
    RUN_TEST(test_workers_killed_at_random);
    RUN_TEST(test_unload_waits_for_a_dead_callers_worker);
    RUN_TEST(test_logits_same_bits_for_any_threads);
    RUN_TEST(test_logits_same_bits_with_many_rows_per_chunk);
    RUN_TEST(test_logits_from_secondary_and_two_tasks);
    RUN_TEST(test_prompts_stop_and_two_sessions);
    RUN_TEST(test_threaded_prompt_killed);
    RUN_TEST(test_forced_kill_with_workers_in_the_model);
    RUN_TEST(test_logits_with_workers_killed);
#if defined(FAULT_DUMP_SELFTEST)
    RUN_TEST(test_workers_on_cpus_that_stop);
#endif

    /* A failed assert leaves its test early: let everything go. */
    stop_all = true;
    cpu_par_hold_for_test(CPU_PAR_HOLD_NONE);
    hold.release = true;
    hog.out = true;
    task_sleep_ms(50);
    hold.mode = HOLD_NONE;
    for (uint32_t c = 0; c < MAX_CPUS; c++) {
        cpu_par_cpu_back_for_test(c);
    }
    unload_tiny();
    cpu_par_reset_stats();
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
