/*
 * test_sched_lifecycle.c - migration and task-lifecycle reproductions
 * (scheduler-correctness gauntlet S3, epic #1365).
 *
 * #1241: sched_migrate_task must never leave task->assigned_cpu naming a CPU
 *        whose run queue does not hold the (READY, queued) task. A remove or
 *        terminate locks rq_lock[assigned_cpu], so a wrong value leaves the
 *        task queued, and a TERMINATED task at a queue head panics
 *        pick_next_task.
 * #1147: killing a task blocked in a wait (pi_mutex wait queue, sleep queue,
 *        IPC message-queue send or receive wait list) must not leave the
 *        destroyed slot linked in that wait, where the next wake (unlock,
 *        deadline, send, receive) makes the dead slot READY and queues it.
 *        Three killers are covered: the shell's `kill` (cmd_kill), Lua's
 *        slm.task_kill, and the force-terminate of an unfinished task
 *        (scheduler_terminate_task + task_destroy, as bench_kernel.c's
 *        reap_unfinished and workloads.c do).
 *
 * Every test runs with cpu_count >= 4 (QEMU default) and occupies CPUs 1-3
 * with HIGH-priority tasks that never call schedule() while the state under
 * test is checked, so no CPU picks the LOW-priority task being examined; the
 * QEMU test kernel does not preempt secondaries (SECONDARY_PREEMPT=OFF), and
 * where it does (Pi 5, Jetson) a preempted holder is re-queued ahead of the
 * LOW task and picked again.
 *
 * Each test prints one summary line with its counts ("s3-..."), which the
 * gauntlet evidence quotes.
 */

#include "unity.h"
#include "config.h"
#include "test_harness.h"
#include "test_wait.h"
#include "task.h"
#include "sched.h"
#include "sched_test_release.h"
#include "smp.h"
#include "timer.h"
#include "spinlock.h"
#include "pi_mutex.h"
#include "ipc.h"
#include "uart.h"
#include "shell_internal.h"
#include "race_points_s3.h"
#include "lua_slm.h"
#include "sched_policy.h"
#include "slm_ffi.h"
#if !defined(PLATFORM_X86_64)
#include "gic.h"
#endif
#include <stdint.h>
#include <stdbool.h>

#if defined(PLATFORM_X86_64)
#define S3_RELAX() __asm__ volatile("pause" ::: "memory")
#else
#define S3_RELAX() __asm__ volatile("yield" ::: "memory")
#endif

/* sched.h defines it; the fallback lets this file build on the old tree
 * of the reproductions (benchmark plus hooks), which lacks it. */
#ifndef SCHED_AFFINITY_TRANSIT_US
#define SCHED_AFFINITY_TRANSIT_US 100000u
#endif

#define S3_LD(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define S3_ST(p, v)  __atomic_store_n((p), (v), __ATOMIC_RELEASE)

/* Spin (no schedule) until cond or `us` microseconds; `ok` gets the result. */
#define S3_SPIN_UNTIL(ok, cond, us) do {                                   \
    uint64_t s3_t0_ = timer_get_count();                                   \
    uint64_t s3_span_ = timer_get_frequency() * (uint64_t)(us) / 1000000u; \
    while (!((ok) = (cond)) && timer_get_count() - s3_t0_ < s3_span_) {    \
        S3_RELAX();                                                        \
    }                                                                      \
} while (0)

/* Yield (lets this CPU's tick and other tasks run) until cond or `us`. */
#define S3_YIELD_UNTIL(ok, cond, us) do {                                  \
    uint64_t s3_t0_ = timer_get_count();                                   \
    uint64_t s3_span_ = timer_get_frequency() * (uint64_t)(us) / 1000000u; \
    while (!((ok) = (cond)) && timer_get_count() - s3_t0_ < s3_span_) {    \
        yield();                                                           \
    }                                                                      \
} while (0)

static bool s3_enough_cpus(void)
{
    return cpu_count >= 4 && cpu_id() == 0;
}

/* ============================================================================
 * Holders: occupy a CPU without ever calling schedule().
 * ============================================================================ */

static volatile uint32_t s3_hold_stop;
static volatile uint32_t s3_hold_running[MAX_CPUS];

static void s3_holder(void *arg)
{
    uint32_t cpu = (uint32_t)(uintptr_t)arg;
    S3_ST(&s3_hold_running[cpu], 1u);
    while (!S3_LD(&s3_hold_stop)) {
        S3_RELAX();
    }
    S3_ST(&s3_hold_running[cpu], 0u);
}

static struct task *s3_hold_start(uint32_t cpu)
{
    S3_ST(&s3_hold_running[cpu], 0u);
    struct task *h = task_create_with_priority("s3_hold", s3_holder,
                                               (void *)(uintptr_t)cpu,
                                               TASK_PRIORITY_HIGH);
    if (!h) {
        return NULL;
    }
    h->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(h, cpu);
    { bool s3_ign_; S3_YIELD_UNTIL(s3_ign_, S3_LD(&s3_hold_running[cpu]) != 0, 1000000u); (void)s3_ign_; }
    return h;
}

static void s3_reap(const char *what, struct task *t)
{
    if (!t) {
        return;
    }
    if (test_wait_task_terminated(what, t, TEST_WAIT_S(2)) < 0 &&
        t->state != TASK_TERMINATED) {
        scheduler_terminate_task(t);
    }
    task_destroy(t);
}

/* Hold every CPU from `first` to cpu_count - 1. On a board with more than
 * four CPUs (jetson-nano-2 has six) the CPUs a test leaves idle steal from
 * the others' deques (WORK_STEALING=ON there) and run the task under test,
 * which then exits and is on no queue: seen as "T on no queue" on
 * jetson-nano-2, reproduced in QEMU with six CPUs (T ran on CPUs 4 and 5
 * with stealing on, never with it off). Returns how many were started;
 * h[] has MAX_CPUS entries, NULL where none was. */
static uint32_t s3_hold_from(struct task **h, uint32_t first)
{
    uint32_t n = 0;
    for (uint32_t c = first; c < cpu_count && c < MAX_CPUS; c++) {
        h[n] = s3_hold_start(c);
        if (!h[n]) {
            break;
        }
        n++;
    }
    return n;
}

/* Stop every holder (the flag is shared) and reclaim them. */
static void s3_hold_stop_all(struct task **h, uint32_t n)
{
    S3_ST(&s3_hold_stop, 1u);
    for (uint32_t i = 0; i < n; i++) {
        s3_reap("s3_hold", h[i]);
        h[i] = NULL;
    }
    S3_ST(&s3_hold_stop, 0u);
}

/* A task the tests never expect to run; if it does, it records the CPU it
 * ran on (s3_target_cpu, s3_target_cpus bit mask) and returns. */
static volatile uint32_t s3_target_ran;
static volatile uint32_t s3_target_cpu;
static volatile uint32_t s3_target_cpus;
static void s3_target_entry(void *arg)
{
    (void)arg;
    uint32_t cpu = cpu_id();
    S3_ST(&s3_target_cpu, cpu);
    __atomic_fetch_or(&s3_target_cpus, 1u << (cpu & 31u), __ATOMIC_RELAXED);
    __atomic_fetch_add(&s3_target_ran, 1u, __ATOMIC_RELEASE);
}

/* ============================================================================
 * Movers: call sched_migrate_task on one task when told to.
 * ============================================================================ */

static volatile uint32_t s3_mv_stop;
static struct task *volatile s3_mv_task;
static volatile uint32_t s3_mv_running[MAX_CPUS];
static volatile uint32_t s3_mv_round[MAX_CPUS];   /* round to run */
static volatile uint32_t s3_mv_done[MAX_CPUS];    /* last round finished */
static volatile uint32_t s3_mv_target[MAX_CPUS];  /* forced mode: one target */
static volatile uint32_t s3_mv_count;             /* stress: migrations per round */
static volatile int s3_mv_rc[MAX_CPUS];

/* Forced mode (count 0): one sched_migrate_task(task, target) per round.
 * Stress mode (count N): N migrations per round to pseudo-random targets in
 * 1..3. Never calls schedule() while running. */
static void s3_mover(void *arg)
{
    uint32_t cpu = (uint32_t)(uintptr_t)arg;
    uint32_t seen = 0;
    uint32_t rng = 0x9E3779B9u ^ (cpu * 0x85EBCA6Bu);
    S3_ST(&s3_mv_running[cpu], 1u);
    while (!S3_LD(&s3_mv_stop)) {
        uint32_t r = S3_LD(&s3_mv_round[cpu]);
        if (r == seen) {
            S3_RELAX();
            continue;
        }
        seen = r;
        struct task *t = s3_mv_task;
        uint32_t n = S3_LD(&s3_mv_count);
        if (n == 0) {
            s3_mv_rc[cpu] = sched_migrate_task(t, S3_LD(&s3_mv_target[cpu]));
        } else {
            for (uint32_t i = 0; i < n; i++) {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                (void)sched_migrate_task(t, 1u + rng % 3u);
            }
        }
        S3_ST(&s3_mv_done[cpu], r);
    }
    S3_ST(&s3_mv_running[cpu], 0u);
}

static struct task *s3_mover_start(uint32_t cpu)
{
    S3_ST(&s3_mv_running[cpu], 0u);
    s3_mv_round[cpu] = 0;
    s3_mv_done[cpu] = 0;
    struct task *m = task_create_with_priority("s3_mover", s3_mover,
                                               (void *)(uintptr_t)cpu,
                                               TASK_PRIORITY_HIGH);
    if (!m) {
        return NULL;
    }
    m->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(m, cpu);
    { bool s3_ign_; S3_YIELD_UNTIL(s3_ign_, S3_LD(&s3_mv_running[cpu]) != 0, 1000000u); (void)s3_ign_; }
    return m;
}

static void s3_mover_stop_all(struct task **m, uint32_t n)
{
    S3_ST(&s3_mv_stop, 1u);
    for (uint32_t i = 0; i < n; i++) {
        s3_reap("s3_mover", m[i]);
        m[i] = NULL;
    }
    S3_ST(&s3_mv_stop, 0u);
}

/* ============================================================================
 * #1241 forced: a mover delayed between its assigned_cpu snapshot and its
 * locks, while another mover takes the task to a third CPU.
 *
 *   T queued on CPU 1 (assigned_cpu 1). Mover A (CPU 1) calls
 *   sched_migrate_task(T, 2): reads old_cpu = 1, then RI_S3_MIGRATE_SNAPSHOT
 *   holds it for 5 ms. Meanwhile CPU 0 calls sched_migrate_task(T, 3): T moves
 *   to CPU 3's queue, assigned_cpu 3. Mover A then locks CPUs 1 and 2, finds
 *   T READY but not on CPU 1's queue, and (benchmark code) writes
 *   assigned_cpu = 2 while T sits on CPU 3's queue. scheduler_remove_task
 *   (and scheduler_terminate_task, which takes the same snapshot/lock/recheck
 *   path) then locks CPU 2, removes nothing, and leaves T queued on CPU 3.
 *
 * Observables, per iteration: (a) the queue holding T is not the one
 * assigned_cpu names; (b) after scheduler_remove_task, T is still queued.
 * The check uses remove rather than terminate so a failing iteration leaves
 * a READY task behind, not a TERMINATED one: CPU 3's next tick would panic
 * in pick_next_task on a TERMINATED queue head (seen on the benchmark code
 * with terminate here, 3 of 3 iterations then the panic), ending the run
 * before the rate is counted.
 * CPU 0 runs the whole iteration with IRQs masked so it never schedules
 * (and so never steals T); CPUs 2 to cpu_count - 1 are held (s3_hold_from);
 * CPU 1 runs mover A. With every CPU busy T must never run: a run is counted
 * as `ran` and fails the test, as in the stress test. With WORK_STEALING=ON
 * the held CPUs also get a queued filler (s3_fill_held), or a tick on one
 * of them could steal T off CPU 1 or CPU 2 mid-iteration: not a failure of
 * these assertions, but an iteration that no longer runs the interleaving
 * above (sched-1 S3 r5).
 * ============================================================================ */
#if defined(CONFIG_RACE_INJECT)
#define S3_1241_ITERS     100u
#define S3_1241_DELAY_US  5000u

static struct task *s3_fill_start(uint32_t cpu);
static uint32_t s3_fill_stop_all(struct task **f, uint32_t n);

/* WORK_STEALING=ON: one pinned LOW filler queued on each held CPU (2 and
 * up), so none of them has an empty run queue. A held CPU's holder is
 * running, so it is on no queue; without a filler a timer tick's
 * schedule() on that CPU looks for a task to steal before it re-queues the
 * holder, and takes T (sched-1 S3 r5: CPU 2 stole T in about half the QEMU
 * runs of test_migrate_follows_unlocked_mover). The holders are HIGH, so
 * the fillers never run while the test runs. Returns the fillers started;
 * none without WORK_STEALING. */
static uint32_t s3_fill_held(struct task **fill)
{
    uint32_t n = 0;
#if CONFIG_WORK_STEALING
    for (uint32_t c = 2; c < cpu_count && c < MAX_CPUS; c++) {
        fill[n] = s3_fill_start(c);
        if (fill[n]) {
            n++;
        }
    }
#else
    (void)fill;
#endif
    return n;
}

static uint32_t s3_fill_expected(void)
{
#if CONFIG_WORK_STEALING
    return cpu_count > 2u ? cpu_count - 2u : 0u;
#else
    return 0u;
#endif
}

static void test_migrate_third_cpu_keeps_assigned_cpu(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *mover[1] = { s3_mover_start(1) };
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(mover[0]);
    struct task *fill[MAX_CPUS] = { NULL };
    uint32_t n_fill = s3_fill_held(fill);
    TEST_ASSERT_TRUE_MESSAGE(n_fill == s3_fill_expected(), "fillers started");
    S3_ST(&s3_mv_count, 0u);
    s3_mv_target[1] = 2;

    /* entered: CPU 0 called sched_migrate_task while mover A was inside its
     * delay (between its assigned_cpu snapshot and its rq_locks), the
     * interleaving #1241 needs. overlapped: CPU 0's call also returned
     * before A's did; on the benchmark code it always does, with the fix A
     * holds T's wait_lock across the window, so CPU 0's call waits for A
     * and this counts only the gap between A's unlock and its done store. */
    uint32_t in_window = 0, entered = 0, mismatch = 0, left_queued = 0, lost = 0;
    uint32_t setup_fail = 0;
    /* ran: T on no queue because it was picked and ran to completion (its
     * entry recorded the run, and it is TERMINATED). It is accounted for, not
     * dropped; lost is T on no queue without having run. */
    uint32_t ran = 0;
    uint32_t ran0 = S3_LD(&s3_target_ran);
    S3_ST(&s3_target_cpus, 0u);

    for (uint32_t it = 1; it <= S3_1241_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        s3_mv_task = t;
        uint32_t ran_before = S3_LD(&s3_target_ran);

        irq_flags_t flags = irq_save();
        scheduler_add_task_to_cpu(t, 1);
        race_inject_arm(RI_S3_MIGRATE_SNAPSHOT, S3_1241_DELAY_US, 1, 1);
        S3_ST(&s3_mv_round[1], it);

        /* Mover A is inside its window once its delay is claimed. */
        bool armed; S3_SPIN_UNTIL(armed, race_inject_delays(RI_S3_MIGRATE_SNAPSHOT) >= 1,
                                   1000000u);
        if (armed && S3_LD(&s3_mv_done[1]) != it) {
            entered++;
        }
        (void)sched_migrate_task(t, 3);
        if (armed && S3_LD(&s3_mv_done[1]) != it) {
            in_window++;
        }
        bool done; S3_SPIN_UNTIL(done, S3_LD(&s3_mv_done[1]) == it, 2000000u);
        race_inject_disarm(RI_S3_MIGRATE_SNAPSHOT);
        if (!armed || !done) {
            setup_fail++;
        }

        int q = sched_test_find_queued(t);
        uint32_t a = t->assigned_cpu;
        bool t_ran = S3_LD(&s3_target_ran) != ran_before;
        if (q < 0 && t_ran) {
            /* Wait (bounded) for its exit to publish TERMINATED. */
            bool term; S3_SPIN_UNTIL(term, S3_LD(&t->state) == TASK_TERMINATED, 100000u);
            ran++;
            if (ran <= 3) {
                uart_printf("  s3-1241 it=%u: T ran on cpu%u and exited "
                            "(state=%d, assigned_cpu=%u, terminated=%d)\n",
                            it, S3_LD(&s3_target_cpu), (int)t->state, a, term);
            }
            if (!term) {
                lost++;
            }
        } else if (q < 0) {
            lost++;
            if (lost <= 3) {
                uart_printf("  s3-1241 it=%u: T on no queue and never ran "
                            "(state=%d, assigned_cpu=%u)\n", it, (int)t->state, a);
            }
        } else if ((uint32_t)q != a) {
            mismatch++;
            if (mismatch <= 3) {
                uart_printf("  s3-1241 it=%u: T on cpu%d's queue, assigned_cpu=%u\n",
                            it, q, a);
            }
        }

        scheduler_remove_task(t);
        int q2 = sched_test_find_queued(t);
        if (q2 >= 0) {
            left_queued++;
            if (left_queued <= 3) {
                uart_printf("  s3-1241 it=%u: scheduler_remove_task left T on "
                            "cpu%d's queue (assigned_cpu=%u)\n",
                            it, q2, t->assigned_cpu);
            }
            (void)sched_test_dequeue(t, (uint32_t)q2);
        }
        scheduler_terminate_task(t);             /* T is on no queue now */
        irq_restore(flags);
        task_destroy(t);
        if (!done) {
            break;
        }
    }

    s3_mover_stop_all(mover, 1);
    s3_hold_stop_all(hold, n_hold);
    uint32_t fill_bad = s3_fill_stop_all(fill, n_fill);

    uart_printf("  s3-1241 forced: iterations=%u entered=%u in_window=%u mismatch=%u "
                "left_queued=%u lost=%u ran=%u setup_fail=%u target_ran=%u "
                "ran_cpus=0x%x fillers=%u cpus=%u\n",
                S3_1241_ITERS, entered, in_window, mismatch, left_queued, lost,
                ran, setup_fail, S3_LD(&s3_target_ran) - ran0,
                S3_LD(&s3_target_cpus), n_fill, cpu_count);
    TEST_ASSERT_TRUE_MESSAGE((setup_fail) == 0, "setup");
    TEST_ASSERT_TRUE_MESSAGE(entered >= S3_1241_ITERS / 2,
                             "window entered in at least half the iterations");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "T ran (a CPU was left free to steal it)");
    TEST_ASSERT_TRUE_MESSAGE((mismatch) == 0, "assigned_cpu names a queue that does not hold T");
    TEST_ASSERT_TRUE_MESSAGE((left_queued) == 0, "remove left T queued");
    TEST_ASSERT_TRUE_MESSAGE((lost) == 0, "T on no queue");
    TEST_ASSERT_TRUE_MESSAGE(fill_bad == 0, "a filler did not stop as expected");
}

