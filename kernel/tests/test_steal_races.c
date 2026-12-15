/*
 * test_steal_races.c - work-stealing race reproductions and regression
 * tests (scheduler-correctness gauntlet, epic #1365, component S2).
 *
 *   test_steal_midswitch_outgoing_task  #1216: a thief that read
 *       preempt_disabled[victim] as 0 steals the victim's outgoing task in
 *       its switch window (READY on the queue, context not yet saved).
 *   test_pi_mutex_waiter_steal          #1122: a pi_mutex waiter made READY
 *       by an unlock while it is still running (before its schedule()) is
 *       stolen.
 *   test_steal_aba_recycled_slot        #139: a deque entry captured in an
 *       earlier life of a task_table slot meets the slot's new occupant,
 *       READY on the victim's queue.
 *   test_task_current_migration         #1505: a task preempted between
 *       task_current()'s cpu_id() load and its current_task[cpu] load, and
 *       stolen, must still get itself back.
 *
 * The first two are stress tests with double-run detectors: a per-task
 * "running on" word claimed with an atomic exchange while the task runs
 * test code (a second CPU running the same task finds it set), and a
 * per-task generation stamp kept in a callee-saved local (a context
 * restored from a save older than the last stamp resumes with an old
 * value). With SWITCH_CHECK=ON the kernel's switch-in checks must not move
 * either. Built with RACE_INJECT=ON they arm the S2 delay points
 * (steal_race.h) to hold the racing windows open, and require that the
 * window was reached: steals of a task whose on_cpu was still 1. Without
 * RACE_INJECT they run as short natural-rate stress. All four need
 * WORK_STEALING=ON (ignored otherwise).
 *
 * What keeps these races harmless at the benchmark is schedule()'s
 * switch-in check (pick_ready_locked, ADR 0008): the S2 evidence shows the
 * first two failing with that check removed, and the third failing with
 * sched_try_steal's generation check removed.
 */

#include "unity.h"
#include "test_harness.h"
#include "test_wait.h"
#include "pi_mutex.h"
#include "task.h"
#include "sched.h"
#include "sched_diag.h"
#include "smp.h"
#include "timer.h"
#include "uart.h"
#include "config.h"
#include "steal_race.h"
#include "switch_check.h"
#if CONFIG_WORK_STEALING
#include "../sched/steal_trace.h"
#endif

#include <stdint.h>
#include <stdbool.h>

#if CONFIG_WORK_STEALING

#define SR_MAX_TASKS  8

static volatile uint32_t sr_stop;
static volatile uint32_t sr_bad_dual;
static volatile uint32_t sr_bad_gen;
static volatile uint32_t sr_bad_cs;
static volatile uint32_t sr_first_kind;      /* 1 two CPUs, 2 gen, 3 mutex */
static volatile uint32_t sr_first_task;
static volatile uint32_t sr_in[SR_MAX_TASKS];
static volatile uint64_t sr_gen[SR_MAX_TASKS];
static volatile uint32_t sr_iters[SR_MAX_TASKS];
static struct task *volatile sr_task[SR_MAX_TASKS];
static volatile uint32_t sr_in_cs;

