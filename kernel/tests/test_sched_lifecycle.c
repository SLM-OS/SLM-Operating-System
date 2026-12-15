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
#include "test_harness.h"
#include "test_wait.h"
#include "task.h"
#include "sched.h"
#include "smp.h"
#include "timer.h"
#include "spinlock.h"
#include "pi_mutex.h"
#include "ipc.h"
#include "uart.h"
#include "shell_internal.h"
#include "race_points_s3.h"
#include "lua_slm.h"
#include <stdint.h>
#include <stdbool.h>

#if defined(PLATFORM_X86_64)
#define S3_RELAX() __asm__ volatile("pause" ::: "memory")
#else
#define S3_RELAX() __asm__ volatile("yield" ::: "memory")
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
 * as `ran` and fails the test, as in the stress test.
 * ============================================================================ */
#if defined(CONFIG_RACE_INJECT)
#define S3_1241_ITERS     100u
#define S3_1241_DELAY_US  5000u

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

    uart_printf("  s3-1241 forced: iterations=%u entered=%u in_window=%u mismatch=%u "
                "left_queued=%u lost=%u ran=%u setup_fail=%u target_ran=%u "
                "ran_cpus=0x%x cpus=%u\n",
                S3_1241_ITERS, entered, in_window, mismatch, left_queued, lost,
                ran, setup_fail, S3_LD(&s3_target_ran) - ran0,
                S3_LD(&s3_target_cpus), cpu_count);
    TEST_ASSERT_TRUE_MESSAGE((setup_fail) == 0, "setup");
    TEST_ASSERT_TRUE_MESSAGE(entered >= S3_1241_ITERS / 2,
                             "window entered in at least half the iterations");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "T ran (a CPU was left free to steal it)");
    TEST_ASSERT_TRUE_MESSAGE((mismatch) == 0, "assigned_cpu names a queue that does not hold T");
    TEST_ASSERT_TRUE_MESSAGE((left_queued) == 0, "remove left T queued");
    TEST_ASSERT_TRUE_MESSAGE((lost) == 0, "T on no queue");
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
 * Only iterations where CPU 0's move landed inside A's delay count
 * (`entered`); CPU 0 takes no wait_lock, so that is nearly all of them.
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
    S3_ST(&s3_mv_count, 0u);
    s3_mv_target[1] = 2;

    uint32_t entered = 0, mismatch = 0, not_moved = 0, left_queued = 0;
    uint32_t lost = 0, ran = 0, setup_fail = 0, moved_by_cpu0 = 0;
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
        s3_mv_rc[1] = -100;
        uint32_t ran_before = S3_LD(&s3_target_ran);

        irq_flags_t flags = irq_save();
        scheduler_add_task_to_cpu(t, 1);
        race_inject_arm(RI_S3_MIGRATE_SNAPSHOT, S3_1241_DELAY_US, 1, 1);
        S3_ST(&s3_mv_round[1], it);

        bool armed; S3_SPIN_UNTIL(armed, race_inject_delays(RI_S3_MIGRATE_SNAPSHOT) >= 1,
                                   1000000u);
        bool in = armed && S3_LD(&s3_mv_done[1]) != it;
        /* The unlocked move: what a thief or sched_rebalance does. */
        bool cpu0_moved = false;
        if (in && sched_test_dequeue(t, 1)) {
            scheduler_add_task_to_cpu(t, 3);
            cpu0_moved = true;
        }
        bool still_in = in && S3_LD(&s3_mv_done[1]) != it;
        if (cpu0_moved && still_in) {
            entered++;
        }
        if (cpu0_moved) {
            moved_by_cpu0++;
        }
        bool done; S3_SPIN_UNTIL(done, S3_LD(&s3_mv_done[1]) == it, 2000000u);
        race_inject_disarm(RI_S3_MIGRATE_SNAPSHOT);
        if (!armed || !done) {
            setup_fail++;
        }

        int q = sched_test_find_queued(t);
        uint32_t a = t->assigned_cpu;
        int mrc = s3_mv_rc[1];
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
        } else if (cpu0_moved && still_in && (q != 2 || mrc != 0)) {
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

    uart_printf("  s3-1241 unlocked: iterations=%u entered=%u moved_by_cpu0=%u "
                "mismatch=%u not_moved=%u left_queued=%u lost=%u ran=%u "
                "setup_fail=%u target_ran=%u cpus=%u\n",
                S3_1241_ITERS, entered, moved_by_cpu0, mismatch, not_moved,
                left_queued, lost, ran, setup_fail,
                S3_LD(&s3_target_ran) - ran0, cpu_count);
    TEST_ASSERT_TRUE_MESSAGE((setup_fail) == 0, "setup");
    TEST_ASSERT_TRUE_MESSAGE(entered >= S3_1241_ITERS / 2,
                             "unlocked move inside A's window in at least half the iterations");
    TEST_ASSERT_TRUE_MESSAGE(ran == 0, "T ran (a CPU was left free to steal it)");
    TEST_ASSERT_TRUE_MESSAGE((lost) == 0, "T on no queue");
    TEST_ASSERT_TRUE_MESSAGE((mismatch) == 0, "assigned_cpu names a queue that does not hold T");
    TEST_ASSERT_TRUE_MESSAGE((left_queued) == 0, "remove left T queued");
    TEST_ASSERT_TRUE_MESSAGE((not_moved) == 0, "migration did not follow T to its queue");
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
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_kill_before_block);
#endif
    return UnityEnd();
}