/* ============================================================================
 * #1241 forced, unlocked mover: as above, but during mover A's delay CPU 0
 * moves T the way sched_try_steal and sched_rebalance do, without T's
 * wait_lock: off CPU 1's queue (sched_test_dequeue, under rq_lock[1]) and
 * onto CPU 3's (scheduler_add_task_to_cpu, which writes assigned_cpu 3 under
 * rq_lock[3]). Mover A then locks CPUs 1 and 2 with its snapshot old_cpu 1
 * while T is on CPU 3's queue.
 *
 * Benchmark code: A finds T READY and not on CPU 1's queue and writes
 * assigned_cpu = 2 with T on CPU 3's queue (`mismatch`). With the fix, A's
 * re-check under the locks sees assigned_cpu 3, retries from CPU 3 and
 * moves T to CPU 2: T ends on CPU 2's queue with assigned_cpu 2 and A's rc
 * is 0. Without that re-check the remove result alone would still keep
 * assigned_cpu right, but A would return 1 (not moved) and leave T on CPU
 * 3: `not_moved` counts that, so the test fails if the re-check is removed.
 *
 * Every counted iteration hits the window (sched-1 S3 r5): CPU 0's move
 * must have finished less than S3_1241_DELAY_US after CPU 0 armed A's
 * delay. A's delay starts after the arm and lasts S3_1241_DELAY_US, so the
 * move landed while A was still delayed, between its snapshot and its
 * locks (`in_delay`). An attempt that misses (CPU 0 slow, or A finished
 * first) is counted in `missed` and retried with a new T, up to
 * 2 * S3_1241_ITERS attempts; the test needs S3_1241_ITERS in-delay
 * iterations, and in each of them A must have followed T (`followed`: T
 * on CPU 2's queue, assigned_cpu 2, A's rc 0; T was on CPU 3 when CPU 0's
 * move returned, so only A's retry from CPU 3 can have put it there).
 *
 * With WORK_STEALING=ON each held CPU also gets a pinned LOW filler
 * (s3_fill_held), so its run queue is never empty: a running holder is not
 * on its queue, and a timer tick's schedule() on that CPU looks for a task
 * to steal before it re-queues the holder. Without the filler CPU 2 stole
 * T off CPU 3 in about half the QEMU runs; A then correctly returned 1 (T
 * in a thief's hands) and the iteration counted as `not_moved`. That
 * outcome is checked on its own by test_migrate_stolen_mid_migration.
 * ============================================================================ */
static void test_migrate_follows_unlocked_mover(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *mover[1] = { s3_mover_start(1) };
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(mover[0]);
    struct task *fill[MAX_CPUS] = { NULL };
    uint32_t n_fill = s3_fill_held(fill);
    TEST_ASSERT_TRUE_MESSAGE(n_fill == s3_fill_expected(), "fillers started");
    S3_ST(&s3_mv_count, 0u);
    s3_mv_target[1] = 2;

    const uint64_t delay_ticks =
        timer_get_frequency() * (uint64_t)S3_1241_DELAY_US / 1000000u;
    uint32_t attempts = 0, in_delay = 0, followed = 0, missed = 0;
    uint32_t mismatch = 0, not_moved = 0, left_queued = 0;
    uint32_t lost = 0, ran = 0, setup_fail = 0;
    uint64_t max_move_ticks = 0;
    uint32_t ran0 = S3_LD(&s3_target_ran);
    S3_ST(&s3_target_cpus, 0u);

    while (in_delay < S3_1241_ITERS && attempts < 2u * S3_1241_ITERS) {
        uint32_t it = ++attempts;
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        s3_mv_task = t;
        s3_mv_rc[1] = -100;
        uint32_t ran_before = S3_LD(&s3_target_ran);

        irq_flags_t flags = irq_save();
        scheduler_add_task_to_cpu(t, 1);
        uint64_t t_arm = timer_get_count();
        race_inject_arm(RI_S3_MIGRATE_SNAPSHOT, S3_1241_DELAY_US, 1, 1);
        S3_ST(&s3_mv_round[1], it);

        bool armed; S3_SPIN_UNTIL(armed, race_inject_delays(RI_S3_MIGRATE_SNAPSHOT) >= 1,
                                   1000000u);
        /* The unlocked move: what a thief or sched_rebalance does. */
        bool cpu0_moved = false;
        uint64_t move_ticks = 0;
        if (armed && S3_LD(&s3_mv_done[1]) != it && sched_test_dequeue(t, 1)) {
            scheduler_add_task_to_cpu(t, 3);
            cpu0_moved = true;
            move_ticks = timer_get_count() - t_arm;
        }
        bool hit = cpu0_moved && move_ticks < delay_ticks &&
                   S3_LD(&s3_mv_done[1]) != it;
        bool done; S3_SPIN_UNTIL(done, S3_LD(&s3_mv_done[1]) == it, 2000000u);
        race_inject_disarm(RI_S3_MIGRATE_SNAPSHOT);
        if (!armed || !done) {
            setup_fail++;
        }

        int q = sched_test_find_queued(t);
        uint32_t a = t->assigned_cpu;
        int mrc = s3_mv_rc[1];
        if (hit) {
            in_delay++;
            if (move_ticks > max_move_ticks) {
                max_move_ticks = move_ticks;
            }
        } else {
            missed++;
        }
        if (q < 0) {
            if (S3_LD(&s3_target_ran) != ran_before) {
                ran++;
            } else {
                lost++;
            }
        } else if ((uint32_t)q != a) {
            mismatch++;
            if (mismatch <= 3) {
                uart_printf("  s3-1241 unlocked it=%u: T on cpu%d's queue, "
                            "assigned_cpu=%u (A rc=%d)\n", it, q, a, mrc);
            }
        } else if (hit && q == 2 && mrc == 0) {
            followed++;
        } else if (hit) {
            not_moved++;
            if (not_moved <= 3) {
                uart_printf("  s3-1241 unlocked it=%u: T left on cpu%d "
                            "(target 2), A rc=%d\n", it, q, mrc);
            }
        }

        scheduler_remove_task(t);
        int q2 = sched_test_find_queued(t);
        if (q2 >= 0) {
            left_queued++;
            (void)sched_test_dequeue(t, (uint32_t)q2);
        }
        scheduler_terminate_task(t);
        irq_restore(flags);
        task_destroy(t);
        if (!done) {
            break;
        }
    }

    s3_mover_stop_all(mover, 1);
    s3_hold_stop_all(hold, n_hold);
    uint32_t fill_bad = s3_fill_stop_all(fill, n_fill);

    uint64_t freq = timer_get_frequency();
    uint32_t max_move_us = freq ? (uint32_t)(max_move_ticks * 1000000u / freq) : 0u;
    uart_printf("  s3-1241 unlocked: iterations=%u attempts=%u in_delay=%u "
                "followed=%u missed=%u max_move_us=%u delay_us=%u "
                "mismatch=%u not_moved=%u left_queued=%u lost=%u ran=%u "
                "setup_fail=%u target_ran=%u fillers=%u cpus=%u\n",
                S3_1241_ITERS, attempts, in_delay, followed, missed,
                max_move_us, S3_1241_DELAY_US, mismatch, not_moved,
                left_queued, lost, ran, setup_fail,
                S3_LD(&s3_target_ran) - ran0, n_fill, cpu_count);
    TEST_ASSERT_TRUE_MESSAGE((setup_fail) == 0, "setup");
    TEST_ASSERT_TRUE_MESSAGE(in_delay == S3_1241_ITERS,
                             "CPU 0's move landed inside A's delay in fewer than "
                             "S3_1241_ITERS attempts out of 2 * S3_1241_ITERS");
    TEST_ASSERT_TRUE_MESSAGE(followed == in_delay,
                             "A did not follow T in every in-delay iteration");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "T ran (a CPU was left free to steal it)");
    TEST_ASSERT_TRUE_MESSAGE((lost) == 0, "T on no queue");
    TEST_ASSERT_TRUE_MESSAGE((mismatch) == 0, "assigned_cpu names a queue that does not hold T");
    TEST_ASSERT_TRUE_MESSAGE((left_queued) == 0, "remove left T queued");
    TEST_ASSERT_TRUE_MESSAGE((not_moved) == 0, "migration did not follow T to its queue");
    TEST_ASSERT_TRUE_MESSAGE(fill_bad == 0, "a filler did not stop as expected");
}
#endif /* CONFIG_RACE_INJECT */

/* ============================================================================
 * #1241 natural rate: three movers (CPUs 1-3) migrate one READY task among
 * CPUs 1-3, no delay injected. After each round (every mover stopped), the
 * queue holding the task must be the one assigned_cpu names.
 * ============================================================================ */
#define S3_STRESS_ROUNDS   200u
#define S3_STRESS_PER_MV   40u

static void test_migrate_movers_stress_assigned_cpu(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *mover[3] = {
        s3_mover_start(1),
        s3_mover_start(2),
        s3_mover_start(3),
    };
    for (uint32_t i = 0; i < 3; i++) {
        TEST_ASSERT_NOT_NULL(mover[i]);
    }
    /* CPUs 4 and up (jetson-nano-2) would steal and run T: s3_hold_from. */
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 4);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == (cpu_count > 4u ? cpu_count - 4u : 0u),
                             "holders started");
    struct task *t = task_create_with_priority("s3_T", s3_target_entry, NULL,
                                               TASK_PRIORITY_LOW);
    TEST_ASSERT_NOT_NULL(t);
    s3_mv_task = t;
    S3_ST(&s3_mv_count, S3_STRESS_PER_MV);

    uint32_t mismatch = 0, lost = 0, stuck = 0, ran = 0;
    uint32_t ran_before = S3_LD(&s3_target_ran);
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(t, 1);
    for (uint32_t r = 1; r <= S3_STRESS_ROUNDS; r++) {
        for (uint32_t c = 1; c <= 3; c++) {
            S3_ST(&s3_mv_round[c], r);
        }
        bool done; S3_SPIN_UNTIL(done, S3_LD(&s3_mv_done[1]) == r &&
                                  S3_LD(&s3_mv_done[2]) == r &&
                                  S3_LD(&s3_mv_done[3]) == r, 2000000u);
        if (!done) {
            stuck++;
            break;
        }
        int q = sched_test_find_queued(t);
        if (q < 0) {
            if (S3_LD(&s3_target_ran) != ran_before) {
                ran++;              /* ran and exited: not dropped */
            } else {
                lost++;
            }
            break;
        }
        if ((uint32_t)q != t->assigned_cpu) {
            mismatch++;
            if (mismatch <= 3) {
                uart_printf("  s3-1241 stress round=%u: T on cpu%d's queue, "
                            "assigned_cpu=%u\n", r, q, t->assigned_cpu);
            }
            /* Put it back where assigned_cpu says, so later rounds start
             * from a consistent state. */
            (void)sched_test_dequeue(t, (uint32_t)q);
            scheduler_add_task_to_cpu(t, 1);
        }
    }
    S3_ST(&s3_mv_count, 0u);
    irq_restore(flags);
    s3_mover_stop_all(mover, 3);
    s3_hold_stop_all(hold, n_hold);

    scheduler_remove_task(t);
    int q2 = sched_test_find_queued(t);
    if (q2 >= 0) {
        (void)sched_test_dequeue(t, (uint32_t)q2);
    }
    scheduler_terminate_task(t);
    task_destroy(t);

    uart_printf("  s3-1241 stress: rounds=%u migrations=%u mismatch=%u lost=%u "
                "ran=%u stuck=%u left_after_remove=%d cpus=%u\n",
                S3_STRESS_ROUNDS, S3_STRESS_ROUNDS * 3u * S3_STRESS_PER_MV,
                mismatch, lost, ran, stuck, q2 >= 0 ? 1 : 0, cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, stuck);
    TEST_ASSERT_TRUE_MESSAGE(lost == 0, "T on no queue and never ran");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "T ran (a CPU was left free to steal it)");
    TEST_ASSERT_TRUE_MESSAGE((mismatch) == 0, "assigned_cpu names a queue that does not hold T");
    TEST_ASSERT_TRUE_MESSAGE(q2 < 0, "remove left T queued");
}

/* ============================================================================
 * #1147: kill (cmd_kill) of a task blocked in a wait, then the wake.
 * ============================================================================ */

/* Decimal text of v into buf (at least 11 bytes); returns its length. */
static int s3_utoa(char *buf, uint32_t v)
{
    char tmp[11];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0 && n < 10);
    for (int i = 0; i < n; i++) {
        buf[i] = tmp[n - 1 - i];
    }
    buf[n] = '\0';
    return n;
}

static int s3_kill_pid(uint32_t pid)
{
    char buf[12];
    (void)s3_utoa(buf, pid);
    char kill_s[] = "kill";
    char *argv[2] = { kill_s, buf };
    return cmd_kill(2, argv);
}

/* The killers under test. */
enum s3_killer {
    S3_KILLER_SHELL,        /* cmd_kill (`kill <pid>`) */
    S3_KILLER_LUA,          /* slm.task_kill(pid) in an admin Lua state */
    S3_KILLER_TERMINATE,    /* scheduler_terminate_task + task_destroy, as
                             * bench_kernel.c reap_unfinished and
                             * workloads.c reap an unfinished task */
};

static lua_State *s3_L;     /* admin state for S3_KILLER_LUA */

/* slm.task_kill(pid): 0 if it returned true, -1 if false, else the
 * lua_slm_dostring error. */
static int s3_lua_kill(uint32_t pid)
{
    if (!s3_L) {
        return -100;
    }
    static const char pre[] = "if not slm.task_kill(";
    static const char post[] = ") then error('refused') end";
    char script[sizeof(pre) + 12 + sizeof(post)];
    int n = 0;
    for (const char *c = pre; *c; c++) {
        script[n++] = *c;
    }
    n += s3_utoa(&script[n], pid);
    for (const char *c = post; *c; c++) {
        script[n++] = *c;
    }
    script[n] = '\0';
    return lua_slm_dostring(s3_L, script) == 0 ? 0 : -1;
}

static int s3_kill_with(enum s3_killer killer, struct task *w, uint32_t pid)
{
    switch (killer) {
    case S3_KILLER_LUA:
        return s3_lua_kill(pid);
    case S3_KILLER_TERMINATE:
        scheduler_terminate_task(w);
        task_destroy(w);
        return 0;
    case S3_KILLER_SHELL:
    default:
        return s3_kill_pid(pid);
    }
}

static void s3_lua_open(enum s3_killer killer)
{
    if (killer == S3_KILLER_LUA) {
        s3_L = lua_slm_newstate_admin();
        TEST_ASSERT_NOT_NULL(s3_L);
    }
}

static void s3_lua_close(void)
{
    if (s3_L) {
        lua_slm_close(s3_L);
        s3_L = NULL;
    }
}

enum s3_wait_kind { S3_WAIT_PI, S3_WAIT_SLEEP, S3_WAIT_MSGQ, S3_WAIT_MSGQ_SEND };

static pi_mutex_t s3_m = PI_MUTEX_INIT;
static pi_mutex_t s3_m2 = PI_MUTEX_INIT;
static struct msg_queue *s3_q;
static volatile uint32_t s3_w_after;    /* waiter got past its wait */
static volatile uint32_t s3_w_holds_m2; /* refuse test: waiter holds s3_m2 */

/* Long enough that the sleeper is still asleep when the kill lands. */
#define S3_SLEEP_MS 100u

static void s3_waiter(void *arg)
{
    enum s3_wait_kind kind = (enum s3_wait_kind)(uintptr_t)arg;
    switch (kind) {
    case S3_WAIT_PI:
        if (S3_LD(&s3_w_holds_m2)) {
            pi_mutex_lock(&s3_m2);
        }
        pi_mutex_lock(&s3_m);
        __atomic_fetch_add(&s3_w_after, 1u, __ATOMIC_RELAXED);
        pi_mutex_unlock(&s3_m);
        if (S3_LD(&s3_w_holds_m2)) {
            pi_mutex_unlock(&s3_m2);
        }
        break;
    case S3_WAIT_SLEEP:
        task_sleep_ms(S3_SLEEP_MS);
        __atomic_fetch_add(&s3_w_after, 1u, __ATOMIC_RELAXED);
        break;
    case S3_WAIT_MSGQ: {
        uint8_t buf[16];
        (void)msg_recv(s3_q, buf, MSG_WAIT_FOREVER);
        __atomic_fetch_add(&s3_w_after, 1u, __ATOMIC_RELAXED);
        break;
    }
    case S3_WAIT_MSGQ_SEND: {
        uint8_t buf[16] = { 0 };
        (void)msg_send(s3_q, buf, MSG_WAIT_FOREVER);   /* queue is full */
        __atomic_fetch_add(&s3_w_after, 1u, __ATOMIC_RELAXED);
        break;
    }
    }
}

static bool s3_blocked_off_cpu(struct task *w)
{
    return S3_LD(&w->state) == TASK_BLOCKED && S3_LD(&w->on_cpu) == 0;
}

struct s3_kill_counts {
    uint32_t iters, setup_fail, kill_rc_bad;
    uint32_t dead_owner;      /* pi: unlock handed the mutex to the dead slot */
    uint32_t dead_queued;     /* the wake queued the destroyed slot */
    uint32_t slot_alive;      /* kill reported success, slot not reclaimed */
};

static void s3_msgq_drain(void)
{
    uint8_t buf[16];
    while (msg_recv(s3_q, buf, MSG_NO_WAIT) == IPC_OK) {
    }
}

/* One iteration: block W (LOW, pinned to CPU 1) in `kind`, occupy CPU 1, kill
 * W with `killer`, then do the wake that wait's owner would do. */
static void s3_kill_blocked_once(enum s3_wait_kind kind, enum s3_killer killer,
                                 struct s3_kill_counts *c)
{
    c->iters++;
    S3_ST(&s3_w_after, 0u);
    if (kind == S3_WAIT_PI) {
        pi_mutex_lock(&s3_m);                    /* W blocks behind us */
    } else if (kind == S3_WAIT_MSGQ_SEND) {
        uint8_t buf[16] = { 0 };
        while (msg_send(s3_q, buf, MSG_NO_WAIT) == IPC_OK) {
            /* fill it, so W's send blocks */
        }
    }
    struct task *w = task_create_with_priority("s3_W", s3_waiter,
                                               (void *)(uintptr_t)kind,
                                               TASK_PRIORITY_LOW);
    if (!w) {
        c->setup_fail++;
        if (kind == S3_WAIT_PI) {
            pi_mutex_unlock(&s3_m);
        }
        return;
    }
    uint32_t pid = w->id;
    uint32_t gen = w->generation;
    w->cpu_affinity = 1;
    scheduler_add_task_to_cpu(w, 1);
    bool s3_okc_;
    S3_YIELD_UNTIL(s3_okc_, s3_blocked_off_cpu(w), 1000000u);
    if (!s3_okc_) {
        c->setup_fail++;
    }
    struct task *hold[1] = { s3_hold_start(1) };
    if (S3_LD(&w->state) != TASK_BLOCKED) {
        c->setup_fail++;                         /* woke before the kill */
    }

    int rc = s3_kill_with(killer, w, pid);
    if (rc != 0) {
        c->kill_rc_bad++;
    }