static void sr_note(uint32_t kind, uint32_t i)
{
    uint32_t zero = 0;
    if (__atomic_compare_exchange_n(&sr_first_kind, &zero, kind, false,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        sr_first_task = i;
    }
}

static void sr_reset(void)
{
    sr_stop = 0;
    sr_bad_dual = sr_bad_gen = sr_bad_cs = 0;
    sr_first_kind = sr_first_task = 0;
    sr_in_cs = 0;
    for (uint32_t i = 0; i < SR_MAX_TASKS; i++) {
        sr_in[i] = 0;
        sr_gen[i] = 0;
        sr_iters[i] = 0;
        sr_task[i] = NULL;
    }
}

static void sr_spin_us(uint32_t us)
{
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (timer_get_count() - t0 < (f / 1000000u) * us) {
        __asm__ volatile("" ::: "memory");
    }
}

/* Claim the running-on word for task i; returns false if another CPU
 * held it (the same task running on two CPUs). */
static void sr_enter(uint32_t i)
{
    uint32_t me = cpu_id() + 1;
    uint32_t other = __atomic_exchange_n(&sr_in[i], me, __ATOMIC_ACQ_REL);
    if (other != 0) {
        __atomic_fetch_add(&sr_bad_dual, 1, __ATOMIC_RELAXED);
        sr_note(1, i);
    }
}

static void sr_leave(uint32_t i)
{
    __atomic_store_n(&sr_in[i], 0, __ATOMIC_RELEASE);
}

/* Generation stamp: `local` lives across schedule() in a callee-saved
 * register or stack slot of the task; a resume from a stale save brings
 * back an old value. */
static uint64_t sr_check_gen(uint32_t i, uint64_t local)
{
    uint64_t stamped = __atomic_load_n(&sr_gen[i], __ATOMIC_ACQUIRE);
    if (stamped != local) {
        __atomic_fetch_add(&sr_bad_gen, 1, __ATOMIC_RELAXED);
        sr_note(2, i);
        local = stamped;
    }
    local++;
    __atomic_store_n(&sr_gen[i], local, __ATOMIC_RELEASE);
    return local;
}

static bool sr_all_terminated(void *ctx)
{
    struct task **t = ctx;
    for (uint32_t i = 0; t[i]; i++) {
        if (__atomic_load_n(&t[i]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
            return false;
        }
    }
    return true;
}

static void sr_run_for_ms(uint32_t ms)
{
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (timer_get_count() - t0 < (f / 1000u) * ms) {
        yield();
    }
}

/* Stop, wake any sleeper, wait for every task in `all` (NULL-ended) to
 * exit and destroy the ones that did. Returns false if one did not. */
static bool sr_finish(struct task **all, uint32_t nall, struct task **sleepers,
                      uint32_t nsleep)
{
    __atomic_store_n(&sr_stop, 1, __ATOMIC_RELEASE);
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    bool done = false;
    while (timer_get_count() - t0 < 3 * f) {
        for (uint32_t k = 0; k < nsleep; k++) {
            if (__atomic_load_n(&sleepers[k]->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED) {
                task_sleep_wake(sleepers[k]);
            }
        }
        if (sr_all_terminated(all)) {
            done = true;
            break;
        }
        yield();
    }
#if defined(CONFIG_SWO_DIAG)
    if (!done) {
        sched_swo_diag_dump("steal-races", all, nall);
    }
#endif
    for (uint32_t k = 0; k < nall; k++) {
        struct task *t = all[k];
        if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
            task_destroy(t);
        } else {
            uart_printf("  steal-races: left %s id=%u state=%u on_cpu=%u assigned=%u\n",
                        t->name, t->id, (unsigned)t->state, t->on_cpu,
                        t->assigned_cpu);
        }
    }
    return done;
}

/* ============================================================================
 * #1216: steal of the victim's outgoing task mid-switch.
 *
 * Workers (unpinned) sleep until a waker on CPU 0 wakes them: each wake
 * goes through scheduler_add_task_to_cpu, which pushes the worker to its
 * CPU's steal deque, and the owner never pops it, so while the worker then
 * yields its entry stays valid and every yield puts it back on the queue
 * READY in a switch window. RACE_INJECT=ON holds each thief 200 us after
 * its preempt_disabled[victim] read (RI_S2_STEAL_AFTER_PD) and each
 * switch window 300 us (RI_S2_SWITCH_WINDOW), so thieves that read the
 * flag as 0 reach the deque while the victim is inside the window.
 * ============================================================================ */
#define MS_YIELDS        4
#define MS_RUN_MS_RI     1500
#define MS_RUN_MS        300

static void ms_worker(void *arg)
{
    uint32_t i = (uint32_t)(uintptr_t)arg;
    uint64_t local = 0;
    while (!__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
        sr_enter(i);
        local = sr_check_gen(i, local);
        sr_spin_us(20);
        sr_leave(i);
        for (uint32_t y = 0; y < MS_YIELDS; y++) {
            yield();
            sr_enter(i);
            local = sr_check_gen(i, local);
            sr_leave(i);
        }
        __atomic_fetch_add(&sr_iters[i], 1, __ATOMIC_RELAXED);
        if (!__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
            task_sleep_ms(1000);     /* woken by ms_waker */
        }
    }
}

static volatile uint32_t ms_nworkers;

static void ms_waker(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
        for (uint32_t i = 0; i < ms_nworkers; i++) {
            struct task *t = sr_task[i];
            if (t && __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED) {
                task_sleep_wake(t);
            }
        }
        yield();
    }
}

static void test_steal_midswitch_outgoing_task(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
        return;
    }
    sr_reset();
    uint32_t nw = cpu_count < SR_MAX_TASKS ? cpu_count : SR_MAX_TASKS;
    struct task *all[SR_MAX_TASKS + 2];
    uint32_t nall = 0;
    for (uint32_t i = 0; i < nw; i++) {
        struct task *t = task_create("sr_ms", ms_worker, (void *)(uintptr_t)i);
        TEST_ASSERT_NOT_NULL(t);
        sr_task[i] = t;
        all[nall++] = t;
    }
    ms_nworkers = nw;
    struct task *wk = task_create("sr_wake", ms_waker, NULL);
    TEST_ASSERT_NOT_NULL(wk);
    wk->cpu_affinity = 0;
    all[nall++] = wk;
    all[nall] = NULL;

#if defined(CONFIG_SWITCH_CHECK)
    struct switch_check_stats sc0, sc1;
    switch_check_snapshot(&sc0);
#endif
    uint32_t run_ms = MS_RUN_MS;
#if defined(CONFIG_RACE_INJECT)
    struct steal_race_counts rc0, rc1;
    steal_race_snapshot(&rc0);
    race_inject_arm(RI_S2_STEAL_AFTER_PD, 200, 0xFFFFFFFFu, RACE_INJECT_ANY_CPU);
    race_inject_arm(RI_S2_SWITCH_WINDOW, 300, 0xFFFFFFFFu, RACE_INJECT_ANY_CPU);
    run_ms = MS_RUN_MS_RI;
#endif
    uint32_t att0 = 0, ok0 = 0;
    for (uint32_t c = 0; c < cpu_count; c++) {
        att0 += sched_diag[c].steal_attempts;
        ok0 += sched_diag[c].steal_successes;
    }

    for (uint32_t i = 0; i < nw; i++) {
        scheduler_add_task_to_cpu(sr_task[i], 1 + (i % (cpu_count - 1)));
    }
    scheduler_add_task_to_cpu(wk, 0);
    sr_run_for_ms(run_ms);

#if defined(CONFIG_RACE_INJECT)
    race_inject_disarm(RI_S2_STEAL_AFTER_PD);
    race_inject_disarm(RI_S2_SWITCH_WINDOW);
    steal_race_snapshot(&rc1);
#endif
    bool done = sr_finish(all, nall, all, nw);

    uint32_t iters = 0;
    for (uint32_t i = 0; i < nw; i++) {
        iters += sr_iters[i];
    }
    uint32_t att = 0, ok = 0;
    for (uint32_t c = 0; c < cpu_count; c++) {
        att += sched_diag[c].steal_attempts;
        ok += sched_diag[c].steal_successes;
    }
    uart_printf("  s2-midswitch: workers=%u iters=%u steals=%u/%u two_cpus=%u bad_gen=%u%s",
                nw, iters, ok - ok0, att - att0, sr_bad_dual, sr_bad_gen,
                done ? "" : " NOT-FINISHED");
#if defined(CONFIG_RACE_INJECT)
    uint32_t on_cpu = rc1.steal_on_cpu - rc0.steal_on_cpu;
    uint32_t still_cur = rc1.steal_current - rc0.steal_current;
    uart_printf(" on_cpu_steals=%u midswitch=%u still_current=%u",
                on_cpu, on_cpu - still_cur, still_cur);
#endif
    uart_printf("\n");
#if defined(CONFIG_SWITCH_CHECK)
    switch_check_snapshot(&sc1);
    uart_printf("  s2-midswitch: switch_check switch_ins=%u bad_gen=%u bad_dual=%u\n",
                sc1.switch_ins - sc0.switch_ins, sc1.bad_gen - sc0.bad_gen,
                sc1.bad_dual - sc0.bad_dual);
    TEST_ASSERT_TRUE_MESSAGE((sc0.bad_gen) == (sc1.bad_gen), "switch_check bad_gen");
    TEST_ASSERT_TRUE_MESSAGE((sc0.bad_dual) == (sc1.bad_dual), "switch_check bad_dual");
#endif
    TEST_ASSERT_TRUE_MESSAGE(done, "workers did not finish");
    TEST_ASSERT_TRUE_MESSAGE((0) == (sr_bad_dual), "task ran on two CPUs");
    TEST_ASSERT_TRUE_MESSAGE((0) == (sr_bad_gen), "task resumed from a stale context");
    TEST_ASSERT_TRUE_MESSAGE(iters > 0, "workers made no progress");
#if defined(CONFIG_RACE_INJECT)
    TEST_ASSERT_TRUE_MESSAGE(on_cpu - still_cur > 0,
                             "window not reached: no steal of a task mid-switch");
#endif
}

/* ============================================================================
 * #1122: steal of a pi_mutex waiter that is still running.
 *
 * cpu_count - 2 (at least 2) unpinned contenders loop lock / check / unlock on one
 * mutex, holding it 30 us, so the others block. RACE_INJECT=ON holds each
 * blocking waiter 500 us between dropping the guard (TASK_BLOCKED, queued
 * on the mutex) and its schedule() call (RI_S2_PI_BLOCK_WINDOW); the
 * holder's unlock in that time makes it READY, queues it and pushes it to
 * its CPU's deque, and an idle CPU steals it while it still runs.
 * Detectors: mutual exclusion (a CS entry count that must go 0 -> 1), the
 * running-on word, the generation stamp, and the owner the mutex recorded:
 * on return from pi_mutex_lock it must be the caller. A wrong owner is the
 * #1505 signature (pi_mutex_lock read task_current() as another CPU's task,
 * an idle task or another contender), so a failure names its cause.
 * ============================================================================ */
#define PI_RUN_MS_RI     1500
#define PI_RUN_MS        300

static pi_mutex_t sr_mutex;
static volatile uint32_t sr_bad_owner;        /* owner != caller after lock */
static volatile uint32_t sr_bad_owner_id;     /* first wrong owner's task id */
static volatile uint32_t sr_bad_owner_idle;   /* ... and whether it was an idle task */