    /* The wake. */
    if (kind == S3_WAIT_PI) {
        pi_mutex_unlock(&s3_m);
    } else if (kind == S3_WAIT_SLEEP) {
        uint64_t t0 = timer_get_count();
        uint64_t span = timer_get_frequency() / 1000u * (S3_SLEEP_MS + 40u);
        while (timer_get_count() - t0 < span) {
            yield();                             /* CPU 0 ticks wake sleepers */
        }
    } else if (kind == S3_WAIT_MSGQ_SEND) {
        uint8_t buf[16];
        (void)msg_recv(s3_q, buf, MSG_NO_WAIT);  /* room: wakes a sender */
    } else {
        uint8_t buf[16] = { 0 };
        (void)msg_send(s3_q, buf, MSG_NO_WAIT);
    }

    bool dead = (w->generation != gen) || (w->id != pid);
    bool owner = (kind == S3_WAIT_PI) && (s3_m.owner == w);
    int q = sched_test_find_queued(w);
    if (owner) {
        c->dead_owner++;
    }
    if (q >= 0 && dead) {
        c->dead_queued++;
    }
    if (rc == 0 && !dead) {
        c->slot_alive++;
    }
    if ((owner || q >= 0) && c->dead_owner + c->dead_queued <= 3) {
        uart_printf("  s3-1147 kind=%d: after the wake: mutex owner=%s, slot "
                    "queued on cpu%d, state=%d, id=%u (was %u), gen=%u (was %u)\n",
                    (int)kind, owner ? "dead slot" : "-", q, (int)w->state,
                    w->id, pid, w->generation, gen);
    }

    /* Clean up so no CPU switches into the destroyed slot. */
    if (q >= 0) {
        (void)sched_test_dequeue(w, (uint32_t)q);
    }
    if (owner) {
        irq_flags_t f = spin_lock_irqsave(&s3_m.guard);
        s3_m.owner = NULL;
        s3_m.wait_head = NULL;
        s3_m.wait_tail = NULL;
        s3_m.locked = 0;
        spin_unlock_irqrestore(&s3_m.guard, f);
    }
    if (dead && w->id == 0) {
        w->state = TASK_TERMINATED;              /* free slot, not runnable */
    }
    if (kind == S3_WAIT_MSGQ || kind == S3_WAIT_MSGQ_SEND) {
        s3_msgq_drain();                         /* messages nobody received */
    }
    s3_hold_stop_all(hold, 1);
    if (!dead) {
        /* Kill did not reclaim it (refused or failed): let it finish. */
        s3_reap("s3_W", w);
    }
}

#define S3_KILL_ITERS 20u

static void s3_kill_blocked_test(enum s3_wait_kind kind, enum s3_killer killer,
                                 const char *name)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    bool msgq = (kind == S3_WAIT_MSGQ || kind == S3_WAIT_MSGQ_SEND);
    if (msgq) {
        s3_q = msg_queue_create(4, 16);
        TEST_ASSERT_NOT_NULL(s3_q);
    }
    s3_lua_open(killer);
    struct s3_kill_counts c = { 0 };
    for (uint32_t i = 0; i < S3_KILL_ITERS; i++) {
        s3_kill_blocked_once(kind, killer, &c);
    }
    s3_lua_close();
    if (msgq) {
        s3_msgq_drain();
        TEST_ASSERT_EQUAL_INT(IPC_OK, msg_queue_destroy(s3_q));
        s3_q = NULL;
    }
    uart_printf("  s3-1147 %s: iterations=%u dead_owner=%u dead_queued=%u "
                "slot_alive=%u kill_rc_bad=%u setup_fail=%u\n",
                name, c.iters, c.dead_owner, c.dead_queued, c.slot_alive,
                c.kill_rc_bad, c.setup_fail);
    TEST_ASSERT_TRUE_MESSAGE((c.setup_fail) == 0, "setup");
    TEST_ASSERT_TRUE_MESSAGE((c.dead_owner) == 0, "unlock handed the mutex to the killed slot");
    TEST_ASSERT_TRUE_MESSAGE((c.dead_queued) == 0, "the wake queued the killed slot");
    TEST_ASSERT_TRUE_MESSAGE((c.kill_rc_bad) == 0, "kill refused");
    TEST_ASSERT_TRUE_MESSAGE((c.slot_alive) == 0, "kill did not reclaim the slot");
}

static void test_kill_pi_mutex_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_PI, S3_KILLER_SHELL, "pi_mutex waiter");
}

static void test_kill_sleeping_task(void)
{
    s3_kill_blocked_test(S3_WAIT_SLEEP, S3_KILLER_SHELL, "sleeper");
}

static void test_kill_msg_queue_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_MSGQ, S3_KILLER_SHELL, "msg_recv waiter");
}

/* W blocked in msg_send(..., MSG_WAIT_FOREVER) on a full queue; the wake is
 * a receive, which makes room and wakes one sender. */
static void test_kill_msg_send_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_MSGQ_SEND, S3_KILLER_SHELL, "msg_send waiter");
}

/* slm.task_kill (lua_slm.c), the second kill entry point. */
static void test_lua_kill_pi_mutex_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_PI, S3_KILLER_LUA, "lua pi_mutex waiter");
}

static void test_lua_kill_sleeping_task(void)
{
    s3_kill_blocked_test(S3_WAIT_SLEEP, S3_KILLER_LUA, "lua sleeper");
}

static void test_lua_kill_msg_send_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_MSGQ_SEND, S3_KILLER_LUA, "lua msg_send waiter");
}

/* Force-terminate of an unfinished task (bench_kernel.c reap_unfinished,
 * workloads.c), which may be in task_sleep_ms or a pi_mutex wait. */
static void test_terminate_sleeping_task(void)
{
    s3_kill_blocked_test(S3_WAIT_SLEEP, S3_KILLER_TERMINATE, "terminate sleeper");
}

static void test_terminate_pi_mutex_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_PI, S3_KILLER_TERMINATE, "terminate pi_mutex waiter");
}

static void test_terminate_msg_recv_waiter(void)
{
    s3_kill_blocked_test(S3_WAIT_MSGQ, S3_KILLER_TERMINATE, "terminate msg_recv waiter");
}

/*
 * A task holding a pi_mutex is refused: killing it would leave the mutex
 * owned by a destroyed slot forever (every later locker blocks). W holds
 * s3_m2 and blocks on s3_m; kill must fail and leave W intact, and W must
 * finish normally once s3_m is released.
 */
static void test_kill_refuses_pi_mutex_holder(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    S3_ST(&s3_w_after, 0u);
    S3_ST(&s3_w_holds_m2, 1u);
    pi_mutex_lock(&s3_m);
    struct task *w = task_create_with_priority("s3_W", s3_waiter,
                                               (void *)(uintptr_t)S3_WAIT_PI,
                                               TASK_PRIORITY_LOW);
    TEST_ASSERT_NOT_NULL(w);
    uint32_t pid = w->id;
    w->cpu_affinity = 1;
    scheduler_add_task_to_cpu(w, 1);
    bool blocked; S3_YIELD_UNTIL(blocked, s3_blocked_off_cpu(w), 1000000u);
    int rc = s3_kill_pid(pid);
    bool intact = (w->id == pid) && S3_LD(&w->state) == TASK_BLOCKED;
    pi_mutex_unlock(&s3_m);
    bool finished; S3_YIELD_UNTIL(finished, S3_LD(&s3_w_after) != 0 &&
                                   S3_LD(&w->state) == TASK_TERMINATED, 2000000u);
    S3_ST(&s3_w_holds_m2, 0u);
    bool m2_free = (s3_m2.owner == NULL && s3_m2.locked == 0);
    if (finished) {
        task_destroy(w);
    }
    uart_printf("  s3-1147 holder: blocked=%d kill_rc=%d intact=%d finished=%d "
                "m2_free=%d\n", blocked, rc, intact, finished, m2_free);
    TEST_ASSERT_TRUE(blocked);
    TEST_ASSERT_TRUE_MESSAGE(rc != 0, "kill of a pi_mutex holder must be refused");
    TEST_ASSERT_TRUE(intact);
    TEST_ASSERT_TRUE(finished);
    TEST_ASSERT_TRUE(m2_free);
}

/* Kill of a READY task queued behind a holder: dequeued and reclaimed. */
static void s3_kill_ready(enum s3_killer killer, const char *name)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    s3_lua_open(killer);
    struct task *hold[1] = { s3_hold_start(1) };
    struct task *w = task_create_with_priority("s3_W", s3_target_entry, NULL,
                                               TASK_PRIORITY_LOW);
    TEST_ASSERT_NOT_NULL(w);
    uint32_t pid = w->id;
    uint32_t gen = w->generation;
    w->cpu_affinity = 1;
    scheduler_add_task_to_cpu(w, 1);
    int q0 = sched_test_find_queued(w);
    int rc = s3_kill_with(killer, w, pid);
    s3_lua_close();
    int q1 = sched_test_find_queued(w);
    bool reclaimed = (w->generation != gen);
    if (q1 >= 0) {
        (void)sched_test_dequeue(w, (uint32_t)q1);
    }
    if (!reclaimed) {
        /* Left READY on no queue (the benchmark code's slm.task_kill):
         * reclaim it here so it does not leak into later tests. */
        scheduler_terminate_task(w);
        task_destroy(w);
    }
    s3_hold_stop_all(hold, 1);
    uart_printf("  s3-1147 %s: queued_before=cpu%d kill_rc=%d queued_after=%d "
                "reclaimed=%d\n", name, q0, rc, q1, reclaimed);
    TEST_ASSERT_EQUAL_INT(1, q0);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(-1, q1);
    TEST_ASSERT_TRUE(reclaimed);
}

static void test_kill_ready_task(void)
{
    s3_kill_ready(S3_KILLER_SHELL, "ready");
}

static void test_lua_kill_ready_task(void)
{
    s3_kill_ready(S3_KILLER_LUA, "lua ready");
}

/* Kill of a task running on CPU 2 (it yields in a loop): it stops at its
 * next schedule() and is reclaimed. */
static volatile uint32_t s3_spin_iters;
static void s3_yield_loop(void *arg)
{
    (void)arg;
    for (;;) {
        __atomic_fetch_add(&s3_spin_iters, 1u, __ATOMIC_RELAXED);
        yield();
    }
}

static void test_kill_running_task(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    S3_ST(&s3_spin_iters, 0u);
    struct task *w = task_create_with_priority("s3_W", s3_yield_loop, NULL,
                                               TASK_PRIORITY_LOW);
    TEST_ASSERT_NOT_NULL(w);
    uint32_t pid = w->id;
    uint32_t gen = w->generation;
    w->cpu_affinity = 2;
    scheduler_add_task_to_cpu(w, 2);
    bool started; S3_YIELD_UNTIL(started, S3_LD(&s3_spin_iters) > 10u, 1000000u);
    int rc = s3_kill_pid(pid);
    bool reclaimed = (w->generation != gen);
    uint32_t n0 = S3_LD(&s3_spin_iters);
    { bool s3_ign_; S3_YIELD_UNTIL(s3_ign_, false, 20000u); (void)s3_ign_; }
    uint32_t n1 = S3_LD(&s3_spin_iters);
    uart_printf("  s3-1147 running: started=%d kill_rc=%d reclaimed=%d "
                "iterations_after_kill=%u\n", started, rc, reclaimed, n1 - n0);
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(reclaimed);
    TEST_ASSERT_EQUAL_UINT32(n0, n1);
}

#if defined(CONFIG_RACE_INJECT)
/*
 * #1147, a kill that lands while the target is about to block: W (CPU 1)
 * calls pi_mutex_lock(&s3_m), held by this test, and RI_S3_PI_LOCK_BLOCK
 * holds W (RUNNING, IRQs masked, after its decision to block and before its
 * TASK_BLOCKED store) for 20 ms while this task kills it. W must not
 * then join the wait queue: it must stop, the slot must be reclaimed, and
 * the unlock must find no waiter. On the benchmark code W's later
 * `state = TASK_BLOCKED` overwrites the kill's TERMINATED, task_destroy
 * refuses the slot, and the unlock hands W the mutex (the kill is lost).
 */