static void pi_contender(void *arg)
{
    uint32_t i = (uint32_t)(uintptr_t)arg;
    uint64_t local = 0;
    while (!__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
        pi_mutex_lock(&sr_mutex);
        struct task *owner = sr_mutex.owner;
        if (owner != sr_task[i]) {
            if (__atomic_fetch_add(&sr_bad_owner, 1, __ATOMIC_RELAXED) == 0) {
                sr_bad_owner_id = owner ? owner->id : 0xFFFFFFFFu;
                sr_bad_owner_idle = owner ? (uint32_t)is_idle_task(owner) : 0;
            }
        }
        if (__atomic_add_fetch(&sr_in_cs, 1, __ATOMIC_ACQ_REL) != 1) {
            __atomic_fetch_add(&sr_bad_cs, 1, __ATOMIC_RELAXED);
            sr_note(3, i);
        }
        sr_enter(i);
        local = sr_check_gen(i, local);
        sr_spin_us(30);
        sr_leave(i);
        __atomic_sub_fetch(&sr_in_cs, 1, __ATOMIC_ACQ_REL);
        pi_mutex_unlock(&sr_mutex);
        __atomic_fetch_add(&sr_iters[i], 1, __ATOMIC_RELAXED);
        sr_enter(i);
        local = sr_check_gen(i, local);
        sr_spin_us(5);
        sr_leave(i);
    }
}

static void test_pi_mutex_waiter_steal(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
        return;
    }
    sr_reset();
    sr_bad_owner = sr_bad_owner_id = sr_bad_owner_idle = 0;
    pi_mutex_init(&sr_mutex);
    uint32_t nc = cpu_count > 4 ? cpu_count - 2 : 2;
    if (nc > SR_MAX_TASKS) {
        nc = SR_MAX_TASKS;
    }
    struct task *all[SR_MAX_TASKS + 1];
    for (uint32_t i = 0; i < nc; i++) {
        struct task *t = task_create("sr_pi", pi_contender, (void *)(uintptr_t)i);
        TEST_ASSERT_NOT_NULL(t);
        sr_task[i] = t;
        all[i] = t;
    }
    all[nc] = NULL;

#if defined(CONFIG_SWITCH_CHECK)
    struct switch_check_stats sc0, sc1;
    switch_check_snapshot(&sc0);
#endif
    uint32_t run_ms = PI_RUN_MS;
#if defined(CONFIG_RACE_INJECT)
    struct steal_race_counts rc0, rc1;
    steal_race_snapshot(&rc0);
    race_inject_arm(RI_S2_PI_BLOCK_WINDOW, 500, 0xFFFFFFFFu, RACE_INJECT_ANY_CPU);
    run_ms = PI_RUN_MS_RI;
#endif
    for (uint32_t i = 0; i < nc; i++) {
        scheduler_add_task_to_cpu(sr_task[i], 1 + (i % (cpu_count - 1)));
    }
    sr_run_for_ms(run_ms);
#if defined(CONFIG_RACE_INJECT)
    race_inject_disarm(RI_S2_PI_BLOCK_WINDOW);
    steal_race_snapshot(&rc1);
#endif
    bool done = sr_finish(all, nc, NULL, 0);
    if (!done) {
        struct task *o = sr_mutex.owner;
        uart_printf("  s2-pi-waiter: mutex locked=%u owner=%u wait_head=%u in_cs=%u\n",
                    (unsigned)sr_mutex.locked, o ? o->id : 0,
                    sr_mutex.wait_head ? sr_mutex.wait_head->id : 0, sr_in_cs);
    }

    uint32_t iters = 0;
    for (uint32_t i = 0; i < nc; i++) {
        iters += sr_iters[i];
    }
    uart_printf("  s2-pi-waiter: contenders=%u lock_ops=%u mutex_viol=%u two_cpus=%u bad_gen=%u%s",
                nc, iters, sr_bad_cs, sr_bad_dual, sr_bad_gen,
                done ? "" : " NOT-FINISHED");
    uart_printf(" owner_wrong=%u", sr_bad_owner);
    if (sr_bad_owner != 0) {
        uart_printf(" first_wrong_owner=%u%s", sr_bad_owner_id,
                    sr_bad_owner_idle ? "(idle)" : "");
    }
#if defined(CONFIG_RACE_INJECT)
    uint32_t still_cur = rc1.steal_current - rc0.steal_current;
    uart_printf(" on_cpu_steals=%u still_running=%u window_hits=%u",
                rc1.steal_on_cpu - rc0.steal_on_cpu, still_cur,
                race_inject_delays(RI_S2_PI_BLOCK_WINDOW));
#endif
    uart_printf("\n");
#if defined(CONFIG_SWITCH_CHECK)
    switch_check_snapshot(&sc1);
    uart_printf("  s2-pi-waiter: switch_check switch_ins=%u bad_gen=%u bad_dual=%u\n",
                sc1.switch_ins - sc0.switch_ins, sc1.bad_gen - sc0.bad_gen,
                sc1.bad_dual - sc0.bad_dual);
    TEST_ASSERT_TRUE_MESSAGE((sc0.bad_gen) == (sc1.bad_gen), "switch_check bad_gen");
    TEST_ASSERT_TRUE_MESSAGE((sc0.bad_dual) == (sc1.bad_dual), "switch_check bad_dual");
#endif
    TEST_ASSERT_TRUE_MESSAGE(done, "contenders did not finish");
    TEST_ASSERT_TRUE_MESSAGE((0) == (sr_bad_owner), "pi_mutex recorded another task as owner (#1505)");
    TEST_ASSERT_TRUE_MESSAGE((0) == (sr_bad_cs), "mutual exclusion violated");
    TEST_ASSERT_TRUE_MESSAGE((0) == (sr_bad_dual), "task ran on two CPUs");
    TEST_ASSERT_TRUE_MESSAGE((0) == (sr_bad_gen), "task resumed from a stale context");
    TEST_ASSERT_TRUE_MESSAGE(iters > 0, "no lock operations completed");
#if defined(CONFIG_RACE_INJECT)
    TEST_ASSERT_TRUE_MESSAGE(still_cur > 0,
                             "window not reached: no steal of a still-running waiter");
#endif
}

/* ============================================================================
 * #139: a deque entry from an earlier life of a task_table slot.
 *
 * Deterministic construction (needs 4 CPUs). Every CPU but 0 is isolated (an
 * isolated CPU never steals) and CPU 0 always has a second ready task, so
 * no CPU steals until the test lets CPU 2. All of them, not just 1-3: on the
 * 6-CPU Jetson an idle CPU 4 or 5 could pop and reject e1 first, and CPU 2
 * then saw no stale entry (1 of 4 full-suite boots, sched-1 integration).
 *   1. B1 (pinned, HIGH) spins on CPU 1; X (unpinned, NORMAL) is added to
 *      CPU 1: queued behind B1, entry e1 = (X, gen g) in deque[1].
 *   2. X is migrated to CPU 3 (its entry stays in deque[1]), runs there and
 *      exits; task_destroy bumps the slot's generation to g + 1.
 *   3. Y = task_create() reuses X's slot (same pointer).
 *   4. B3 (pinned, HIGH) spins on CPU 3; Y is added to CPU 3 (its own entry
 *      goes to deque[3]) and migrated to CPU 1: READY on CPU 1's queue
 *      behind B1, assigned CPU 1, unpinned. deque[1] still holds e1.
 *   5. CPU 2 is un-isolated and made to schedule: it pops e1, whose state,
 *      CPU, affinity and queue checks all pass for Y.
 * Correct: e1 is rejected (generation mismatch), Y stays on CPU 1 and has
 * not run. With sched_try_steal's generation check removed, CPU 2 accepts
 * the earlier life's entry and runs Y.
 * ============================================================================ */
static volatile uint32_t aba_stop_b, aba_stop_z;
static volatile uint32_t aba_b_running[MAX_CPUS];
static volatile uint32_t aba_y_ran;      /* cpu + 1 */
static volatile uint32_t aba_x_ran;

static void aba_spinner(void *arg)
{
    uint32_t cpu = (uint32_t)(uintptr_t)arg;
    __atomic_store_n(&aba_b_running[cpu], 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&aba_stop_b, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("" ::: "memory");
    }
}

static void aba_companion(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&aba_stop_z, __ATOMIC_ACQUIRE)) {
        yield();
    }
}

static void aba_x_entry(void *arg)
{
    (void)arg;
    __atomic_store_n(&aba_x_ran, cpu_id() + 1, __ATOMIC_RELEASE);
}