#define S3_KBB_ITERS 20u
static void test_kill_before_block(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    uint32_t lost_kill = 0, not_reclaimed = 0, owner_left = 0, setup_fail = 0;
    for (uint32_t it = 0; it < S3_KBB_ITERS; it++) {
        S3_ST(&s3_w_after, 0u);
        pi_mutex_lock(&s3_m);
        race_inject_arm(RI_S3_PI_LOCK_BLOCK, 20000u, 1, 1);
        struct task *w = task_create_with_priority("s3_W", s3_waiter,
                                                   (void *)(uintptr_t)S3_WAIT_PI,
                                                   TASK_PRIORITY_LOW);
        if (!w) {
            setup_fail++;
            pi_mutex_unlock(&s3_m);
            break;
        }
        uint32_t pid = w->id;
        uint32_t gen = w->generation;
        w->cpu_affinity = 1;
        scheduler_add_task_to_cpu(w, 1);
        bool s3_okc_;
        S3_YIELD_UNTIL(s3_okc_, race_inject_delays(RI_S3_PI_LOCK_BLOCK) >= 1,
                       1000000u);
        if (!s3_okc_) {
            setup_fail++;
        }
        (void)s3_kill_pid(pid);
        race_inject_disarm(RI_S3_PI_LOCK_BLOCK);
        bool reclaimed = (w->generation != gen);
        pi_mutex_unlock(&s3_m);
        bool owner = (s3_m.owner == w);
        { bool s3_ign_; S3_YIELD_UNTIL(s3_ign_, S3_LD(&s3_w_after) != 0, 50000u); (void)s3_ign_; }
        if (S3_LD(&s3_w_after) != 0) {
            lost_kill++;
        }
        if (!reclaimed) {
            not_reclaimed++;
            s3_reap("s3_W", w);
        }
        if (owner && !reclaimed) {
            owner_left++;
        }
    }
    uart_printf("  s3-1147 kill-before-block: iterations=%u lost_kill=%u "
                "not_reclaimed=%u owner_handed=%u setup_fail=%u\n",
                S3_KBB_ITERS, lost_kill, not_reclaimed, owner_left, setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE((lost_kill) == 0, "killed task acquired the mutex");
    TEST_ASSERT_TRUE_MESSAGE((not_reclaimed) == 0, "slot not reclaimed");
    TEST_ASSERT_EQUAL_UINT32(0, owner_left);
}
#endif /* CONFIG_RACE_INJECT */

/* ============================================================================
 * Round 3 (sched-1 S3): the in-transit READY task, the bounded affinity
 * retry, the unsettled force-terminate, and the lock-free block / wake
 * paths (struct task's wait_lock in task.h).
 *
 * An actor is a HIGH task pinned to one CPU that runs one action per round
 * and otherwise spins without calling schedule(), like a holder.
 * ============================================================================ */

typedef void (*s3_act_fn)(void);
static s3_act_fn volatile s3_act;
static volatile uint32_t s3_act_round, s3_act_done, s3_act_running, s3_act_stop;
static struct task *volatile s3_act_task;   /* the task an action works on */
static volatile uint32_t s3_act_cpu;         /* a CPU an action uses */
static volatile int s3_act_rc;

static void s3_actor(void *arg)
{
    (void)arg;
    uint32_t seen = 0;
    S3_ST(&s3_act_running, 1u);
    while (!S3_LD(&s3_act_stop)) {
        uint32_t r = S3_LD(&s3_act_round);
        if (r == seen) {
            S3_RELAX();
            continue;
        }
        seen = r;
        s3_act_fn f = s3_act;
        if (f) {
            f();
        }
        S3_ST(&s3_act_done, r);
    }
    S3_ST(&s3_act_running, 0u);
}

static struct task *s3_actor_start(uint32_t cpu)
{
    S3_ST(&s3_act_running, 0u);
    S3_ST(&s3_act_stop, 0u);
    s3_act_round = 0;
    s3_act_done = 0;
    struct task *a = task_create_with_priority("s3_actor", s3_actor, NULL,
                                               TASK_PRIORITY_HIGH);
    if (!a) {
        return NULL;
    }
    a->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(a, cpu);
    { bool s3_ign_; S3_YIELD_UNTIL(s3_ign_, S3_LD(&s3_act_running) != 0, 1000000u); (void)s3_ign_; }
    return a;
}

static void s3_actor_stop(struct task *a)
{
    S3_ST(&s3_act_stop, 1u);
    s3_reap("s3_actor", a);
    S3_ST(&s3_act_stop, 0u);
}

/* Start one action; returns the round to wait for. */
static uint32_t s3_act_go(s3_act_fn f)
{
    s3_act = f;
    uint32_t r = S3_LD(&s3_act_round) + 1u;
    S3_ST(&s3_act_round, r);
    return r;
}

static bool s3_act_wait(uint32_t r, uint32_t us)
{
    bool done;
    S3_SPIN_UNTIL(done, S3_LD(&s3_act_done) == r, us);
    return done;
}

static void s3_spin_us(uint32_t us)
{
    bool s3_ign_;
    S3_SPIN_UNTIL(s3_ign_, false, us);
    (void)s3_ign_;
}

static volatile uint64_t s3_act_landed;     /* s3_act_task was queued by then */

/* After 2 ms, queue s3_act_task on s3_act_cpu as a thief does. */
static void s3_act_enqueue_late(void)
{
    s3_spin_us(2000u);
    sched_test_enqueue(s3_act_task, S3_LD(&s3_act_cpu));
    s3_act_landed = timer_get_count();
}

/* ----------------------------------------------------------------------------
 * scheduler_terminate_task on a READY task in a mover's hands (critic r2
 * defect 1). T is queued on CPU 2, taken off by a mover
 * (sched_test_dequeue_transit, as sched_try_steal and sched_rebalance_tick
 * do), and the actor (CPU 1) queues it on CPU 3 2 ms later with no state
 * check (as schedule() queues a stolen task). Meanwhile CPU 0 calls
 * scheduler_terminate_task(T). Benchmark and round-2 code: it marks T
 * TERMINATED at once (its remove finds nothing), the enqueue then links a
 * TERMINATED task, and the caller's task_destroy would reclaim a queued
 * slot (`terminated_queued`). Fixed: terminate sees in_transit, waits for
 * the enqueue and dequeues T from CPU 3.
 * ---------------------------------------------------------------------------- */
#define S3_R3_ITERS 50u

static void test_terminate_in_transit_ready(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *actor = s3_actor_start(1);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(actor);

    uint32_t terminated_queued = 0, not_terminated = 0, setup_fail = 0;
    uint32_t waited = 0;
    for (uint32_t it = 0; it < S3_R3_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        /* Pinned, so no steal or rebalance takes T off CPU 2 before the
         * test's own mover does (x86-64 make test: a rebalance did once,
         * the dequeue below failed and the late enqueue double-linked T). */
        t->cpu_affinity = 3u;
        scheduler_add_task_to_cpu(t, 2);
        if (!sched_test_dequeue_transit(t, 2)) {
            setup_fail++;
        }
        s3_act_task = t;
        S3_ST(&s3_act_cpu, 3u);
        uint32_t r = s3_act_go(s3_act_enqueue_late);
        uint64_t t0 = timer_get_count();
        scheduler_terminate_task(t);
        uint64_t dt = timer_get_count() - t0;
        if (!s3_act_wait(r, 1000000u)) {
            setup_fail++;
        }
        if (dt > timer_get_frequency() / 1000u) {
            waited++;                            /* waited past 1 ms */
        }
        int q = sched_test_find_queued(t);
        task_state_t st = S3_LD(&t->state);
        if (q >= 0 && st == TASK_TERMINATED) {
            terminated_queued++;
            if (terminated_queued <= 3) {
                uart_printf("  s3-r3 transit it=%u: TERMINATED T queued on cpu%d "
                            "after terminate returned\n", it, q);
            }
        } else if (st != TASK_TERMINATED) {
            not_terminated++;
        }
        if (q >= 0) {
            (void)sched_test_dequeue(t, (uint32_t)q);
        }
        if (S3_LD(&t->state) != TASK_TERMINATED) {
            scheduler_terminate_task(t);        /* held by us now */
        }
        task_destroy(t);
    }
    s3_actor_stop(actor);
    s3_hold_stop_all(hold, n_hold);
    uart_printf("  s3-r3 terminate-transit: iterations=%u terminated_queued=%u "
                "not_terminated=%u waited_for_enqueue=%u setup_fail=%u cpus=%u\n",
                S3_R3_ITERS, terminated_queued, not_terminated, waited, setup_fail,
                cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(terminated_queued == 0,
                             "terminate marked an in-transit task, which was then queued");
    TEST_ASSERT_EQUAL_UINT32(0, not_terminated);
}

/* ----------------------------------------------------------------------------
 * sched_set_task_affinity on a READY task in a mover's hands (critic r2
 * defect 4).
 *  (a) The mover queues T on CPU 3 2 ms after the call starts: the call must
 *      follow it and end with T on the new CPU (alternately 2, the CPU named
 *      by T's stale assigned_cpu, and 1) and rc 0. Round-2 code returned 0
 *      after 64 `yield` instructions with T left on CPU 3 (`claimed_moved`);
 *      the benchmark returned 0 at once. A busy host can hold up the mover's
 *      vCPU past the retry time. Then rc 1 is right, but only if T landed
 *      after the limit: the last attempt starts after it, so it cannot have
 *      missed a T that was queued before (#1731, `gave_up_early`).
 *  (b) No mover ever queues T: the call must return 1 (not moved) within
 *      SCHED_AFFINITY_TRANSIT_US plus S3_AFF_MARGIN_US, not 0: 50 ms on
 *      hardware (pi-5-1 and jetson-nano-2 returned in 100.0 ms), 500 ms
 *      on QEMU for host load (one run under a loaded host took 152 ms).
 *      A host that keeps the caller's vCPU off for longer than that (1.09 s
 *      seen) also costs it its ticks, so the call is slow only if this CPU
 *      took half the ticks that time holds (30; a call that ends at the
 *      limit takes about 10). An unbounded retry never returns at all.
 * ---------------------------------------------------------------------------- */
#define S3_AFF_LATE_ITERS   S3_R3_ITERS
#if defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)
#define S3_AFF_MARGIN_US    50000u
#else
#define S3_AFF_MARGIN_US    500000u
#endif
#define S3_AFF_NEVER_ITERS  3u

static void test_set_affinity_in_transit(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *actor = s3_actor_start(1);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(actor);

    uint32_t claimed_moved = 0, rc_bad = 0, setup_fail = 0;
    uint32_t gave_up_early = 0, landed_late = 0;
    const uint64_t span = timer_get_frequency() *
                          (uint64_t)SCHED_AFFINITY_TRANSIT_US / 1000000u;
    for (uint32_t it = 0; it < S3_AFF_LATE_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        uint32_t pin = (it & 1u) ? 1u : 2u;
        /* Pinned, so no steal or rebalance takes T off CPU 2 before the
         * test's own mover does (x86-64 make test: a rebalance did once,
         * the dequeue below failed and the late enqueue double-linked T). */
        t->cpu_affinity = 3u;
        scheduler_add_task_to_cpu(t, 2);
        if (!sched_test_dequeue_transit(t, 2)) {
            setup_fail++;
        }
        s3_act_task = t;
        S3_ST(&s3_act_cpu, 3u);
        uint32_t r = s3_act_go(s3_act_enqueue_late);
        uint64_t called = timer_get_count();
        int rc = sched_set_task_affinity(t, pin);
        if (!s3_act_wait(r, 10000000u)) {       /* a hang guard */
            setup_fail++;
        }
        int q = sched_test_find_queued(t);
        if (rc == 0 && (q != (int)pin || t->assigned_cpu != pin)) {
            claimed_moved++;
            if (claimed_moved <= 3) {
                uart_printf("  s3-r3 affinity it=%u: rc 0, pinned to %u, T on "
                            "cpu%d's queue (assigned_cpu=%u)\n",
                            it, pin, q, t->assigned_cpu);
            }
        } else if (rc == 1 && q == 3) {
            /* `called` is before the function's own start, so a landing
             * within the limit from it is before the last attempt. */
            if (s3_act_landed - called <= span) {
                gave_up_early++;
            } else {
                landed_late++;
            }
        } else if (rc != 0) {
            rc_bad++;
        }
        scheduler_remove_task(t);
        q = sched_test_find_queued(t);
        if (q >= 0) {
            (void)sched_test_dequeue(t, (uint32_t)q);
        }
        scheduler_terminate_task(t);
        task_destroy(t);
    }

    uint32_t never_rc0 = 0, never_slow = 0, max_ticks = 0;
    uint64_t max_us = 0;
    for (uint32_t it = 0; it < S3_AFF_NEVER_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        /* Pinned, so no steal or rebalance takes T off CPU 2 before the
         * test's own mover does (x86-64 make test: a rebalance did once,
         * the dequeue below failed and the late enqueue double-linked T). */
        t->cpu_affinity = 3u;
        scheduler_add_task_to_cpu(t, 2);
        if (!sched_test_dequeue_transit(t, 2)) {
            setup_fail++;
        }
        uint32_t tick0 = sched_diag[0].tick;        /* this task's CPU */
        uint64_t t0 = timer_get_count();
        int rc = sched_set_task_affinity(t, 1);
        uint64_t us = (timer_get_count() - t0) * 1000000u / timer_get_frequency();
        uint32_t ticks = sched_diag[0].tick - tick0;
        if (us > max_us) {
            max_us = us;
            max_ticks = ticks;
        }
        if (rc == 0) {
            never_rc0++;
        }
        const uint32_t limit_us = SCHED_AFFINITY_TRANSIT_US + S3_AFF_MARGIN_US;
#if defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)
        (void)ticks;
        if (us > limit_us) {
#else
        if (us > limit_us && ticks >= limit_us / (1000000u / TIMER_HZ) / 2u) {
#endif
            never_slow++;
        }
        sched_test_enqueue(t, 2);               /* the mover lands at last */
        scheduler_remove_task(t);
        int q = sched_test_find_queued(t);
        if (q >= 0) {
            (void)sched_test_dequeue(t, (uint32_t)q);
        }
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    s3_actor_stop(actor);
    s3_hold_stop_all(hold, n_hold);
    uart_printf("  s3-r3 affinity-transit: late=%u claimed_moved=%u rc_bad=%u "
                "gave_up_early=%u landed_late=%u "
                "never=%u never_rc0=%u never_slow=%u never_max_us=%u (%u ticks) "
                "setup_fail=%u cpus=%u\n",
                S3_AFF_LATE_ITERS, claimed_moved, rc_bad, gave_up_early,
                landed_late, S3_AFF_NEVER_ITERS, never_rc0, never_slow,
                (unsigned)max_us, max_ticks, setup_fail, cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(claimed_moved == 0, "rc 0 but T not on its pinned CPU");
    TEST_ASSERT_TRUE_MESSAGE(gave_up_early == 0, "mover landed in time but rc 1");
    TEST_ASSERT_TRUE_MESSAGE(rc_bad == 0, "neither moved nor on the mover's CPU");
#if defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_UINT32(0, landed_late);   /* no host to hold up the mover */
#endif
    TEST_ASSERT_TRUE_MESSAGE(never_rc0 == 0, "T never moved but rc 0");
    TEST_ASSERT_TRUE_MESSAGE(never_slow == 0, "retry not bounded");
}

#if !defined(PLATFORM_X86_64)
/* ----------------------------------------------------------------------------
 * sched_set_task_affinity held up between two attempts (#1731). The actor
 * interrupts the caller (CPU 0) and queues T on CPU 3 while the handler holds
 * CPU 0 past the retry time. The old code read the time after the failed
 * attempt and then returned 1 with T queued since long.
 *
 * The interrupt has to be taken right after a failed attempt. An attempt takes
 * T's wait_lock with IRQs masked. The actor holds that lock from before the
 * call until it has sent the SGI, so CPU 0 waits in its first attempt and takes
 * the SGI at its end. An iteration counts as a hit if CPU 0 had not taken the
 * SGI when the lock was released.
 *
 * If a loaded host lets the SGI through only after the retry time, the last
 * attempt may be over, and rc 1 is right (`late`). An SGI taken before the call
 * proves nothing (`early`). Such iterations are repeated. A slow host may stop
 * at one hit; the boards must have them all.
 * ---------------------------------------------------------------------------- */
#define S3_HOLD_UP_SGI      6u
#define S3_HOLD_UP_HITS     6u      /* wanted */
#define S3_HOLD_UP_ITERS    60u     /* at most */
#define S3_HOLD_UP_S        5u      /* then one hit is enough */

static volatile uint32_t s3_hold_up_locked; /* the actor holds T's wait_lock */
static volatile uint32_t s3_hold_up_calling; /* CPU 0 makes the call now */
static volatile uint32_t s3_hold_up_in;     /* the handler runs */
static volatile uint32_t s3_hold_up_out;    /* T is queued: it may end */
static volatile uint32_t s3_hold_up_masked; /* the SGI waited for the lock */
static volatile uint64_t s3_hold_up_at;     /* the handler began */

static void s3_hold_up_handler(void)
{
    s3_hold_up_at = timer_get_count();
    S3_ST(&s3_hold_up_in, 1u);
    bool ok;
    s3_spin_us(SCHED_AFFINITY_TRANSIT_US + 1000u);
    S3_SPIN_UNTIL(ok, S3_LD(&s3_hold_up_out) != 0, 10000000u);
    (void)ok;
}

static void s3_act_enqueue_in_hold_up(void)
{
    bool ok;
    irq_flags_t flags = task_wait_lock_inspect(s3_act_task);
    S3_ST(&s3_hold_up_locked, 1u);
    S3_SPIN_UNTIL(ok, S3_LD(&s3_hold_up_calling) != 0, 10000000u);
    s3_spin_us(20u);        /* the caller waits for the lock */
    gic_send_sgi(S3_HOLD_UP_SGI, 0);
    s3_spin_us(50u);        /* the SGI arrives */
    S3_ST(&s3_hold_up_masked, S3_LD(&s3_hold_up_in) == 0 ? 1u : 0u);
    task_wait_unlock(s3_act_task, flags);
    S3_SPIN_UNTIL(ok, S3_LD(&s3_hold_up_in) != 0, 10000000u);
    (void)ok;
    sched_test_enqueue(s3_act_task, S3_LD(&s3_act_cpu));
    S3_ST(&s3_hold_up_out, 1u);
}

static void test_set_affinity_held_up(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    TEST_ASSERT_EQUAL_INT(0, gic_register_handler(S3_HOLD_UP_SGI, s3_hold_up_handler));
    gic_enable_irq(S3_HOLD_UP_SGI);         /* for this CPU */
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *actor = s3_actor_start(1);

    uint32_t gave_up = 0, not_moved = 0, setup_fail = actor ? 0 : 1;
    uint32_t hits = 0, late = 0, early = 0, it;
    const uint64_t span = timer_get_frequency() *
                          (uint64_t)SCHED_AFFINITY_TRANSIT_US / 1000000u;
    const uint64_t begun = timer_get_count();
    for (it = 0; actor && it < S3_HOLD_UP_ITERS && hits < S3_HOLD_UP_HITS; it++) {
        if (hits != 0 && timer_get_count() - begun > S3_HOLD_UP_S * timer_get_frequency()) {
            break;
        }
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        t->cpu_affinity = 3u;       /* pinned: see test_set_affinity_in_transit */
        scheduler_add_task_to_cpu(t, 2);
        if (!sched_test_dequeue_transit(t, 2)) {
            setup_fail++;
        }
        S3_ST(&s3_hold_up_in, 0u);
        S3_ST(&s3_hold_up_out, 0u);
        s3_act_task = t;
        S3_ST(&s3_act_cpu, 3u);
        S3_ST(&s3_hold_up_locked, 0u);
        S3_ST(&s3_hold_up_calling, 0u);
        uint32_t r = s3_act_go(s3_act_enqueue_in_hold_up);
        bool locked;
        S3_SPIN_UNTIL(locked, S3_LD(&s3_hold_up_locked) != 0, 10000000u);
        setup_fail += locked ? 0u : 1u;
        uint64_t called = timer_get_count();
        S3_ST(&s3_hold_up_calling, 1u);
        int rc = sched_set_task_affinity(t, 2);
        if (!s3_act_wait(r, 20000000u) || S3_LD(&s3_hold_up_in) == 0) {
            setup_fail++;
        }
        /* `called` is before the function's own start: an SGI taken within the
         * limit from it was taken before the last attempt. */
        const bool was_early = s3_hold_up_at < called;
        const bool was_late = !was_early && s3_hold_up_at - called > span;
        early += was_early ? 1u : 0u;
        late += was_late ? 1u : 0u;
        hits += !was_early && !was_late && S3_LD(&s3_hold_up_masked) != 0 ? 1u : 0u;
        int q = sched_test_find_queued(t);
        if (rc == 1 && !was_late) {
            gave_up++;
        } else if (rc == 1 ? q != 3 : rc != 0 || q != 2) {
            not_moved++;
        }
        scheduler_remove_task(t);
        q = sched_test_find_queued(t);
        if (q >= 0) {
            (void)sched_test_dequeue(t, (uint32_t)q);
        }
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    if (actor) {
        s3_actor_stop(actor);
    }
    s3_hold_stop_all(hold, n_hold);
    gic_disable_irq(S3_HOLD_UP_SGI);
    (void)gic_unregister_handler(S3_HOLD_UP_SGI);
    uart_printf("  affinity held up: iterations=%u hits=%u late=%u early=%u gave_up=%u "
                "not_moved=%u setup_fail=%u\n", it, hits, late, early, gave_up,
                not_moved, setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(gave_up == 0, "gave up on a task that had landed");
    TEST_ASSERT_EQUAL_UINT32(0, not_moved);
    TEST_ASSERT_TRUE_MESSAGE(hits != 0, "no interrupt right after a failed attempt");
#if defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_UINT32(0, late);          /* no host to hold up the mover */
    TEST_ASSERT_EQUAL_UINT32(S3_HOLD_UP_HITS, hits);
#endif
}
#endif

/* ----------------------------------------------------------------------------
 * scheduler_terminate_task on a BLOCKED task it cannot detach (critic r2
 * defect 2). W (CPU 1) blocks on s3_m, held by this test.
 *  (busy) The actor holds s3_m's guard for 1.3 s, so the detach stays
 *         TASK_DETACH_BUSY past the 1 s bound.
 *  (inconsistent) W is unlinked from s3_m's wait queue by hand (wait_kind
 *         still says PI_MUTEX), so the detach returns INCONSISTENT.
 * W must be left BLOCKED (task_destroy then refuses the slot). Round-2 code
 * fell back to marking it TERMINATED: in (busy) W is still linked, and the
 * caller's task_destroy plus the next unlock hand the mutex to the
 * reclaimed slot, #1147 again (`terminated`). The benchmark marks it
 * TERMINATED in both.
 * ---------------------------------------------------------------------------- */
#define S3_UNSETTLED_BUSY_ITERS  2u
#define S3_UNSETTLED_INCON_ITERS 20u

static void s3_act_hold_guard(void)
{
    irq_flags_t f = spin_lock_irqsave(&s3_m.guard);
    s3_spin_us(1300000u);
    spin_unlock_irqrestore(&s3_m.guard, f);
}

static void test_terminate_leaves_unsettled_blocked(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    uint32_t terminated = 0, destroyed = 0, setup_fail = 0, finished = 0;
    uint32_t n = S3_UNSETTLED_BUSY_ITERS + S3_UNSETTLED_INCON_ITERS;
    for (uint32_t it = 0; it < n; it++) {
        bool busy = it < S3_UNSETTLED_BUSY_ITERS;
        S3_ST(&s3_w_after, 0u);
        pi_mutex_lock(&s3_m);
        struct task *w = task_create_with_priority("s3_W", s3_waiter,
                                                   (void *)(uintptr_t)S3_WAIT_PI,
                                                   TASK_PRIORITY_LOW);
        if (!w) {
            setup_fail++;
            pi_mutex_unlock(&s3_m);
            break;
        }
        uint32_t gen = w->generation;
        w->cpu_affinity = 1;
        scheduler_add_task_to_cpu(w, 1);
        bool blocked; S3_YIELD_UNTIL(blocked, s3_blocked_off_cpu(w), 1000000u);
        if (!blocked) {
            setup_fail++;
        }
        struct task *actor = busy ? s3_actor_start(1) : NULL;
        struct task *hold[1] = { busy ? NULL : s3_hold_start(1) };
        uint32_t r = 0;
        if (busy) {
            r = s3_act_go(s3_act_hold_guard);
            bool held; S3_SPIN_UNTIL(held, spin_is_locked(&s3_m.guard), 1000000u);
            if (!held) {
                setup_fail++;
            }
        } else {
            irq_flags_t f = spin_lock_irqsave(&s3_m.guard);
            s3_m.wait_head = NULL;               /* unlink W by hand */
            s3_m.wait_tail = NULL;
            spin_unlock_irqrestore(&s3_m.guard, f);
        }

        scheduler_terminate_task(w);
        task_state_t st = S3_LD(&w->state);
        bool term = (st == TASK_TERMINATED);
        if (term) {
            terminated++;
            if (terminated <= 3) {
                uart_printf("  s3-r3 unsettled it=%u (%s): BLOCKED W marked "
                            "TERMINATED by terminate\n", it,
                            busy ? "busy" : "inconsistent");
            }
        }
        task_destroy(w);                         /* the force-terminate caller's step */
        bool dead = (w->generation != gen);
        if (dead) {
            destroyed++;
        }
        if (busy) {
            if (!s3_act_wait(r, 2000000u)) {
                setup_fail++;
            }
            s3_actor_stop(actor);
        } else {
            s3_hold_stop_all(hold, 1);
        }

        /* Clean up: relink W (inconsistent case) and let it take the mutex
         * and finish; a reclaimed slot is taken out of the wait by hand. */
        irq_flags_t f = spin_lock_irqsave(&s3_m.guard);
        if (dead) {
            s3_m.wait_head = NULL;
            s3_m.wait_tail = NULL;
        } else if (!busy) {
            w->next = NULL;
            s3_m.wait_head = w;
            s3_m.wait_tail = w;
        }
        spin_unlock_irqrestore(&s3_m.guard, f);
        if (dead && w->id == 0) {
            w->state = TASK_TERMINATED;          /* free slot, not runnable */
        }
        pi_mutex_unlock(&s3_m);
        if (!dead) {
            bool fin; S3_YIELD_UNTIL(fin, S3_LD(&s3_w_after) != 0 &&
                                     S3_LD(&w->state) == TASK_TERMINATED, 2000000u);
            if (fin) {
                finished++;
                task_destroy(w);
            } else {
                s3_reap("s3_W", w);
            }
        }
    }
    uart_printf("  s3-r3 unsettled: iterations=%u (busy=%u inconsistent=%u) "
                "terminated=%u destroyed=%u finished_after=%u setup_fail=%u\n",
                n, S3_UNSETTLED_BUSY_ITERS, S3_UNSETTLED_INCON_ITERS, terminated,
                destroyed, finished, setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(terminated == 0, "an undetached BLOCKED task was marked TERMINATED");
    TEST_ASSERT_TRUE_MESSAGE(destroyed == 0, "its slot was reclaimed");
    TEST_ASSERT_EQUAL_UINT32(n, finished);
}

#if defined(CONFIG_RACE_INJECT)
/* After CPU 0's racing operation is inside its injected delay at `id`, do
 * the action's own step. */
static volatile uint32_t s3_act_point;
static volatile uint32_t s3_act_late;   /* the delay was never seen */

static void s3_act_send_in_window(void)
{
    bool in;
    S3_SPIN_UNTIL(in, race_inject_delays(S3_LD(&s3_act_point)) >= 1, 1000000u);
    if (!in) {
        S3_ST(&s3_act_late, 1u);
    }
    uint8_t buf[16] = { 0 };
    s3_act_rc = msg_send(s3_q, buf, MSG_NO_WAIT);
}

static void s3_act_send(void)
{
    uint8_t buf[16] = { 0 };
    s3_act_rc = msg_send(s3_q, buf, MSG_NO_WAIT);
}

/* W blocks in msg_recv on s3_q: pinned to `pin` (CPU_AFFINITY_ANY: queued
 * on CPU 1 but free to move). Returns W, BLOCKED and off its CPU, or NULL. */
static struct task *s3_block_receiver(uint32_t pin)
{
    S3_ST(&s3_w_after, 0u);
    struct task *w = task_create_with_priority("s3_W", s3_waiter,
                                               (void *)(uintptr_t)S3_WAIT_MSGQ,
                                               TASK_PRIORITY_LOW);
    if (!w) {
        return NULL;
    }
    /* Pinned to CPU 1 until it has blocked, then given `pin`. With
     * WORK_STEALING=ON (Pi 5, Jetson, x86-64) a READY task of affinity any
     * sits in CPU 1's steal deque, and a holder CPU took it onto its own
     * queue, where the HIGH holder never yields: W never ran (jetson-nano-2
     * FN at 1db0da4e; QEMU with stealing on, every run). A BLOCKED task is
     * on no deque, and its wake still places it by `pin`. */
    w->cpu_affinity = 1;
    scheduler_add_task_to_cpu(w, 1);
    bool blocked; S3_YIELD_UNTIL(blocked, s3_blocked_off_cpu(w), 1000000u);
    if (blocked) {
        w->cpu_affinity = pin;
    } else {
        uart_printf("  s3 block_receiver: W did not block in 1 s: state=%d "
                    "queued on cpu%d assigned_cpu=%u on_cpu=%u ran=%u\n",
                    (int)S3_LD(&w->state), sched_test_find_queued(w),
                    w->assigned_cpu, (unsigned)S3_LD(&w->on_cpu),
                    (unsigned)S3_LD(&s3_w_after));
        s3_reap("s3_W", w);
        return NULL;
    }
    return w;
}

/* Reclaim a READY receiver (queued on some CPU) or a TERMINATED one. */
static void s3_reclaim_receiver(struct task *w)
{
    scheduler_remove_task(w);
    int q = sched_test_find_queued(w);
    if (q >= 0) {
        (void)sched_test_dequeue(w, (uint32_t)q);
    }
    if (S3_LD(&w->state) != TASK_BLOCKED) {
        scheduler_terminate_task(w);
        task_destroy(w);
    } else {
        s3_reap("s3_W", w);
    }
}

/* ----------------------------------------------------------------------------
 * A placement hint written for a BLOCKED task while it is woken
 * (#1241 case 2; the round-3 wake path takes no wait_lock). W (affinity
 * any) blocks in msg_recv. CPU 0 calls sched_migrate_task(W, target) and
 * RI_S3_MIGRATE_HINT holds it for 5 ms with W read as BLOCKED and the hint
 * not yet written; in that window the actor (CPU 1) sends to s3_q, which
 * wakes W and queues it wherever the policy puts it. With the fix the wake
 * waits for wait_lock before queueing (task_wait_quiesce), so the enqueue's
 * assigned_cpu write comes after the hint. The benchmark (no wait_lock)
 * and a round-3 tree without that wait queue W first and then write the
 * hint: W ends on a queue its assigned_cpu does not name (`mismatch`)
 * whenever the policy picked neither the old CPU nor the target (whose
 * rq_locks the migration holds).
 * ---------------------------------------------------------------------------- */
static void test_migrate_blocked_hint_vs_wake(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    s3_q = msg_queue_create(4, 16);
    TEST_ASSERT_NOT_NULL(s3_q);
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    uint32_t mismatch = 0, setup_fail = 0, in_window = 0, lost = 0;
    uint32_t policy_elsewhere = 0;
    for (uint32_t it = 0; it < S3_R3_ITERS; it++) {
        struct task *w = s3_block_receiver(CPU_AFFINITY_ANY);
        if (!w) {
            setup_fail++;
            break;
        }
        struct task *actor = s3_actor_start(1);
        if (!actor) {
            setup_fail++;
            s3_reclaim_receiver(w);
            break;
        }
        uint32_t old = w->assigned_cpu;
        uint32_t target = (old == 3u) ? 2u : 3u;
        S3_ST(&s3_act_point, RI_S3_MIGRATE_HINT);
        S3_ST(&s3_act_late, 0u);
        race_inject_arm(RI_S3_MIGRATE_HINT, 5000u, 1, 0);
        uint32_t r = s3_act_go(s3_act_send_in_window);
        irq_flags_t flags = irq_save();
        (void)sched_migrate_task(w, target);
        bool done = s3_act_wait(r, 2000000u);
        race_inject_disarm(RI_S3_MIGRATE_HINT);
        if (!done || S3_LD(&s3_act_late) || s3_act_rc != IPC_OK) {
            setup_fail++;
        } else {
            in_window++;
        }
        /* One scan gives the queue and assigned_cpu read under that queue's
         * lock, retried for 100 ms. The test used to scan twice and read
         * assigned_cpu unlocked; one FN run of 20 with stealing on at
         * 33eac59c reported `lost` 2 (W on no queue in either scan). The
         * cause is a hypothesis, not captured: with WORK_STEALING=ON the
         * woken W (affinity any) can be stolen while the test looks, and a
         * scan then misses it (it moves to a CPU already scanned, or is
         * between a thief's dequeue and enqueue). 4500 iterations of the
         * old check with this diagnostic print added saw lost 0. The
         * print stays: a line with in_transit=1, or ran=0 and still on no
         * queue 100 ms later, would be a kernel loss, not the test. */
        uint32_t a = 0;
        int q = -1;
        bool queued;
        S3_SPIN_UNTIL(queued, (q = sched_test_find_queued_assigned(w, &a)) >= 0,
                      100000u);
        if (q < 0) {
            lost++;
            if (lost <= 3) {
                task_state_t st0 = S3_LD(&w->state);
                uint32_t tr0 = S3_LD(&w->in_transit), oc0 = S3_LD(&w->on_cpu);
                uint32_t ran0 = S3_LD(&s3_w_after), a0 = w->assigned_cpu;
                s3_spin_us(100000u);
                uart_printf("  s3-r3 hint it=%u: W on no queue: state=%d "
                            "in_transit=%u on_cpu=%u ran=%u assigned_cpu=%u; "
                            "100 ms later state=%d queued on cpu%d ran=%u\n",
                            it, (int)st0, tr0, oc0, ran0, a0,
                            (int)S3_LD(&w->state), sched_test_find_queued(w),
                            (unsigned)S3_LD(&s3_w_after));
            }
        } else {
            if ((uint32_t)q != old && (uint32_t)q != target) {
                policy_elsewhere++;
            }
            if ((uint32_t)q != a) {
                mismatch++;
                if (mismatch <= 3) {
                    uart_printf("  s3-r3 hint it=%u: W on cpu%d's queue, "
                                "assigned_cpu=%u (old %u, target %u)\n",
                                it, q, a, old, target);
                }
            }
        }
        s3_reclaim_receiver(w);
        irq_restore(flags);
        s3_actor_stop(actor);
        s3_msgq_drain();
    }
    s3_hold_stop_all(hold, n_hold);
    s3_msgq_drain();
    TEST_ASSERT_EQUAL_INT(IPC_OK, msg_queue_destroy(s3_q));
    s3_q = NULL;
    uart_printf("  s3-r3 hint-vs-wake: iterations=%u in_window=%u mismatch=%u "
                "policy_elsewhere=%u lost=%u setup_fail=%u cpus=%u\n",
                S3_R3_ITERS, in_window, mismatch, policy_elsewhere, lost,
                setup_fail, cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(mismatch == 0, "assigned_cpu names a queue that does not hold W");
    TEST_ASSERT_EQUAL_UINT32(0, lost);
}

/* ----------------------------------------------------------------------------
 * sched_migrate_task to the CPU a READY task's stale assigned_cpu names,
 * while a mover lands it on a third CPU (sched-1 S3 r3; seen once in 1000
 * tries of test_set_affinity_in_transit at 301b0a22). T is queued on CPU 2
 * and taken off by a mover (sched_test_dequeue_transit): assigned_cpu
 * still 2, in_transit set. CPU 0 calls sched_migrate_task(T, 2), and
 * RI_S3_MIGRATE_SAMECPU holds it for 3 ms between its two reads of the
 * same-CPU branch; in that window the actor (CPU 1) lands T on CPU 3.
 * Fixed (in_transit read first, then assigned_cpu): the first attempt sees
 * the move and retries from CPU 3, so T ends on CPU 2 (rc 0) or rc is 1.
 * With the reads the other way round (301b0a22) the branch sees "assigned_cpu
 * unchanged, not in transit" and returns 0 with T on CPU 3 (`claimed`).
 * ---------------------------------------------------------------------------- */
static void s3_act_land_in_window(void)
{
    bool in;
    S3_SPIN_UNTIL(in, race_inject_delays(RI_S3_MIGRATE_SAMECPU) >= 1, 1000000u);
    if (!in) {
        S3_ST(&s3_act_late, 1u);
    }
    sched_test_enqueue(s3_act_task, S3_LD(&s3_act_cpu));
}

static void test_migrate_same_cpu_vs_landing(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *actor = s3_actor_start(1);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(actor);

    uint32_t claimed = 0, moved = 0, not_moved = 0, rc_bad = 0;
    uint32_t in_window = 0, setup_fail = 0;
    for (uint32_t it = 0; it < S3_R3_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        /* Pinned, so no steal or rebalance takes T off CPU 2 before the
         * test's own mover does (x86-64 make test: a rebalance did once,
         * the dequeue below failed and the late enqueue double-linked T). */
        t->cpu_affinity = 2u;
        scheduler_add_task_to_cpu(t, 2);
        if (!sched_test_dequeue_transit(t, 2)) {
            setup_fail++;
        }
        s3_act_task = t;
        S3_ST(&s3_act_cpu, 3u);
        S3_ST(&s3_act_late, 0u);
        race_inject_arm(RI_S3_MIGRATE_SAMECPU, 3000u, 1, 0);
        uint32_t r = s3_act_go(s3_act_land_in_window);
        int rc = sched_migrate_task(t, 2);
        bool done = s3_act_wait(r, 1000000u);
        race_inject_disarm(RI_S3_MIGRATE_SAMECPU);
        if (!done || S3_LD(&s3_act_late)) {
            setup_fail++;
        } else {
            in_window++;
        }
        int q = sched_test_find_queued(t);
        if (rc == 0 && (q != 2 || t->assigned_cpu != 2u)) {
            claimed++;
            if (claimed <= 3) {
                uart_printf("  s3-r3 samecpu it=%u: rc 0, T on cpu%d's queue "
                            "(assigned_cpu=%u, target 2)\n", it, q, t->assigned_cpu);
            }
        } else if (rc == 0) {
            moved++;
        } else if (rc == 1) {
            not_moved++;
        } else {
            rc_bad++;
        }
        scheduler_remove_task(t);
        q = sched_test_find_queued(t);
        if (q >= 0) {
            (void)sched_test_dequeue(t, (uint32_t)q);
        }
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    s3_actor_stop(actor);
    s3_hold_stop_all(hold, n_hold);
    uart_printf("  s3-r3 samecpu-vs-landing: iterations=%u in_window=%u claimed=%u "
                "moved=%u not_moved=%u rc_bad=%u setup_fail=%u cpus=%u\n",
                S3_R3_ITERS, in_window, claimed, moved, not_moved, rc_bad,
                setup_fail, cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(claimed == 0, "rc 0 but T left on the mover's CPU");
    TEST_ASSERT_EQUAL_UINT32(0, rc_bad);
}

/* ----------------------------------------------------------------------------
 * A wake racing a kill's decision (the round-3 wake path takes no
 * wait_lock). W (CPU 1) blocks in msg_recv. CPU 0 runs `kill W`, and
 * RI_S3_KILL_DECIDE holds it for 3 ms with wait_lock held and W read as
 * BLOCKED; in that window the actor (CPU 1) sends to s3_q, which wakes W.
 * With the fix the wake waits for wait_lock with the queue's lock held, so
 * the kill's detach finds the lock busy, retries, sees READY and kills W
 * from its run queue: kill returns 0, the slot is reclaimed, W never runs.
 * Without that wait the wake unlinks and queues W, and the kill then finds W
 * not linked where wait_kind says (TASK_KILL_INCONSISTENT, `kill_rc_bad`,
 * `not_reclaimed`). The benchmark marks the linked W TERMINATED and the
 * send makes the reclaimed slot READY (`dead_queued`).
 * ---------------------------------------------------------------------------- */
static void test_kill_vs_wake(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    s3_q = msg_queue_create(4, 16);
    TEST_ASSERT_NOT_NULL(s3_q);
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    uint32_t kill_rc_bad = 0, not_reclaimed = 0, dead_queued = 0, ran = 0;
    uint32_t setup_fail = 0;
    for (uint32_t it = 0; it < S3_R3_ITERS; it++) {
        struct task *w = s3_block_receiver(1);
        if (!w) {
            setup_fail++;
            break;
        }
        uint32_t pid = w->id;
        uint32_t gen = w->generation;
        struct task *actor = s3_actor_start(1);
        if (!actor) {
            setup_fail++;
            s3_reclaim_receiver(w);
            break;
        }
        S3_ST(&s3_act_point, RI_S3_KILL_DECIDE);
        S3_ST(&s3_act_late, 0u);
        race_inject_arm(RI_S3_KILL_DECIDE, 3000u, 1, 0);
        uint32_t r = s3_act_go(s3_act_send_in_window);
        int rc = s3_kill_pid(pid);
        bool done = s3_act_wait(r, 2000000u);
        race_inject_disarm(RI_S3_KILL_DECIDE);
        if (!done || S3_LD(&s3_act_late) || s3_act_rc != IPC_OK) {
            setup_fail++;
        }
        bool dead = (w->generation != gen) || (w->id != pid);
        int q = sched_test_find_queued(w);
        if (rc != 0) {
            kill_rc_bad++;
        }
        if (!dead) {
            not_reclaimed++;
        }
        if (dead && q >= 0) {
            dead_queued++;
            (void)sched_test_dequeue(w, (uint32_t)q);
        }
        if (dead && w->id == 0) {
            w->state = TASK_TERMINATED;          /* free slot, not runnable */
        }
        s3_actor_stop(actor);
        if (!dead) {
            /* Not killed: it was woken and runs to completion now. */
            s3_reap("s3_W", w);
        }
        if (S3_LD(&s3_w_after) != 0) {
            ran++;
        }
        if ((rc != 0 || !dead || q >= 0) && kill_rc_bad + dead_queued <= 3) {
            uart_printf("  s3-r3 kill-vs-wake it=%u: kill rc=%d reclaimed=%d "
                        "queued=cpu%d\n", it, rc, dead, q);
        }
        s3_msgq_drain();
    }
    s3_hold_stop_all(hold, n_hold);
    s3_msgq_drain();
    TEST_ASSERT_EQUAL_INT(IPC_OK, msg_queue_destroy(s3_q));
    s3_q = NULL;
    uart_printf("  s3-r3 kill-vs-wake: iterations=%u kill_rc_bad=%u "
                "not_reclaimed=%u dead_queued=%u ran=%u setup_fail=%u\n",
                S3_R3_ITERS, kill_rc_bad, not_reclaimed, dead_queued, ran,
                setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(kill_rc_bad == 0, "kill failed");
    TEST_ASSERT_TRUE_MESSAGE(not_reclaimed == 0, "slot not reclaimed");
    TEST_ASSERT_TRUE_MESSAGE(dead_queued == 0, "the wake queued the killed slot");
    TEST_ASSERT_EQUAL_UINT32(0, ran);
}

/* ----------------------------------------------------------------------------
 * A pi_mutex fast-path acquisition racing a kill's decision (the round-3
 * count takes no wait_lock). W runs on CPU 1 and, once CPU 0's `kill W` is
 * inside RI_S3_KILL_DECIDE (3 ms, wait_lock held, count read as 0), calls
 * pi_mutex_lock on the free s3_m. With the fix W adds to its count, waits
 * for wait_lock, sees the kill's TERMINATED, takes the count back and dies
 * without the mutex. Without that wait (or on the benchmark) W takes s3_m
 * and dies owning it (`dead_owner`): every later locker would block.
 * ---------------------------------------------------------------------------- */
static volatile uint32_t s3_pi_racer_go;

static void s3_pi_racer(void *arg)
{
    (void)arg;
    struct task *self = task_current();
    S3_ST(&s3_pi_racer_go, 1u);
    bool in;
    S3_SPIN_UNTIL(in, race_inject_delays(RI_S3_KILL_DECIDE) >= 1, 1000000u);
    if (!in) {
        S3_ST(&s3_act_late, 1u);
        return;
    }
    pi_mutex_lock(&s3_m);
    __atomic_fetch_add(&s3_w_after, 1u, __ATOMIC_RELAXED);
    bool killed;
    S3_SPIN_UNTIL(killed, S3_LD(&self->state) == TASK_TERMINATED, 200000u);
    if (killed) {
        yield();                                 /* dies here, owning s3_m */
    }
    pi_mutex_unlock(&s3_m);
}

static void test_kill_vs_pi_fast_lock(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    uint32_t dead_owner = 0, kill_rc_bad = 0, not_reclaimed = 0, took = 0;
    uint32_t setup_fail = 0;
    for (uint32_t it = 0; it < S3_R3_ITERS; it++) {
        S3_ST(&s3_w_after, 0u);
        S3_ST(&s3_act_late, 0u);
        S3_ST(&s3_pi_racer_go, 0u);
        race_inject_arm(RI_S3_KILL_DECIDE, 3000u, 1, 0);
        struct task *w = task_create_with_priority("s3_W", s3_pi_racer, NULL,
                                                   TASK_PRIORITY_HIGH);
        if (!w) {
            setup_fail++;
            race_inject_disarm(RI_S3_KILL_DECIDE);
            break;
        }
        uint32_t pid = w->id;
        uint32_t gen = w->generation;
        w->cpu_affinity = 1;
        scheduler_add_task_to_cpu(w, 1);
        bool running; S3_YIELD_UNTIL(running, S3_LD(&s3_pi_racer_go) != 0, 1000000u);
        if (!running) {
            setup_fail++;
        }
        int rc = s3_kill_pid(pid);
        race_inject_disarm(RI_S3_KILL_DECIDE);
        bool dead = (w->generation != gen) || (w->id != pid);
        bool owner = (s3_m.owner == w) && s3_m.locked;
        if (S3_LD(&s3_act_late)) {
            setup_fail++;
        }
        if (S3_LD(&s3_w_after) != 0) {
            took++;
        }
        if (owner) {
            dead_owner++;
            if (dead_owner <= 3) {
                uart_printf("  s3-r3 pi-fast it=%u: killed W (reclaimed=%d) owns "
                            "s3_m\n", it, dead);
            }
            irq_flags_t f = spin_lock_irqsave(&s3_m.guard);
            s3_m.owner = NULL;
            s3_m.wait_head = NULL;
            s3_m.wait_tail = NULL;
            s3_m.locked = 0;
            spin_unlock_irqrestore(&s3_m.guard, f);
        }
        if (rc != 0) {
            kill_rc_bad++;
        }
        if (!dead) {
            not_reclaimed++;
            s3_reap("s3_W", w);
        }
    }
    uart_printf("  s3-r3 kill-vs-pi-fast: iterations=%u dead_owner=%u took_mutex=%u "
                "kill_rc_bad=%u not_reclaimed=%u setup_fail=%u\n",
                S3_R3_ITERS, dead_owner, took, kill_rc_bad, not_reclaimed,
                setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(dead_owner == 0, "the killed task owns the mutex");
    TEST_ASSERT_EQUAL_UINT32(0, kill_rc_bad);
    TEST_ASSERT_EQUAL_UINT32(0, not_reclaimed);
}

/* ----------------------------------------------------------------------------
 * A force-terminate racing a wake's enqueue. W (CPU 1) blocks in msg_recv;
 * the actor (CPU 1) sends to s3_q, which makes W READY, and
 * RI_S3_ENQUEUE_CHECKED holds the actor for 3 ms in
 * scheduler_add_task_to_cpu after its READY check and before rq_lock. In
 * that window CPU 0 calls scheduler_terminate_task(W). With the fix W is in
 * transit (task_wake_locked set in_transit), so terminate waits for the
 * enqueue and then dequeues W. Without in_transit (or on the benchmark)
 * terminate marks the READY, unqueued W TERMINATED and the enqueue then
 * links it (`terminated_queued`); task_destroy would reclaim a queued slot.
 * ---------------------------------------------------------------------------- */
static void test_terminate_vs_wake_enqueue(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    s3_q = msg_queue_create(4, 16);
    TEST_ASSERT_NOT_NULL(s3_q);
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    uint32_t terminated_queued = 0, not_terminated = 0, setup_fail = 0;
    for (uint32_t it = 0; it < S3_R3_ITERS; it++) {
        struct task *w = s3_block_receiver(1);
        if (!w) {
            setup_fail++;
            break;
        }
        struct task *actor = s3_actor_start(1);
        if (!actor) {
            setup_fail++;
            s3_reclaim_receiver(w);
            break;
        }
        race_inject_arm(RI_S3_ENQUEUE_CHECKED, 3000u, 1, 1);
        uint32_t r = s3_act_go(s3_act_send);
        bool in; S3_SPIN_UNTIL(in, race_inject_delays(RI_S3_ENQUEUE_CHECKED) >= 1,
                               1000000u);
        if (!in) {
            setup_fail++;
        }
        irq_flags_t flags = irq_save();
        scheduler_terminate_task(w);
        bool done = s3_act_wait(r, 2000000u);
        race_inject_disarm(RI_S3_ENQUEUE_CHECKED);
        if (!done || s3_act_rc != IPC_OK) {
            setup_fail++;
        }
        int q = sched_test_find_queued(w);
        task_state_t st = S3_LD(&w->state);
        if (q >= 0 && st == TASK_TERMINATED) {
            terminated_queued++;
            if (terminated_queued <= 3) {
                uart_printf("  s3-r3 terminate-vs-wake it=%u: TERMINATED W "
                            "queued on cpu%d\n", it, q);
            }
        } else if (st != TASK_TERMINATED) {
            not_terminated++;
        }
        if (q >= 0) {
            (void)sched_test_dequeue(w, (uint32_t)q);
        }
        irq_restore(flags);
        if (S3_LD(&w->state) == TASK_TERMINATED) {
            task_destroy(w);
        } else {
            s3_reclaim_receiver(w);
        }
        s3_actor_stop(actor);
        s3_msgq_drain();
    }
    s3_hold_stop_all(hold, n_hold);
    s3_msgq_drain();
    TEST_ASSERT_EQUAL_INT(IPC_OK, msg_queue_destroy(s3_q));
    s3_q = NULL;
    uart_printf("  s3-r3 terminate-vs-wake: iterations=%u terminated_queued=%u "
                "not_terminated=%u setup_fail=%u\n", S3_R3_ITERS,
                terminated_queued, not_terminated, setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(terminated_queued == 0,
                             "terminate marked W in transit and the wake queued it");
    TEST_ASSERT_EQUAL_UINT32(0, not_terminated);
}

/* The enqueue keeps in_transit until the task is linked, so that a task is
 * never without a queue and without a mark (#1883: its CPU can die there). */
static volatile uint32_t s3_link_armed;

static void s3_act_enqueue_held(void)
{
    /* Armed here with interrupts masked: no other enqueue takes the delay. */
    irq_flags_t flags = irq_save();
    race_inject_arm(RI_S3_ENQUEUE_LINKED, 3000u, 1, 1);
    S3_ST(&s3_link_armed, 1u);
    sched_test_enqueue(s3_act_task, 1);
    irq_restore(flags);
}

static void test_in_transit_until_linked(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *actor = s3_actor_start(1);
    struct task *t = task_create_with_priority("s3_T", s3_target_entry, NULL,
                                               TASK_PRIORITY_LOW);
    TEST_ASSERT_TRUE(actor != NULL && t != NULL);
    t->cpu_affinity = 1;
    t->in_transit = 2;
    s3_act_task = t;
    S3_ST(&s3_link_armed, 0u);
    const uint32_t r = s3_act_go(s3_act_enqueue_held);
    bool armed, held;
    S3_SPIN_UNTIL(armed, S3_LD(&s3_link_armed) != 0, 1000000u);
    S3_SPIN_UNTIL(held, race_inject_delays(RI_S3_ENQUEUE_LINKED) >= 1, 1000000u);
    const bool linked = sched_cpu_rq(1)->head == t;
    const uint32_t mark = S3_LD(&t->in_transit);
    const bool done = s3_act_wait(r, 2000000u);
    const uint32_t after = S3_LD(&t->in_transit);
    race_inject_disarm(RI_S3_ENQUEUE_LINKED);
    s3_actor_stop(actor);
    s3_reap("s3_T", t);
    TEST_ASSERT_TRUE(armed && held && done);
    TEST_ASSERT_TRUE(linked);
    TEST_ASSERT_EQUAL_UINT32(2, mark);
    TEST_ASSERT_EQUAL_UINT32(0, after);
}

/* ----------------------------------------------------------------------------
 * scheduler_terminate_task against the real movers (sched-1 S3 r3 critic
 * defect 1). test_terminate_in_transit_ready takes T with the test helper
 * sched_test_dequeue_transit, which sets in_transit itself, so it does not
 * cover the stores in sched_try_steal and sched_rebalance_tick. These two
 * tests let the real mover take T and terminate it in the mover's window:
 *
 *  - steal (WORK_STEALING=ON only): T (LOW, affinity any) is queued on CPU
 *    1 behind a holder; CPUs 2 and up are held with empty queues, so the
 *    first of them to run schedule() steals T. RI_S3_STEAL_IN_HAND delays
 *    that thief 3 ms between sched_try_steal's unlock and schedule()'s
 *    add_to_cpu_queue_locked, and CPU 0 calls scheduler_terminate_task(T)
 *    in the delay. CPU 0 has a pinned filler queued so it never steals T
 *    itself. Without the in_transit store in sched_try_steal the terminate
 *    marks T TERMINATED (its remove on CPU 1 finds nothing), the thief then
 *    queues a TERMINATED task (`terminated_queued`, round-2 defect 1).
 *  - rebalance: T is queued on CPU 1 behind the actor (HIGH, never calls
 *    schedule()) with S3_REB_FILL pinned fillers, every other CPU has one
 *    pinned filler (so no CPU steals T), and CPU 0 (IRQs masked) calls
 *    sched_rebalance_tick(0) until it moves T. The actor (CPU 1) calls
 *    scheduler_terminate_task(T) in a 3 ms delay at one of two points:
 *    RI_S3_REBALANCE_IN_HAND (after the rebalance's unlock, before
 *    scheduler_add_task_to_cpu) or RI_S3_ENQUEUE_CHECKED (inside
 *    scheduler_add_task_to_cpu, after its READY check, before rq_lock).
 *    Without the in_transit store in sched_rebalance_tick, a TERMINATED
 *    stored in the second window is queued by the enqueue
 *    (`terminated_queued`); one stored in the first is caught by
 *    scheduler_add_task_to_cpu's READY check, so only the second window
 *    shows the defect.
 *
 * An iteration counts only if T was in the mover's hands when the delay
 * was seen (READY and on no queue): `in_window`. Others (`missed`: the
 * delay hit another task, or nothing moved T in time) are retried with a
 * new T; each test requires at least half its iterations in the window.
 * ---------------------------------------------------------------------------- */
#define S3_MOVER_ITERS   50u
#define S3_MOVER_DELAY   3000u
#define S3_REB_FILL      6u

static volatile uint32_t s3_fill_stop;
static volatile uint32_t s3_fill_ran;

/* A LOW task pinned to one CPU that only keeps that CPU's queue non-empty
 * (a CPU steals only when its queue is empty). It runs only if its CPU
 * has nothing of higher priority; then it yields until told to stop. */
static void s3_filler(void *arg)
{
    (void)arg;
    __atomic_fetch_add(&s3_fill_ran, 1u, __ATOMIC_RELAXED);
    while (!S3_LD(&s3_fill_stop)) {
        yield();
    }
}

static struct task *s3_fill_start(uint32_t cpu)
{
    struct task *f = task_create_with_priority("s3_fill", s3_filler, NULL,
                                               TASK_PRIORITY_LOW);
    if (!f) {
        return NULL;
    }
    f->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(f, cpu);
    return f;
}

/* Call once the CPUs' holders and actor have stopped. Returns how many
 * fillers did not end as they should (the caller asserts 0).
 *
 * The filler on the test task's own CPU never runs: the test task (main_task,
 * TASK_PRIORITY_NORMAL) stays runnable there and is re-queued ahead of the LOW
 * filler on every yield (the #1523 strict-priority pattern; by design, the
 * filler only has to stay queued). It is READY and queued on that CPU by
 * construction, so it is checked to be there and terminated directly, not
 * waited for. Every other filler can run once its CPU's holder or actor has
 * stopped; it must see the flag and exit within 2 s (a timeout counts as a
 * failure, then the filler is terminated so the slot can be reclaimed). */
static uint32_t s3_fill_stop_all(struct task **f, uint32_t n)
{
    uint32_t bad = 0;
    uint32_t self = cpu_id();
    S3_ST(&s3_fill_stop, 1u);
    for (uint32_t i = 0; i < n; i++) {
        struct task *t = f[i];
        f[i] = NULL;
        if (!t) {
            continue;
        }
        if (t->cpu_affinity == self) {
            int q = sched_test_find_queued(t);
            if (q != (int)self || S3_LD(&t->state) != TASK_READY) {
                uart_printf("  s3-r5 filler on cpu%u: queued=%d state=%u "
                            "(expected queued there, READY)\n", self, q,
                            (unsigned)S3_LD(&t->state));
                bad++;
            }
            scheduler_terminate_task(t);
            task_destroy(t);
            continue;
        }
        if (test_wait_task_terminated("s3_fill", t, TEST_WAIT_S(2)) < 0) {
            bad++;
            if (t->state != TASK_TERMINATED) {
                scheduler_terminate_task(t);
            }
        }
        task_destroy(t);
    }
    S3_ST(&s3_fill_stop, 0u);
    return bad;
}

/* T is in a mover's hands: READY and on no run queue. */
static bool s3_in_hand(struct task *t)
{
    return S3_LD(&t->state) == TASK_READY && sched_test_find_queued(t) < 0;
}

/* After the terminate and the mover's delay: classify T, then take it off
 * any queue and reclaim it. */
static void s3_mover_check(const char *what, uint32_t it, struct task *t,
                           uint32_t *terminated_queued, uint32_t *not_terminated)
{
    int q = sched_test_find_queued(t);
    task_state_t st = S3_LD(&t->state);
    if (q >= 0 && st == TASK_TERMINATED) {
        (*terminated_queued)++;
        if (*terminated_queued <= 3) {
            uart_printf("  s3-r4 %s it=%u: TERMINATED T queued on cpu%d after "
                        "terminate returned\n", what, it, q);
        }
    } else if (st != TASK_TERMINATED) {
        (*not_terminated)++;
    }
    if (q >= 0) {
        (void)sched_test_dequeue(t, (uint32_t)q);
    }
    if (S3_LD(&t->state) != TASK_TERMINATED) {
        scheduler_terminate_task(t);
    }
    task_destroy(t);
}

static void test_terminate_vs_real_steal(void)
{
#if !CONFIG_WORK_STEALING
    TEST_IGNORE_MESSAGE("needs WORK_STEALING=ON");
#else
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *fill[1] = { s3_fill_start(0) };
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 1);
    TEST_ASSERT_NOT_NULL(fill[0]);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 1u, "holders started");

    uint32_t in_window = 0, missed = 0, terminated_queued = 0;
    uint32_t not_terminated = 0, waited = 0, setup_fail = 0;
    uint32_t thief_cpus = 0, unnamed = 0;
    for (uint32_t it = 0; it < S3_MOVER_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        race_inject_arm(RI_S3_STEAL_IN_HAND, S3_MOVER_DELAY, 1,
                        RACE_INJECT_ANY_CPU);
        irq_flags_t flags = irq_save();
        scheduler_add_task_to_cpu(t, 1);
        bool hit;
        S3_SPIN_UNTIL(hit, race_inject_delays(RI_S3_STEAL_IN_HAND) >= 1,
                      500000u);
        bool win = hit && s3_in_hand(t);
        uint64_t dt = 0;
        if (win) {
            /* Names the thief, for the case that it dies now (#1883). */
            const uint32_t mark = S3_LD(&t->in_transit);
            unnamed += mark < 2u && s3_in_hand(t) ? 1u : 0u;
            uint64_t t0 = timer_get_count();
            scheduler_terminate_task(t);
            dt = timer_get_count() - t0;
        }
        race_inject_disarm(RI_S3_STEAL_IN_HAND);
        s3_spin_us(2u * S3_MOVER_DELAY);         /* the thief's enqueue */
        irq_restore(flags);
        if (!win) {
            missed++;
            int q = sched_test_find_queued(t);
            if (q >= 0) {
                (void)sched_test_dequeue(t, (uint32_t)q);
            }
            scheduler_terminate_task(t);
            task_destroy(t);
            continue;
        }
        in_window++;
        if (dt > timer_get_frequency() / 1000u) {
            waited++;                            /* waited past 1 ms */
        }
        /* The thief's CPU: its enqueue wrote assigned_cpu, and neither
         * terminate path rewrites it. */
        uint32_t a = S3_LD(&t->assigned_cpu);
        if (a < 32u) {
            thief_cpus |= 1u << a;
        }
        s3_mover_check("steal", it, t, &terminated_queued, &not_terminated);
    }
    s3_hold_stop_all(hold, n_hold);
    uint32_t fill_bad = s3_fill_stop_all(fill, 1);
    uart_printf("  s3-r4 terminate-vs-steal: iterations=%u in_window=%u "
                "missed=%u terminated_queued=%u not_terminated=%u "
                "waited_for_enqueue=%u setup_fail=%u thief_cpu_mask=0x%x "
                "cpus=%u\n", S3_MOVER_ITERS, in_window, missed,
                terminated_queued, not_terminated, waited, setup_fail,
                thief_cpus, cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(terminated_queued == 0,
                             "terminate marked a stolen task, which the thief then queued");
    TEST_ASSERT_TRUE_MESSAGE(unnamed == 0, "in_transit did not name the thief");
    TEST_ASSERT_EQUAL_UINT32(0, not_terminated);
    TEST_ASSERT_TRUE_MESSAGE(in_window >= S3_MOVER_ITERS / 2u,
                             "the steal window was reached in fewer than half the iterations");
    TEST_ASSERT_TRUE_MESSAGE(fill_bad == 0, "a filler did not stop as expected");
#endif
}

/* ----------------------------------------------------------------------------
 * #1241, the stolen outcome (sched-1 S3 r5): a thief takes T between its
 * dequeue and its enqueue while mover A migrates T. WORK_STEALING=ON only,
 * no fillers on the held CPUs, so they are the thieves.
 *
 * T (LOW, affinity any) is queued on CPU 1 behind mover A (HIGH); CPUs 2 and
 * up are held with empty queues, CPU 0 has a pinned filler and runs the
 * iteration with IRQs masked, so only a held CPU can steal T. The first of
 * them to run schedule() takes T, and RI_S3_STEAL_IN_HAND holds it 5 ms
 * between sched_try_steal's unlock and schedule()'s enqueue. With T in the
 * thief's hands (READY, on no queue, in_transit set), CPU 0 starts A's
 * sched_migrate_task(T, 2) and waits for it to return; the iteration counts
 * (`in_window`) only if A returned less than S3_STOLEN_DELAY_US after the
 * last time CPU 0 read the point's delay count as 0. race_inject_hit counts
 * the delay before it starts timing it, so the delay started after that
 * read, and the thief still held T for A's whole call. (A timing bound, not "T still on no queue": a
 * migrate that wrongly queued T itself must still be counted and caught.)
 * Others are `missed` and retried, up to 2 * S3_MOVER_ITERS attempts.
 *
 * Expected, every in-window iteration: A returns 1 (not moved: the remove
 * on CPU 1 finds nothing), and once the thief has queued T, T is on exactly
 * one queue and assigned_cpu names it. Counted: `rc_not_moved` (rc 1),
 * `rc_moved` (rc 0) and `rc_other`, `mismatch` (queue and assigned_cpu
 * disagree, read under that queue's lock), `double_queued` (still on a
 * queue after it was taken off the one found), `lost` (on no queue within
 * 100 ms after the delay) and `ran`. The thieves' CPUs are reported as a
 * mask. Another held CPU may steal T again after the thief queues it; the
 * check takes T off whichever queue holds it, under that queue's lock.
 * ---------------------------------------------------------------------------- */
#define S3_STOLEN_DELAY_US 5000u

static void test_migrate_stolen_mid_migration(void)
{
#if !CONFIG_WORK_STEALING
    TEST_IGNORE_MESSAGE("needs WORK_STEALING=ON");
#else
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    struct task *fill[1] = { s3_fill_start(0) };
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *mover[1] = { s3_mover_start(1) };
    TEST_ASSERT_NOT_NULL(fill[0]);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(mover[0]);
    S3_ST(&s3_mv_count, 0u);
    s3_mv_target[1] = 2;

    const uint64_t delay_ticks =
        timer_get_frequency() * (uint64_t)S3_STOLEN_DELAY_US / 1000000u;
    const uint64_t hit_ticks = timer_get_frequency() / 2u;   /* 500 ms */
    uint32_t attempts = 0, in_window = 0, missed = 0, setup_fail = 0;
    uint32_t rc_not_moved = 0, rc_moved = 0, rc_other = 0;
    uint32_t mismatch = 0, double_queued = 0, lost = 0, ran = 0;
    uint32_t thief_cpus = 0;
    uint32_t ran0 = S3_LD(&s3_target_ran);

    while (in_window < S3_MOVER_ITERS && attempts < 2u * S3_MOVER_ITERS) {
        uint32_t it = ++attempts;
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        s3_mv_task = t;
        s3_mv_rc[1] = -100;
        uint32_t ran_before = S3_LD(&s3_target_ran);
        race_inject_arm(RI_S3_STEAL_IN_HAND, S3_STOLEN_DELAY_US, 1,
                        RACE_INJECT_ANY_CPU);
        irq_flags_t flags = irq_save();
        scheduler_add_task_to_cpu(t, 1);
        /* Wait for the thief's delay; t_zero is the last time the count
         * read 0, a lower bound for the delay's start. */
        bool hit = false;
        uint64_t t_spin = timer_get_count();
        uint64_t t_zero = t_spin;
        for (;;) {
            uint64_t now = timer_get_count();
            if (race_inject_delays(RI_S3_STEAL_IN_HAND) >= 1) {
                hit = true;
                break;
            }
            t_zero = now;
            if (now - t_spin >= hit_ticks) {
                break;
            }
            S3_RELAX();
        }
        bool win = hit && s3_in_hand(t);
        bool done = true, still = false;
        if (win) {
            S3_ST(&s3_mv_round[1], it);
            S3_SPIN_UNTIL(done, S3_LD(&s3_mv_done[1]) == it, 2000000u);
            still = done && timer_get_count() - t_zero < delay_ticks;
        }
        race_inject_disarm(RI_S3_STEAL_IN_HAND);
        s3_spin_us(2u * S3_STOLEN_DELAY_US);     /* the thief's enqueue */

        /* Take T off whichever queue holds it, reading assigned_cpu under
         * that queue's lock; retry if a second steal moves it meanwhile. */
        int q = -1;
        uint32_t a = 0;
        bool got = false;
        for (uint32_t k = 0; k < 1000u && !got; k++) {
            q = sched_test_find_queued_assigned(t, &a);
            if (q >= 0 && sched_test_dequeue(t, (uint32_t)q)) {
                got = true;
            } else {
                s3_spin_us(100u);
            }
        }
        bool again = got && sched_test_find_queued(t) >= 0;
        irq_restore(flags);

        if (!done) {
            setup_fail++;
        }
        if (win && still) {
            in_window++;
            int mrc = s3_mv_rc[1];
            if (mrc == 1) {
                rc_not_moved++;
            } else if (mrc == 0) {
                rc_moved++;
            } else {
                rc_other++;
            }
            if (!got) {
                if (S3_LD(&s3_target_ran) != ran_before) {
                    ran++;
                } else {
                    lost++;
                }
            } else {
                if (a != (uint32_t)q) {
                    mismatch++;
                }
                if (again) {
                    double_queued++;
                }
                thief_cpus |= 1u << ((uint32_t)q & 31u);
            }
            if ((mrc != 1 || !got || a != (uint32_t)q || again) &&
                (rc_moved + rc_other + mismatch + double_queued + lost + ran) <= 3) {
                uart_printf("  s3-r5 stolen it=%u: A rc=%d queued=%d "
                            "assigned_cpu=%u double=%d\n", it, mrc, got ? q : -1,
                            a, again);
            }
        } else {
            missed++;
        }
        if (again) {
            int q2 = sched_test_find_queued(t);
            if (q2 >= 0) {
                (void)sched_test_dequeue(t, (uint32_t)q2);
            }
        }
        if (S3_LD(&t->state) != TASK_TERMINATED) {
            scheduler_terminate_task(t);
        }
        task_destroy(t);
        if (!done) {
            break;
        }
    }

    s3_mover_stop_all(mover, 1);
    s3_hold_stop_all(hold, n_hold);
    uint32_t fill_bad = s3_fill_stop_all(fill, 1);
    uart_printf("  s3-r5 stolen-mid-migration: iterations=%u attempts=%u "
                "in_window=%u missed=%u rc_not_moved=%u rc_moved=%u "
                "rc_other=%u mismatch=%u double_queued=%u lost=%u ran=%u "
                "setup_fail=%u target_ran=%u thief_cpu_mask=0x%x cpus=%u\n",
                S3_MOVER_ITERS, attempts, in_window, missed, rc_not_moved,
                rc_moved, rc_other, mismatch, double_queued, lost, ran,
                setup_fail, S3_LD(&s3_target_ran) - ran0, thief_cpus,
                cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(rc_not_moved == in_window,
                             "A did not return 1 for a task in a thief's hands");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "T ran (a CPU was left free to run it)");
    TEST_ASSERT_TRUE_MESSAGE(lost == 0, "T on no queue after the thief's enqueue");
    TEST_ASSERT_TRUE_MESSAGE(mismatch == 0, "assigned_cpu names a queue that does not hold T");
    TEST_ASSERT_TRUE_MESSAGE(double_queued == 0, "T on two queues");
    TEST_ASSERT_TRUE_MESSAGE(in_window == S3_MOVER_ITERS,
                             "the steal window was reached in fewer than "
                             "S3_MOVER_ITERS of 2 * S3_MOVER_ITERS attempts");
    TEST_ASSERT_TRUE_MESSAGE(fill_bad == 0, "a filler did not stop as expected");
#endif
}

/* The periodic rebalance (sched.c), called directly so the test decides
 * when it runs; sched_heuristic.c calls it from CPU 0's tick. */
extern void sched_rebalance_tick(uint32_t cpu);
extern uint64_t sched_rebalance_get_migrations(void);

static volatile uint32_t s3_reb_point;
static volatile uint32_t s3_reb_win;
static volatile uint64_t s3_reb_dt;

/* Actor action: wait for the armed delay, then terminate s3_act_task if
 * it is in the rebalance's hands. */
static void s3_act_term_in_hand(void)
{
    struct task *t = s3_act_task;
    bool hit;
    S3_SPIN_UNTIL(hit, race_inject_delays(S3_LD(&s3_reb_point)) >= 1, 1000000u);
    uint32_t win = hit && s3_in_hand(t) ? 1u : 0u;
    uint64_t dt = 0;
    if (win) {
        uint64_t t0 = timer_get_count();
        scheduler_terminate_task(t);
        dt = timer_get_count() - t0;
    }
    s3_reb_dt = dt;
    S3_ST(&s3_reb_win, win);
}

static void s3_rebalance_window(uint32_t point, const char *what)
{
    struct task *fill[MAX_CPUS + S3_REB_FILL] = { NULL };
    uint32_t n_fill = 0;
    struct task *hold[MAX_CPUS] = { NULL };
    uint32_t n_hold = s3_hold_from(hold, 2);
    struct task *actor = s3_actor_start(1);
    TEST_ASSERT_TRUE_MESSAGE(n_hold == cpu_count - 2u, "holders started");
    TEST_ASSERT_NOT_NULL(actor);
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        uint32_t k = c == 1u ? S3_REB_FILL : 1u;
        for (uint32_t i = 0; i < k; i++) {
            fill[n_fill] = s3_fill_start(c);
            if (fill[n_fill]) {
                n_fill++;
            }
        }
    }

    uint32_t in_window = 0, missed = 0, terminated_queued = 0;
    uint32_t not_terminated = 0, waited = 0, setup_fail = 0;
    for (uint32_t it = 0; it < S3_MOVER_ITERS; it++) {
        struct task *t = task_create_with_priority("s3_T", s3_target_entry,
                                                   NULL, TASK_PRIORITY_LOW);
        if (!t) {
            setup_fail++;
            break;
        }
        scheduler_add_task_to_cpu(t, 1);
        s3_act_task = t;
        S3_ST(&s3_reb_point, point);
        S3_ST(&s3_reb_win, 0u);
        race_inject_arm(point, S3_MOVER_DELAY, 1, 0u);
        uint32_t r = s3_act_go(s3_act_term_in_hand);
        uint64_t before = sched_rebalance_get_migrations();
        for (uint32_t i = 0; i < 1000u; i++) {
            irq_flags_t flags = irq_save();
            sched_rebalance_tick(0);
            irq_restore(flags);
            if (sched_rebalance_get_migrations() != before) {
                break;
            }
        }
        bool done = s3_act_wait(r, 2000000u);
        race_inject_disarm(point);
        if (!done) {
            setup_fail++;
        }
        if (!S3_LD(&s3_reb_win)) {
            missed++;
            int q = sched_test_find_queued(t);
            if (q >= 0) {
                (void)sched_test_dequeue(t, (uint32_t)q);
            }
            scheduler_terminate_task(t);
            task_destroy(t);
            continue;
        }
        in_window++;
        if (s3_reb_dt > timer_get_frequency() / 1000u) {
            waited++;
        }
        s3_mover_check(what, it, t, &terminated_queued, &not_terminated);
    }
    s3_actor_stop(actor);
    s3_hold_stop_all(hold, n_hold);
    uint32_t fill_bad = s3_fill_stop_all(fill, n_fill);
    uart_printf("  s3-r4 %s: iterations=%u in_window=%u missed=%u "
                "terminated_queued=%u not_terminated=%u waited_for_enqueue=%u "
                "setup_fail=%u fillers=%u cpus=%u\n", what, S3_MOVER_ITERS,
                in_window, missed, terminated_queued, not_terminated, waited,
                setup_fail, n_fill, cpu_count);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(terminated_queued == 0,
                             "terminate marked a rebalanced task, which the enqueue then queued");
    TEST_ASSERT_EQUAL_UINT32(0, not_terminated);
    TEST_ASSERT_TRUE_MESSAGE(in_window >= S3_MOVER_ITERS / 2u,
                             "the rebalance window was reached in fewer than half the iterations");
    TEST_ASSERT_TRUE_MESSAGE(fill_bad == 0, "a filler did not stop as expected");
}

static void test_terminate_vs_real_rebalance(void)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    s3_rebalance_window(RI_S3_REBALANCE_IN_HAND, "terminate-vs-rebalance-unlocked");
    s3_rebalance_window(RI_S3_ENQUEUE_CHECKED, "terminate-vs-rebalance-checked");
}
#endif /* CONFIG_RACE_INJECT */

/* ----------------------------------------------------------------------------
 * Measurement, not a race (critic r2 S3.c item 3): the uncontended
 * pi_mutex_lock + pi_mutex_unlock pair, on CPU 0 with IRQs masked, 5 runs
 * of 10000 pairs; prints the run means in ns. Round 2 added a wait_lock
 * pair to each of the two calls; round 3 replaces them with one atomic add
 * and one full barrier (lock) and one atomic subtract (unlock). Built from
 * the old tree (benchmark) and the head for the comparison; meaningful in
 * a LOCKDEP=OFF test kernel on hardware, or under QEMU icount (instruction
 * counts). The only check is that the mutex is free afterwards.
 * ---------------------------------------------------------------------------- */
#define S3_PI_COST_RUNS   5u
#define S3_PI_COST_PAIRS  10000u

static void test_pi_mutex_fast_path_cost(void)
{
    static pi_mutex_t m = PI_MUTEX_INIT;
    uint32_t ns[S3_PI_COST_RUNS];
    irq_flags_t flags = irq_save();
    for (uint32_t r = 0; r < S3_PI_COST_RUNS; r++) {
        uint64_t t0 = timer_get_count();
        for (uint32_t i = 0; i < S3_PI_COST_PAIRS; i++) {
            pi_mutex_lock(&m);
            pi_mutex_unlock(&m);
        }
        uint64_t dt = timer_get_count() - t0;
        ns[r] = (uint32_t)(dt * 1000000000u / timer_get_frequency() / S3_PI_COST_PAIRS);
    }
    irq_restore(flags);
    uart_printf("  s3-r3 pi-fast-cost: pairs=%u ns_per_pair=%u %u %u %u %u "
                "timer_hz=%u\n", S3_PI_COST_PAIRS, ns[0], ns[1], ns[2], ns[3],
                ns[4], (unsigned)timer_get_frequency());
    TEST_ASSERT_TRUE(m.owner == NULL && m.locked == 0);
}

/* ----------------------------------------------------------------------------
 * No task on a CPU that is not running (#1692).
 *
 * Every other CPU is held by test_cpu_fence_begin() and one is marked not
 * running, so each placement can be read off the run queues before anything
 * moves it. The CPU itself is fine and is marked running again before the
 * fence ends. test_cpu_supervisor.c does it with a CPU that is really off.
 * ---------------------------------------------------------------------------- */
#define NR_TASKS  16u
#define NR_NONE   0xFFu

static uint32_t nr_off;         /* the CPU marked not running */

static void nr_nop(void *arg)
{
    (void)arg;
}

/* The highest running CPU other than CPU 0, where the test task runs. */
static bool nr_pick_cpu(void)
{
    nr_off = cpu_last_online();
    return nr_off != 0 && cpu_id() == 0;
}

static uint32_t nr_policy_off(struct task *t)
{
    (void)t;
    return nr_off;
}

static uint32_t nr_policy_zero(struct task *t)
{
    (void)t;
    return 0;
}

static uint32_t nr_policy_range(struct task *t)
{
    (void)t;
    return cpu_count;
}

static const struct sched_policy_ops nr_ops_off   = { .name = "nr_off",   .assign_cpu = nr_policy_off };
static const struct sched_policy_ops nr_ops_zero  = { .name = "nr_zero",  .assign_cpu = nr_policy_zero };
static const struct sched_policy_ops nr_ops_range = { .name = "nr_range", .assign_cpu = nr_policy_range };

struct nr_placed {
    uint32_t refused;       /* scheduler_add_task() != 0 */
    uint32_t on_off;        /* queued on the CPU that is not running */
    uint32_t nowhere;       /* on no queue */
};

/* Add NR_TASKS unpinned tasks under `policy`; every second one has a
 * deadline, which the heuristic places by another scan. */
static bool nr_place(const struct sched_policy_ops *policy, struct nr_placed *out)
{
    static struct task *t[NR_TASKS];
    const struct sched_policy_ops *before = sched_find_policy(sched_get_policy());
    irq_flags_t flags;
    uint32_t made = 0;

    *out = (struct nr_placed){ 0 };
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        t[i] = task_create("nr", nr_nop, NULL);
        made += t[i] ? 1u : 0u;
        if (t[i] && (i & 1u)) {
            task_set_deadline(t[i], slm_get_time_ns() + 1000000000ull);
        }
    }
    bool ok = made == NR_TASKS && before && sched_set_policy(policy) == 0;
    bool fenced = ok && test_cpu_fence_begin("not running", TEST_WAIT_S(2), &flags);
    if (fenced) {
        smp_set_cpu_online(nr_off, false);
        for (uint32_t i = 0; i < NR_TASKS; i++) {
            out->refused += scheduler_add_task(t[i]) != 0 ? 1u : 0u;
        }
        for (uint32_t i = 0; i < NR_TASKS; i++) {
            int q = sched_test_find_queued(t[i]);
            out->on_off += q == (int)nr_off ? 1u : 0u;
            out->nowhere += q < 0 ? 1u : 0u;
            if (q >= 0) {
                (void)sched_test_dequeue(t[i], (uint32_t)q);
            }
        }
        smp_set_cpu_online(nr_off, true);
        fenced = test_cpu_fence_end(flags);
    }
    if (before) {
        (void)sched_set_policy(before);
    }
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        if (t[i]) {
            scheduler_terminate_task(t[i]);
            task_destroy(t[i]);
        }
    }
    return fenced;
}

static void test_not_running_cpu_gets_no_unpinned_task(void)
{
    static const char *const names[] = { "heuristic", "ai_mlp", "ai_ppo", "ai_xgb" };
    static const struct sched_policy_ops *const stubs[] = {
        &nr_ops_off, &nr_ops_zero, &nr_ops_range
    };
    const uint32_t n_names = sizeof(names) / sizeof(names[0]);
    const uint32_t n_all = n_names + sizeof(stubs) / sizeof(stubs[0]);
    uint32_t bad = 0, ran = 0;

    if (!nr_pick_cpu()) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU and the test task on CPU 0");
        return;
    }
    for (uint32_t i = 0; i < n_all; i++) {
        const struct sched_policy_ops *p =
            i < n_names ? sched_find_policy(names[i]) : stubs[i - n_names];
        if (!p) {
            continue;               /* the AI policies need AI_SCHED=ON */
        }
        struct nr_placed r;
        bool ok = nr_place(p, &r);
        uart_printf("  not-running %s: cpu%u off, %u tasks: refused=%u "
                    "on_off=%u nowhere=%u%s\n", p->name, nr_off, NR_TASKS,
                    r.refused, r.on_off, r.nowhere, ok ? "" : " SETUP FAILED");
        bad += (!ok || r.refused || r.on_off || r.nowhere) ? 1u : 0u;
        ran++;
    }
    TEST_ASSERT_TRUE(ran >= 4u);
    TEST_ASSERT_EQUAL_UINT32(0, bad);
}

/* A pin or an explicit CPU is refused, and nothing changes; the same calls
 * succeed once the CPU runs. */
static void test_not_running_cpu_refuses_pin(void)
{
    if (!nr_pick_cpu()) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU and the test task on CPU 0");
        return;
    }
    struct task *pin = task_create("nr_pin", nr_nop, NULL);
    struct task *any = task_create("nr_any", nr_nop, NULL);
    struct task *queued = task_create("nr_q", nr_nop, NULL);
    struct task *mig = task_create("nr_mig", nr_nop, NULL);     /* unpinned */
    TEST_ASSERT_TRUE(pin && any && queued && mig);
    task_set_affinity(pin, nr_off);
    task_set_affinity(queued, 0);

    irq_flags_t flags;
    int rc[4], rc_on[4], q[4], q_on[4];
    uint32_t aff;
    TEST_ASSERT_TRUE(test_cpu_fence_begin("refuse", TEST_WAIT_S(2), &flags));
    int rc_queued = scheduler_add_task(queued) | scheduler_add_task_to_cpu(mig, 0);
    smp_set_cpu_online(nr_off, false);
    rc[0] = scheduler_add_task(pin);
    q[0] = sched_test_find_queued(pin);
    rc[1] = scheduler_add_task_to_cpu(any, nr_off);
    q[1] = sched_test_find_queued(any);
    rc[2] = sched_migrate_task(mig, nr_off);
    q[2] = sched_test_find_queued(mig);
    rc[3] = sched_set_task_affinity(queued, nr_off);
    q[3] = sched_test_find_queued(queued);
    aff = queued->cpu_affinity;
    smp_set_cpu_online(nr_off, true);
    rc_on[0] = scheduler_add_task(pin);
    q_on[0] = sched_test_find_queued(pin);
    rc_on[1] = scheduler_add_task_to_cpu(any, nr_off);
    q_on[1] = sched_test_find_queued(any);
    rc_on[2] = sched_set_task_affinity(queued, nr_off);
    q_on[2] = sched_test_find_queued(queued);
    rc_on[3] = sched_migrate_task(mig, nr_off);
    q_on[3] = sched_test_find_queued(mig);
    struct task *all[4] = { pin, any, queued, mig };
    for (uint32_t i = 0; i < 4; i++) {
        int c = sched_test_find_queued(all[i]);
        if (c >= 0) {
            (void)sched_test_dequeue(all[i], (uint32_t)c);
        }
    }
    bool ended = test_cpu_fence_end(flags);
    for (uint32_t i = 0; i < 4; i++) {
        scheduler_terminate_task(all[i]);
        task_destroy(all[i]);
    }

    uart_printf("  not-running refuse: cpu%u off: add pinned %d (q%d) add_to_cpu "
                "%d (q%d) migrate %d (q%d) set_affinity %d (q%d aff %u); on: "
                "%d (q%d) %d (q%d) %d (q%d) migrate %d (q%d)\n", nr_off, rc[0],
                q[0], rc[1], q[1], rc[2], q[2], rc[3], q[3], aff, rc_on[0],
                q_on[0], rc_on[1], q_on[1], rc_on[2], q_on[2], rc_on[3],
                q_on[3]);
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_EQUAL_INT(0, rc_queued);
    for (uint32_t i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(-1, rc[i]);
        TEST_ASSERT_EQUAL_INT(i < 2 ? -1 : 0, q[i]);
    }
    TEST_ASSERT_EQUAL_UINT32(0, aff);
    for (uint32_t i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(0, rc_on[i]);
        TEST_ASSERT_EQUAL_INT((int)nr_off, q_on[i]);
    }
}

/* The rebalancer moves tasks from the busiest CPU to the emptiest: never to
 * one that is not running, although its queue is the emptiest of all. */
extern void sched_rebalance_tick(uint32_t cpu);
extern uint64_t sched_rebalance_get_migrations(void);

static void test_not_running_cpu_gets_no_rebalanced_task(void)
{
    static struct task *t[NR_TASKS];
    if (!nr_pick_cpu()) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU and the test task on CPU 0");
        return;
    }
    uint32_t made = 0, on_off = 0, moved = 0, nowhere = 0, moved_on = 0;
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        t[i] = task_create("nr_reb", nr_nop, NULL);
        made += t[i] ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(NR_TASKS, made);
    irq_flags_t flags;
    TEST_ASSERT_TRUE(test_cpu_fence_begin("rebalance", TEST_WAIT_S(2), &flags));
    smp_set_cpu_online(nr_off, false);
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        (void)scheduler_add_task_to_cpu(t[i], 0);
    }
    for (uint32_t i = 0; i < 2000; i++) {
        sched_rebalance_tick(0);
    }
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        int q = sched_test_find_queued(t[i]);
        on_off += q == (int)nr_off ? 1u : 0u;
        nowhere += q < 0 ? 1u : 0u;
        moved += q > 0 ? 1u : 0u;
    }
    /* Balanced now. The empty queue of the CPU that is off must not look
     * like an imbalance that keeps tasks moving. */
    uint64_t settled = sched_rebalance_get_migrations();
    for (uint32_t i = 0; i < 2000; i++) {
        sched_rebalance_tick(0);
    }
    uint32_t restless = (uint32_t)(sched_rebalance_get_migrations() - settled);
    smp_set_cpu_online(nr_off, true);
    /* Control: with the CPU running, the same calls do move tasks to it. */
    for (uint32_t i = 0; i < 2000; i++) {
        sched_rebalance_tick(0);
    }
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        int q = sched_test_find_queued(t[i]);
        moved_on += q == (int)nr_off ? 1u : 0u;
        if (q >= 0) {
            (void)sched_test_dequeue(t[i], (uint32_t)q);
        }
    }
    uint32_t running = cpus_online;
    bool ended = test_cpu_fence_end(flags);
    for (uint32_t i = 0; i < NR_TASKS; i++) {
        scheduler_terminate_task(t[i]);
        task_destroy(t[i]);
    }
    uart_printf("  not-running rebalance: cpu%u off: moved=%u on_off=%u "
                "nowhere=%u then %u more moves; on: moved to it=%u\n", nr_off,
                moved, on_off, nowhere, restless, moved_on);
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_EQUAL_UINT32(0, on_off);
    TEST_ASSERT_EQUAL_UINT32(0, nowhere);
    TEST_ASSERT_EQUAL_UINT32(0, restless);
    TEST_ASSERT_TRUE_MESSAGE(running < 3u || moved > 0, "nothing was rebalanced");
    TEST_ASSERT_TRUE_MESSAGE(moved_on > 0, "nothing moved to the running CPU");
}

/* ---- wake-ups ---- */

enum nr_wait { NR_SLEEP_TIMED, NR_SLEEP_EARLY, NR_MSG, NR_MUTEX, NR_WAITS };
#define NR_SLEEP_MS  400u

static struct msg_queue *nr_queue;
static pi_mutex_t nr_mutex;
static volatile uint32_t nr_woke;
static volatile uint64_t nr_slept_at;

static void nr_waiter(void *arg)
{
    uint32_t msg = 0;
    nr_slept_at = timer_get_count();
    switch ((enum nr_wait)(uintptr_t)arg) {
    case NR_SLEEP_TIMED: task_sleep_ms(NR_SLEEP_MS); break;
    case NR_SLEEP_EARLY: task_sleep_ms(60000); break;
    case NR_MSG:         (void)msg_recv(nr_queue, &msg, MSG_WAIT_FOREVER); break;
    default:             pi_mutex_lock(&nr_mutex); pi_mutex_unlock(&nr_mutex); break;
    }
    nr_woke = 1;
}

/* A task waits, its CPU stops, then the wait ends. *queue is where the
 * wake put it. Returns false if the setup failed. */
static bool nr_wake_case(enum nr_wait how, bool pinned, int *queue, bool *ran)
{
    irq_flags_t flags = 0;
    uint32_t msg = 1;
    *queue = -1;
    nr_woke = 0;
    if (how == NR_MUTEX) {
        pi_mutex_lock(&nr_mutex);
    }
    struct task *t = task_create("nr_wait", nr_waiter, (void *)(uintptr_t)how);
    struct sched_test_held held = sched_test_hold(t);
    if (t && pinned) {
        task_set_affinity(t, nr_off);
    }
    bool ok = t && scheduler_add_task_to_cpu(t, nr_off) == 0;
    for (uint32_t ms = 0; ok && ms < 200 && S3_LD(&t->state) != TASK_BLOCKED; ms++) {
        sleep_ms(1);
    }
    bool fenced = ok && test_cpu_fence_begin("wake", TEST_WAIT_S(2), &flags);
    ok = fenced && S3_LD(&t->state) == TASK_BLOCKED;
    if (!ok) {
        /* Nothing ended the wait: take the waiter off the mutex or the queue
         * before the mutex is let go and the queue is destroyed. */
        if (fenced) {
            (void)test_cpu_fence_end(flags);
        }
        sched_test_release(held);
        if (how == NR_MUTEX) {
            pi_mutex_unlock(&nr_mutex);
        }
        return false;
    }
    t->assigned_cpu = nr_off;           /* even if a thief had run it */
    smp_set_cpu_online(nr_off, false);
    switch (how) {
    case NR_SLEEP_TIMED:
        while (timer_get_count() - nr_slept_at <
               timer_get_frequency() / 1000u * (NR_SLEEP_MS + 5u)) {
            timer_busy_wait_us(100);
        }
        task_wake_sleepers();
        break;
    case NR_SLEEP_EARLY: task_sleep_wake(t); break;
    case NR_MSG:         (void)msg_send(nr_queue, &msg, MSG_NO_WAIT); break;
    default:             pi_mutex_unlock(&nr_mutex); break;
    }
    *queue = sched_test_find_queued(t);
    smp_set_cpu_online(nr_off, true);
    ok = test_cpu_fence_end(flags);
    for (uint32_t ms = 0; ms < 1000 && !nr_woke; ms++) {
        sleep_ms(1);
    }
    *ran = nr_woke != 0;
    sleep_ms(20);           /* its exit; the zombie reaper frees it */
    return ok;
}

static void test_not_running_cpu_wakeups(void)
{
    static const char *const names[NR_WAITS] = { "timed sleep", "early wake",
                                                 "message", "mutex" };
    if (!nr_pick_cpu()) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU and the test task on CPU 0");
        return;
    }
    nr_queue = msg_queue_create(2, sizeof(uint32_t));
    nr_mutex = (pi_mutex_t)PI_MUTEX_INIT;
    const struct sched_policy_ops *before = sched_find_policy(sched_get_policy());
    TEST_ASSERT_TRUE(nr_queue && before);
    /* The policy names the CPU that is not running every time. */
    TEST_ASSERT_EQUAL_INT(0, sched_set_policy(&nr_ops_off));

    uint32_t bad = 0;
    for (uint32_t i = 0; i < 2u * NR_WAITS; i++) {
        bool pinned = (i & 1u) != 0, ran = false;
        int q;
        bool ok = nr_wake_case((enum nr_wait)(i / 2u), pinned, &q, &ran);
        /* Pinned: kept for its CPU. Unpinned: on a running one. */
        bool right = pinned ? q == (int)nr_off : (q >= 0 && q != (int)nr_off);
        uart_printf("  not-running wake (%s, %s): cpu%u off: queued on %d, "
                    "ran=%u%s\n", names[i / 2u], pinned ? "pinned" : "unpinned",
                    nr_off, q, ran ? 1u : 0u, ok ? "" : " SETUP FAILED");
        bad += ok && right && ran ? 0u : 1u;
    }
    (void)sched_set_policy(before);
    msg_queue_destroy(nr_queue);
    TEST_ASSERT_EQUAL_UINT32(0, bad);
}

#if defined(CONFIG_RACE_INJECT)
/* ----------------------------------------------------------------------------
 * A waker killed between making a task READY and queueing it (#1772). The
 * waker (CPU 1) ends the wait of W (pinned to CPU 3), and
 * RI_S3_ENQUEUE_CHECKED holds it for KW_HOLD_US before W is on a run queue.
 * CPU 0 kills the waker in that window. The hold covers several ticks of
 * CPU 1, so with interrupts on, the tick switches the dead waker out for
 * good: W stays READY on no queue, and in the mutex case it owns the mutex.
 * With interrupts masked the kill takes effect after W is queued. Round 0
 * kills nobody.
 * ---------------------------------------------------------------------------- */
#define KW_ROUNDS   4u
#define KW_HOLD_US  50000u

static pi_mutex_t kw_mutex;
static bool kw_use_mutex;
static struct task *kw_w;
static volatile uint32_t kw_ready, kw_go, kw_woke;

static void kw_waiter(void *arg)
{
    (void)arg;
    if (kw_use_mutex) {
        pi_mutex_lock(&kw_mutex);
        pi_mutex_unlock(&kw_mutex);
    } else {
        task_sleep_ms(600000u);
    }
    S3_ST(&kw_woke, 1u);
}

static void kw_waker(void *arg)
{
    (void)arg;
    if (kw_use_mutex) {
        pi_mutex_lock(&kw_mutex);
    }
    S3_ST(&kw_ready, 1u);
    while (!S3_LD(&kw_go)) {
        S3_RELAX();
    }
    race_inject_arm(RI_S3_ENQUEUE_CHECKED, KW_HOLD_US, 1, 1);
    if (kw_use_mutex) {
        pi_mutex_unlock(&kw_mutex);
    } else {
        task_sleep_wake(kw_w);
    }
}

/* One wake. *hit: the kill came while W was on its way to a queue. Returns
 * false if the setup failed. */
static bool kw_round(bool kill, bool *hit, bool *woke, bool *stuck)
{
    bool ok = false, in = false;
    *hit = *woke = *stuck = false;
    S3_ST(&kw_ready, 0u);
    S3_ST(&kw_go, 0u);
    S3_ST(&kw_woke, 0u);
    race_inject_arm(RI_S3_ENQUEUE_CHECKED, 0u, 0u, 1);      /* zero the counts */

    struct task *waker = task_create("kw_waker", kw_waker, NULL);
    struct sched_test_held waker_held = sched_test_hold(waker);
    kw_w = task_create("kw_w", kw_waiter, NULL);
    struct sched_test_held w_held = sched_test_hold(kw_w);
    if (!waker || !kw_w) {
        sched_test_release(waker_held);
        sched_test_release(w_held);
        return false;
    }
    task_set_affinity(waker, 1);
    (void)scheduler_add_task_to_cpu(waker, 1);
    S3_YIELD_UNTIL(ok, S3_LD(&kw_ready) != 0, 2000000u);
    task_set_affinity(kw_w, 3);
    (void)scheduler_add_task_to_cpu(kw_w, 3);
    bool blocked;
    S3_YIELD_UNTIL(blocked, S3_LD(&kw_w->state) == TASK_BLOCKED, 2000000u);
    ok = ok && blocked;

    S3_ST(&kw_go, 1u);
    S3_SPIN_UNTIL(in, race_inject_delays(RI_S3_ENQUEUE_CHECKED) >= 1, 2000000u);
    ok = ok && in;
    if (kill) {
        *hit = S3_LD(&kw_w->state) == TASK_READY && S3_LD(&kw_w->in_transit) != 0;
        int rc = task_kill(waker, waker_held.gen);
        /* A waker that got through before the kill is gone already. */
        ok = ok && (rc == TASK_KILL_OK || !*hit);
    }
    S3_YIELD_UNTIL(*woke, S3_LD(&kw_woke) != 0, 1000000u);
    race_inject_disarm(RI_S3_ENQUEUE_CHECKED);
    /* W has let the mutex go again, so anyone can take it. Checked before the
     * repair below. */
    *stuck = !pi_mutex_trylock(&kw_mutex);
    if (!*stuck) {
        pi_mutex_unlock(&kw_mutex);
    }
    if (!*woke && S3_LD(&kw_w->state) == TASK_READY && sched_test_find_queued(kw_w) < 0) {
        uart_printf("  kill-waker %s: W lost: state=%d in_transit=%u mutex owner=%s\n",
                    kw_use_mutex ? "mutex" : "sleep", (int)kw_w->state,
                    (unsigned)kw_w->in_transit, kw_mutex.owner == kw_w ? "W" : "-");
        scheduler_wake_task(kw_w);          /* what the waker owed it */
        bool late;
        S3_YIELD_UNTIL(late, S3_LD(&kw_woke) != 0, 1000000u);
        ok = ok && late;
    }
    sched_test_release(waker_held);
    sched_test_release(w_held);
    return ok;
}

static void kw_run(bool use_mutex)
{
    if (!s3_enough_cpus()) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs and the test task on CPU 0");
        return;
    }
    uint32_t lost = 0, hits = 0, locked = 0, setup_fail = 0;
    kw_use_mutex = use_mutex;
    for (uint32_t i = 0; i < KW_ROUNDS; i++) {
        bool hit, woke, stuck;
        pi_mutex_init(&kw_mutex);
        setup_fail += kw_round(i > 0, &hit, &woke, &stuck) ? 0u : 1u;
        hits += hit ? 1u : 0u;
        lost += woke ? 0u : 1u;
        locked += stuck ? 1u : 0u;
    }
    uart_printf("  kill-waker %s: rounds=%u killed_in_window=%u lost=%u "
                "mutex_stuck=%u setup_fail=%u\n", use_mutex ? "mutex" : "sleep",
                KW_ROUNDS, hits, lost, locked, setup_fail);
    TEST_ASSERT_EQUAL_UINT32(0, setup_fail);
    TEST_ASSERT_TRUE_MESSAGE(hits > 0, "no kill came inside the window");
    TEST_ASSERT_TRUE_MESSAGE(lost == 0, "the woken task was lost with its killed waker");
    TEST_ASSERT_EQUAL_UINT32(0, locked);
}

static void test_kill_waker_of_sleeper(void) { kw_run(false); }
static void test_kill_waker_of_mutex_waiter(void) { kw_run(true); }
#endif /* CONFIG_RACE_INJECT */

int test_suite_sched_lifecycle(void)
{
    UnityBegin("Migration and Task Lifecycle (S3, #1241 #1147)");
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_migrate_third_cpu_keeps_assigned_cpu);
    RUN_TEST(test_migrate_follows_unlocked_mover);
#endif
    RUN_TEST(test_migrate_movers_stress_assigned_cpu);
    RUN_TEST(test_kill_pi_mutex_waiter);
    RUN_TEST(test_kill_sleeping_task);
    RUN_TEST(test_kill_msg_queue_waiter);
    RUN_TEST(test_kill_msg_send_waiter);
    RUN_TEST(test_lua_kill_pi_mutex_waiter);
    RUN_TEST(test_lua_kill_sleeping_task);
    RUN_TEST(test_lua_kill_msg_send_waiter);
    RUN_TEST(test_terminate_sleeping_task);
    RUN_TEST(test_terminate_pi_mutex_waiter);
    RUN_TEST(test_terminate_msg_recv_waiter);
    RUN_TEST(test_kill_refuses_pi_mutex_holder);
    RUN_TEST(test_kill_ready_task);
    RUN_TEST(test_lua_kill_ready_task);
    RUN_TEST(test_kill_running_task);
    RUN_TEST(test_terminate_in_transit_ready);
    RUN_TEST(test_set_affinity_in_transit);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_set_affinity_held_up);
#endif
    RUN_TEST(test_terminate_leaves_unsettled_blocked);
    RUN_TEST(test_pi_mutex_fast_path_cost);
    RUN_TEST(test_not_running_cpu_gets_no_unpinned_task);
    RUN_TEST(test_not_running_cpu_refuses_pin);
    RUN_TEST(test_not_running_cpu_gets_no_rebalanced_task);
    RUN_TEST(test_not_running_cpu_wakeups);
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_kill_before_block);
    RUN_TEST(test_migrate_blocked_hint_vs_wake);
    RUN_TEST(test_migrate_same_cpu_vs_landing);
    RUN_TEST(test_kill_vs_wake);
    RUN_TEST(test_kill_vs_pi_fast_lock);
    RUN_TEST(test_terminate_vs_wake_enqueue);
    RUN_TEST(test_in_transit_until_linked);
    RUN_TEST(test_terminate_vs_real_steal);
    RUN_TEST(test_migrate_stolen_mid_migration);
    RUN_TEST(test_terminate_vs_real_rebalance);
    RUN_TEST(test_kill_waker_of_sleeper);
    RUN_TEST(test_kill_waker_of_mutex_waiter);
#endif
    return UnityEnd();
}