static void aba_y_entry(void *arg)
{
    (void)arg;
    uint32_t zero = 0;
    uint32_t me = cpu_id() + 1;
    __atomic_compare_exchange_n(&aba_y_ran, &zero, me, false,
                                __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

static void aba_nudge_entry(void *arg)
{
    (void)arg;
}

static bool aba_wait_u32(volatile uint32_t *v, uint32_t ms)
{
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (!__atomic_load_n(v, __ATOMIC_ACQUIRE)) {
        if (timer_get_count() - t0 > (f / 1000u) * ms) {
            return false;
        }
        yield();
    }
    return true;
}

static void test_steal_aba_recycled_slot(void)
{
    if (cpu_count < 4) {
        TEST_IGNORE_MESSAGE("needs 4 CPUs");
        return;
    }
    aba_stop_b = aba_stop_z = 0;
    aba_y_ran = aba_x_ran = 0;
    for (uint32_t c = 0; c < MAX_CPUS; c++) {
        aba_b_running[c] = 0;
    }
    struct task *made[8];
    uint32_t nmade = 0;
    const char *why = NULL;
    uint32_t v_gen0 = 0, v_gen1 = 0, att0 = 0, att1 = 0, gen_x = 0;
    struct task *y = NULL;

    for (uint32_t c = 1; c < cpu_count; c++) {
        (void)sched_isolate_core(c);
    }
    struct task *z = task_create("sr_aba_z", aba_companion, NULL);
    TEST_ASSERT_NOT_NULL(z);
    z->cpu_affinity = 0;
    made[nmade++] = z;
    scheduler_add_task_to_cpu(z, 0);

    struct task *b1 = task_create_with_priority("sr_aba_b1", aba_spinner,
                                                (void *)(uintptr_t)1, TASK_PRIORITY_HIGH);
    struct task *b3 = task_create_with_priority("sr_aba_b3", aba_spinner,
                                                (void *)(uintptr_t)3, TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(b1);
    TEST_ASSERT_NOT_NULL(b3);
    b1->cpu_affinity = 1;
    b3->cpu_affinity = 3;
    made[nmade++] = b1;
    made[nmade++] = b3;
    scheduler_add_task_to_cpu(b1, 1);
    if (!aba_wait_u32(&aba_b_running[1], 1000)) {
        why = "B1 never ran on CPU 1";
        goto out;
    }

    /* 1. X behind B1 on CPU 1, entry in deque[1]. */
    struct task *x = task_create_with_priority("sr_aba_x", aba_x_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(x);
    gen_x = x->generation;
    scheduler_add_task_to_cpu(x, 1);

    /* 2. Move X to idle CPU 3, let it run and exit, destroy it. */
    if (sched_migrate_task(x, 3) != 0) {
        why = "migrate X to CPU 3 failed";
        made[nmade++] = x;
        goto out;
    }
    if (test_wait_task_terminated("sr_aba_x", x, TEST_WAIT_S(1)) < 0) {
        why = "X did not run on CPU 3";
        made[nmade++] = x;
        goto out;
    }
    task_destroy(x);

    /* 3. Recycle the slot. */
    y = task_create_with_priority("sr_aba_y", aba_y_entry, NULL, TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(y);
    made[nmade++] = y;
    if (y != x) {
        why = "task_create did not reuse X's slot";
        scheduler_add_task_to_cpu(y, 0);
        goto out;
    }
    if (y->generation == gen_x) {
        why = "generation not bumped by task_destroy";
        scheduler_add_task_to_cpu(y, 0);
        goto out;
    }

    /* 4. Y onto CPU 1's queue through CPU 3, without a push to deque[1]. */
    scheduler_add_task_to_cpu(b3, 3);
    if (!aba_wait_u32(&aba_b_running[3], 1000)) {
        why = "B3 never ran on CPU 3";
        scheduler_add_task_to_cpu(y, 0);
        goto out;
    }
    scheduler_add_task_to_cpu(y, 3);
    if (sched_migrate_task(y, 1) != 0 || y->assigned_cpu != 1) {
        why = "migrate Y to CPU 1 failed";
        goto out;
    }

    /* 5. Let CPU 2 steal. */
    v_gen0 = sched_steal_trace_cpu(2)->v_gen;
    att0 = sched_diag[2].steal_attempts;
    (void)sched_unisolate_core(2);
    struct task *nudge = task_create("sr_aba_n", aba_nudge_entry, NULL);
    TEST_ASSERT_NOT_NULL(nudge);
    nudge->cpu_affinity = 2;
    made[nmade++] = nudge;
    scheduler_add_task_to_cpu(nudge, 2);
    (void)test_wait_task_terminated("sr_aba_n", nudge, TEST_WAIT_S(1));
    {
        uint64_t f = timer_get_frequency();
        uint64_t t0 = timer_get_count();
        while (timer_get_count() - t0 < (f / 1000u) * 50 &&
               !__atomic_load_n(&aba_y_ran, __ATOMIC_ACQUIRE)) {
            yield();
        }
    }
    v_gen1 = sched_steal_trace_cpu(2)->v_gen;
    att1 = sched_diag[2].steal_attempts;

out:
    {
        uint32_t y_ran_before_release = __atomic_load_n(&aba_y_ran, __ATOMIC_ACQUIRE);
        uint32_t y_assigned = y ? y->assigned_cpu : 0xFF;
        uart_printf("  s2-aba: slot_reused=%u gen %u->%u cpu2 steal_attempts=%u v_gen=%u "
                    "y_assigned=%u y_ran_on=%d%s%s\n",
                    (unsigned)(y != NULL && why == NULL), gen_x,
                    y ? y->generation : 0, att1 - att0, v_gen1 - v_gen0, y_assigned,
                    (int)y_ran_before_release - 1, why ? " setup: " : "",
                    why ? why : "");

        /* Release: B1 and B3 stop, Y runs on CPU 1 (or wherever it is). */
        __atomic_store_n(&aba_stop_b, 1, __ATOMIC_RELEASE);
        for (uint32_t c = 1; c < cpu_count; c++) {
            (void)sched_unisolate_core(c);
        }
        if (y) {
            (void)aba_wait_u32(&aba_y_ran, 1000);
        }
        __atomic_store_n(&aba_stop_z, 1, __ATOMIC_RELEASE);
        made[nmade] = NULL;
        (void)test_wait_until("sr_aba_all", sr_all_terminated, made, TEST_WAIT_S(2));
        for (uint32_t k = 0; k < nmade; k++) {
            if (__atomic_load_n(&made[k]->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
                task_destroy(made[k]);
            }
        }

        TEST_ASSERT_TRUE_MESSAGE(why == NULL, why ? why : "");
        TEST_ASSERT_TRUE_MESSAGE(att1 > att0, "CPU 2 made no steal attempt");
        TEST_ASSERT_TRUE_MESSAGE((0) == (y_ran_before_release), "earlier life's deque entry accepted: Y stolen and run");
        TEST_ASSERT_TRUE_MESSAGE((1) == (y_assigned), "Y left CPU 1");
        TEST_ASSERT_TRUE_MESSAGE(v_gen1 > v_gen0, "CPU 2 rejected no entry on generation");
    }
}

/* ============================================================================
 * #1505: task_current() across a preemption and a steal.
 *
 * task_current() is cpu_id() followed by current_task[cpu]. If a tick lands
 * between the two loads and a thief steals the preempted task, the task
 * resumes on another CPU still holding the old id and reads the task the old
 * CPU runs now. In test_pi_mutex_waiter_steal on x86-64 that made task_exit
 * terminate another task (TASK_TERMINATED on the wrong task, then
 * "task_exit: schedule returned!" for the real one, 2 of 1200 iterations).
 *
 * cpu_count unpinned workers, all queued on CPU 0 (the CPU that takes ticks
 * on every platform), alternate a busy phase that calls task_current() in a
 * loop with a short sleep, so CPUs keep going idle and stealing READY
 * workers. Every call must return the worker itself. RACE_INJECT=ON holds
 * every task_current() call 1 ms between its two loads (RI_S2_TASK_CURRENT),
 * so about one tick in ten lands inside the window.
 * ============================================================================ */
#define TC_RUN_MS_RI     1500
#define TC_RUN_MS        300
#define TC_BUSY_US       3000

static volatile uint32_t tc_wrong;          /* task_current() != the caller */
static volatile uint32_t tc_moved;          /* cpu_id() differed across the call */
static volatile uint32_t tc_calls;
static volatile uint32_t tc_first_wrong_id; /* id of the task returned instead */

static void tc_worker(void *arg)
{
    uint32_t i = (uint32_t)(uintptr_t)arg;
    struct task *me = sr_task[i];
    uint64_t f = timer_get_frequency();
    while (!__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
        uint64_t t0 = timer_get_count();
        while (timer_get_count() - t0 < (f / 1000000u) * TC_BUSY_US &&
               !__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
            uint32_t c0 = cpu_id();
            struct task *t = task_current();
            uint32_t c1 = cpu_id();
            __atomic_fetch_add(&tc_calls, 1, __ATOMIC_RELAXED);
            if (c0 != c1) {
                __atomic_fetch_add(&tc_moved, 1, __ATOMIC_RELAXED);
            }
            if (t != me) {
                uint32_t zero = 0;
                (void)__atomic_compare_exchange_n(&tc_first_wrong_id, &zero,
                                                  t ? t->id : 0xFFFFFFFFu, false,
                                                  __ATOMIC_RELAXED, __ATOMIC_RELAXED);
                __atomic_fetch_add(&tc_wrong, 1, __ATOMIC_RELAXED);
            }
        }
        __atomic_fetch_add(&sr_iters[i], 1, __ATOMIC_RELAXED);
        if (!__atomic_load_n(&sr_stop, __ATOMIC_ACQUIRE)) {
            task_sleep_ms(1);
        }
    }
}

#if defined(CONFIG_RACE_INJECT)
/* Consecutive RACE_INJECT iterations in which no call migrated across the
 * window, kept across TEST_REPEAT iterations. Forced runs at the round-2
 * head had at most 3 in a row (ARM64) and 1 (x86-64) in 2100 iterations;
 * TC_UNEXERCISED_MAX in a row means the injection no longer opens the
 * window, and the test fails instead of passing vacuously. */
#define TC_UNEXERCISED_MAX 10u
static uint32_t tc_unexercised_streak;
#endif

static void test_task_current_migration(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
        return;
    }
    sr_reset();
    tc_wrong = tc_moved = tc_calls = tc_first_wrong_id = 0;
    uint32_t nt = cpu_count > SR_MAX_TASKS ? SR_MAX_TASKS : cpu_count;
    struct task *all[SR_MAX_TASKS + 1];
    for (uint32_t i = 0; i < nt; i++) {
        struct task *t = task_create("sr_tc", tc_worker, (void *)(uintptr_t)i);
        TEST_ASSERT_NOT_NULL(t);
        sr_task[i] = t;          /* published before the task can run */
        all[i] = t;
    }
    all[nt] = NULL;

    uint32_t run_ms = TC_RUN_MS;
#if defined(CONFIG_RACE_INJECT)
    race_inject_arm(RI_S2_TASK_CURRENT, 1000, 0xFFFFFFFFu, RACE_INJECT_ANY_CPU);
    run_ms = TC_RUN_MS_RI;
#endif
    for (uint32_t i = 0; i < nt; i++) {
        scheduler_add_task_to_cpu(sr_task[i], 0);
    }
    sr_run_for_ms(run_ms);
#if defined(CONFIG_RACE_INJECT)
    race_inject_disarm(RI_S2_TASK_CURRENT);
#endif
    bool done = sr_finish(all, nt, NULL, 0);

    uint32_t iters = 0;
    for (uint32_t i = 0; i < nt; i++) {
        iters += sr_iters[i];
    }
    uart_printf("  s2-task-current: workers=%u phases=%u calls=%u moved_across_call=%u "
                "wrong_task=%u first_wrong_id=%u%s",
                nt, iters, tc_calls, tc_moved, tc_wrong, tc_first_wrong_id,
                done ? "" : " NOT-FINISHED");
#if defined(CONFIG_RACE_INJECT)
    uart_printf(" window_delays=%u", race_inject_delays(RI_S2_TASK_CURRENT));
#endif
    /* A call that migrated is the only one that can catch the #1505 race.
     * Without RACE_INJECT none may migrate (ARM64 QEMU: only CPU 0 ticks,
     * so a busy worker is rarely preempted; even on x86-64, where every CPU
     * ticks, about 1 run in 10 has none), so say so instead of passing as if
     * the window had been tested. */
    if (tc_moved == 0) {
        uart_printf(" WINDOW-NOT-EXERCISED");
    }
    uart_printf("\n");
    TEST_ASSERT_TRUE_MESSAGE(done, "workers did not finish");
    TEST_ASSERT_TRUE_MESSAGE((0) == (tc_wrong), "task_current() returned another task");
    TEST_ASSERT_TRUE_MESSAGE(tc_calls > 0, "workers made no calls");
#if defined(CONFIG_RACE_INJECT)
    TEST_ASSERT_TRUE_MESSAGE(race_inject_delays(RI_S2_TASK_CURRENT) > 0,
                             "window not reached: no delay between the two loads");
    tc_unexercised_streak = (tc_moved == 0) ? tc_unexercised_streak + 1 : 0;
    TEST_ASSERT_TRUE_MESSAGE(tc_unexercised_streak < TC_UNEXERCISED_MAX,
                             "window not exercised: no call migrated in "
                             "10 consecutive iterations (TC_UNEXERCISED_MAX)");
#endif
}

#endif /* CONFIG_WORK_STEALING */

int test_suite_steal_races(void)
{
    UNITY_BEGIN();
#if CONFIG_WORK_STEALING
    RUN_TEST(test_steal_aba_recycled_slot);           /* #139 */
    RUN_TEST(test_steal_midswitch_outgoing_task);     /* #1216 */
    RUN_TEST(test_pi_mutex_waiter_steal);             /* #1122 */
    RUN_TEST(test_task_current_migration);            /* #1505 */
#endif
    return UNITY_END();
}
