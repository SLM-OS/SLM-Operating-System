/*
 * Tests for the #216 Tier 2 CPU resurrection supervisor.
 *
 * On every ARM64 platform: parameter validation, and the snapshot API.
 *
 * In QEMU ARM64 and Pi 5 test kernels, which build the real supervisor
 * without starting its task (CPU_SUPERVISOR_TEST_HOOKS), also its decision,
 * with the supervisor's ticks made here (#1686):
 *   - a busy CPU, and one that is on but does not schedule, keep their run
 *     queue, online flag and boot flag;
 *   - only the PSCI answer OFF leads to a restart;
 *   - a CPU that turned itself off is found and comes back;
 *   - what its death means for its tasks, for parallel loops and for the next
 *     restart (#1733). On a Pi 5 these tests take a real page fault on the
 *     CPU; in QEMU, where a fault only halts the CPU, the task makes the calls
 *     that the end of the Pi 5 fault handler makes.
 */

#include "unity.h"
#include "../include/cpu_par.h"
#include "../include/cpu_supervisor.h"
#include "../include/fault_dump.h"
#include "../include/pi_mutex.h"
#include "../include/smp.h"
#include "../include/sched.h"
#include "../include/spinlock.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "user_abi_test.h"

static void test_resurrect_rejects_cpu_zero(void)
{
    int rc = cpu_supervisor_resurrect(0);
    TEST_ASSERT_MESSAGE(rc < 0,
        "cpu_supervisor_resurrect(0) must fail — CPU 0 hosts the "
        "supervisor task itself");
}

static void test_resurrect_rejects_out_of_range(void)
{
    int rc = cpu_supervisor_resurrect(MAX_CPUS + 1);
    TEST_ASSERT_MESSAGE(rc < 0,
        "cpu_supervisor_resurrect must reject CPU ids beyond MAX_CPUS");
}

static void test_resurrect_rejects_unconfigured_cpu(void)
{
    /* cpu_count is the number of CPUs actually online; cpu_count..MAX_CPUS-1
     * is the unconfigured tail. The validator rejects those without ever
     * touching PSCI. */
    if (cpu_count >= MAX_CPUS) {
        TEST_IGNORE_MESSAGE("system has MAX_CPUS configured — no tail to test");
    }
    int rc = cpu_supervisor_resurrect(cpu_count);
    TEST_ASSERT_MESSAGE(rc < 0,
        "cpu_supervisor_resurrect must reject ids in the unconfigured "
        "range [cpu_count, MAX_CPUS)");
}

static void test_get_stats_zero_baseline(void)
{
    /* On platforms that compile out the supervisor body, the snapshot
     * must still produce a clean zero struct so callers don't read
     * garbage. On platforms with the body live, stats may be non-zero
     * if the supervisor has been running for a while; this test only
     * asserts the call doesn't crash and the output struct was
     * actually written. */
    struct cpu_supervisor_stats stats;
    /* Pre-fill with a non-zero pattern so we can detect "untouched"
     * vs "explicitly zeroed". */
    memset(&stats, 0xAA, sizeof(stats));
    cpu_supervisor_get_stats(&stats);

    /* If get_stats was a no-op, the pre-fill pattern would survive
     * verbatim. Assert at least one field has been overwritten away
     * from the 0xAA pattern. dormancy_warnings is the most reliable
     * candidate — at boot it's typically 0; any real value differs
     * from the pre-fill. */
    TEST_ASSERT_MESSAGE(stats.dormancy_warnings != 0xAAAAAAAAAAAAAAAAULL,
        "dormancy_warnings still holds the pre-fill pattern — "
        "cpu_supervisor_get_stats appears to be a no-op");
    TEST_ASSERT_MESSAGE(stats.frozen_samples[0] != 0xAAAAAAAAU,
        "frozen_samples[0] still holds the pre-fill pattern — "
        "cpu_supervisor_get_stats appears to be a no-op");

    /* And sanity-check that the value is plausible. dormancy_warnings
     * is one warning per dormancy episode — at boot it should be
     * close to zero. */
    TEST_ASSERT_MESSAGE(stats.dormancy_warnings < 1000000ULL,
        "dormancy_warnings count is implausibly large — supervisor "
        "stats may not be initialized");
}

static void test_get_stats_null_safe(void)
{
    /* Spec: passing NULL must be safe (no fault). Mirrors the contract
     * of other slmos diagnostic snapshot APIs. */
    cpu_supervisor_get_stats(NULL);
    TEST_ASSERT_TRUE(true);
}

#if defined(CPU_SUPERVISOR_TEST_HOOKS)

#define SV_CPU          cpu_last_online()   /* the CPU these tests keep busy or turn off */
#define SV_TASKS        2u
#define SV_TICKS        (3u * SUPERVISOR_TEST_THRESHOLD)
#define SV_WAIT_MS      2000u

static volatile uint32_t sv_stop;           /* ends the busy tasks */
static volatile uint32_t sv_release;        /* ends the holder */
static volatile uint32_t sv_holding;
static volatile uint32_t sv_passes[SV_TASKS];
static volatile uint32_t sv_done[SV_TASKS];
static struct task *sv_task[SV_TASKS];

static void sv_busy_task(void *arg)
{
    uint32_t i = (uint32_t)(uintptr_t)arg;
    while (!sv_stop) {
        sv_passes[i]++;
        timer_busy_wait_us(500);
        yield();
    }
    sv_done[i] = 1;
}

/* Keeps its CPU without a tick or a schedule(): alive, but every counter
 * the supervisor samples stands still. */
static void sv_holder_task(void *arg)
{
    (void)arg;
    irq_flags_t flags = irq_save();
    sv_holding = 1;
    while (!sv_release) {
        timer_busy_wait_us(10);
    }
    irq_restore(flags);
    sv_holding = 0;
}

static bool sv_wait_set(volatile uint32_t *flag)
{
    for (uint32_t ms = 0; ms < SV_WAIT_MS && !*flag; ms++) {
        sleep_ms(1);
    }
    return *flag != 0;
}

static struct task *sv_spawn(void (*fn)(void *), uint32_t arg, uint32_t cpu)
{
    struct task *t = task_create("sv", fn, (void *)(uintptr_t)arg);
    if (t) {
        task_set_affinity(t, cpu);
        scheduler_add_task_to_cpu(t, cpu);
    }
    return t;
}

static bool sv_spawn_busy(uint32_t cpu)
{
    bool ok = true;
    sv_stop = 0;
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        sv_passes[i] = 0;
        sv_done[i] = 0;
        sv_task[i] = sv_spawn(sv_busy_task, i, cpu);
        ok = ok && sv_task[i] != NULL;
    }
    return ok;
}

/* How many busy tasks still run: each must make a pass from now on. */
static uint32_t sv_count_progressing(void)
{
    uint32_t before[SV_TASKS], alive = 0;
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        before[i] = sv_passes[i];
    }
    sleep_ms(200);
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        alive += sv_passes[i] != before[i] ? 1u : 0u;
    }
    return alive;
}

/* Let the busy tasks end. One that a failed test lost is queued again, so
 * that the suites after this one start clean. */
static void sv_finish_busy(uint32_t cpu)
{
    sv_stop = 1;
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        if (sv_task[i] && !sv_wait_set(&sv_done[i]) &&
            sv_task[i]->state == TASK_READY &&
            sched_test_find_queued(sv_task[i]) < 0) {
            scheduler_add_task_to_cpu(sv_task[i], cpu);
            (void)sv_wait_set(&sv_done[i]);
        }
    }
    sleep_ms(20);       /* the exits */
}

/* What nobody may change on a CPU that is alive. */
struct sv_cpu_state {
    uint32_t queued;        /* busy tasks on the CPU's run queue */
    uint32_t ready_count;
    uint32_t online;
    uint32_t cpus_online;
    uint32_t boot_flag;
};

static struct sv_cpu_state sv_read_state(uint32_t cpu)
{
    struct sv_cpu_state s = {
        .ready_count = sched_cpu_rq(cpu)->ready_count,
        .online = cpu_is_online(cpu) ? 1u : 0u,
        .cpus_online = cpus_online,
        .boot_flag = cpu_boot_flag[cpu],
    };
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        s.queued += sched_test_find_queued(sv_task[i]) == (int)cpu ? 1u : 0u;
    }
    return s;
}

static bool sv_same_state(const struct sv_cpu_state *a,
                          const struct sv_cpu_state *b)
{
    return a->queued == b->queued && a->ready_count == b->ready_count &&
           a->online == b->online && a->cpus_online == b->cpus_online &&
           a->boot_flag == b->boot_flag;
}

/* PSCI answers for the supervisor: sv_fake_answer for the first
 * sv_fake_count questions, the real one after that. */
static int sv_fake_answer;
static uint32_t sv_fake_count;
static uint32_t sv_psci_calls;

static int sv_affinity_info(uint64_t mpidr)
{
    if (sv_psci_calls++ < sv_fake_count) {
        return sv_fake_answer;
    }
    return psci_affinity_info(mpidr);
}

static void sv_fake_psci(int answer, uint32_t count)
{
    sv_fake_answer = answer;
    sv_fake_count = count;
    sv_psci_calls = 0;
    cpu_supervisor_set_affinity_info_for_test(sv_affinity_info);
}

/* #1686: a CPU that never idles is busy, not dead. */
static void test_supervisor_leaves_busy_cpu_alone(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    const uint32_t cpu = SV_CPU;
    struct cpu_supervisor_stats s0, s1;
    uint32_t most_frozen = 0;

    bool spawned = sv_spawn_busy(cpu);
    sleep_ms(50);
    sv_fake_psci(0, 0);
    cpu_supervisor_get_stats(&s0);
    cpu_supervisor_seed_for_test();
    uint32_t idle0 = sched_diag[cpu].idle_loops;
    for (uint32_t n = 0; n < SV_TICKS; n++) {
        sleep_ms(50);
        cpu_supervisor_tick_for_test();
        cpu_supervisor_get_stats(&s1);
        if (s1.frozen_samples[cpu] > most_frozen) {
            most_frozen = s1.frozen_samples[cpu];
        }
    }
    uint32_t idled = sched_diag[cpu].idle_loops - idle0;
    uint32_t psci_calls = sv_psci_calls;
    cpu_supervisor_set_affinity_info_for_test(NULL);
    uint32_t alive = sv_count_progressing();
    sv_finish_busy(cpu);

    uart_printf("[SV] busy: idle passes=%u most frozen=%u psci calls=%u "
                "attempts=%lu progressing=%u of %u\n", idled, most_frozen,
                psci_calls, (unsigned long)(s1.resurrect_attempts[cpu] -
                                            s0.resurrect_attempts[cpu]),
                alive, SV_TASKS);
    TEST_ASSERT_TRUE_MESSAGE(spawned, "task_create failed");
    TEST_ASSERT_EQUAL_INT(SV_TASKS, alive);
    TEST_ASSERT_EQUAL_INT(0, idled);        /* else the test proves nothing */
    TEST_ASSERT_TRUE_MESSAGE(most_frozen < SUPERVISOR_TEST_THRESHOLD,
        "a CPU that schedules all the time was taken for a stopped one");
    TEST_ASSERT_EQUAL_INT(0, psci_calls);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_attempts[cpu], s1.resurrect_attempts[cpu]);
}

/*
 * One case with SV_CPU held by a task that stops every counter and the busy
 * tasks waiting behind it. `ticks` supervisor ticks, or one manual call when
 * it is 0 (its return code goes to *rc). True if nothing on the CPU changed
 * and both tasks ran afterwards.
 */
static bool sv_held_case(const char *what, uint32_t ticks, int *rc,
                         uint64_t *attempts)
{
    const uint32_t cpu = SV_CPU;
    struct cpu_supervisor_stats s0, s1;

    sv_release = 0;
    sv_holding = 0;
    struct task *holder = sv_spawn(sv_holder_task, 0, cpu);
    bool held = holder && sv_wait_set(&sv_holding);
    bool ok = sv_spawn_busy(cpu) && held;

    struct sv_cpu_state before = sv_read_state(cpu);
    ok = ok && before.queued == SV_TASKS;
    cpu_supervisor_get_stats(&s0);
    cpu_supervisor_seed_for_test();
    for (uint32_t n = 0; n < ticks; n++) {
        sleep_ms(30);       /* so that the idle CPUs tick in between */
        cpu_supervisor_tick_for_test();
    }
    if (ticks == 0) {
        *rc = cpu_supervisor_resurrect(cpu);
    }
    cpu_supervisor_get_stats(&s1);
    struct sv_cpu_state after = sv_read_state(cpu);

    cpu_supervisor_set_affinity_info_for_test(NULL);
    sv_release = 1;
    uint32_t alive = sv_count_progressing();
    sv_finish_busy(cpu);
    *attempts = s1.resurrect_attempts[cpu] - s0.resurrect_attempts[cpu];

    uart_printf("[SV] %s: queued %u->%u ready %u->%u online %u->%u "
                "cpus_online %u->%u boot_flag 0x%x->0x%x progressing=%u of %u "
                "attempts=%lu\n", what, before.queued, after.queued,
                before.ready_count, after.ready_count, before.online,
                after.online, before.cpus_online, after.cpus_online,
                before.boot_flag, after.boot_flag, alive, SV_TASKS,
                (unsigned long)*attempts);
    return ok && sv_same_state(&before, &after) && alive == SV_TASKS;
}

/* No tick and no schedule() for the threshold, and still PSCI says ON. */
static void test_supervisor_asks_psci_before_restart(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    struct cpu_supervisor_stats s0, s1;
    uint64_t attempts;
    int rc = 0;

    cpu_supervisor_get_stats(&s0);
    TEST_ASSERT_TRUE(sv_held_case("held, ticks", SV_TICKS, &rc, &attempts));
    TEST_ASSERT_EQUAL_INT(0, attempts);
    cpu_supervisor_get_stats(&s1);
    /* One warning for the episode, not one per tick. */
    TEST_ASSERT_EQUAL_INT(s0.dormancy_warnings + 1, s1.dormancy_warnings);
}

/* `cpu resurrect <N>` on a CPU that is on. */
static void test_resurrect_refuses_cpu_that_is_on(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    uint64_t attempts;
    int rc = 0;

    TEST_ASSERT_TRUE(sv_held_case("held, manual", 0, &rc, &attempts));
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_INT(0, attempts);
}

/* ON_PENDING and an error are not OFF, on both paths. */
static void test_resurrect_needs_psci_off(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    static const struct { int answer; int rc; const char *what; } cases[] = {
        { PSCI_AFF_ON_PENDING, -2, "ON_PENDING" },
        { PSCI_INTERNAL_FAILURE, -3, "INTERNAL_FAILURE" },
    };
    for (uint32_t i = 0; i < 2; i++) {
        uint64_t attempts;
        int rc = 0;
        sv_fake_psci(cases[i].answer, UINT32_MAX);
        TEST_ASSERT_TRUE(sv_held_case(cases[i].what, 0, &rc, &attempts));
        TEST_ASSERT_EQUAL_INT(cases[i].rc, rc);
        TEST_ASSERT_EQUAL_INT(0, attempts);
        sv_fake_psci(cases[i].answer, UINT32_MAX);
        TEST_ASSERT_TRUE(sv_held_case(cases[i].what, SV_TICKS, &rc, &attempts));
        TEST_ASSERT_EQUAL_INT(0, attempts);
    }
}

/* Another caller restarted the CPU after this one read OFF: the second
 * question, under the queue lock, must see that. */
static void test_resurrect_rechecks_under_queue_lock(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    uint64_t attempts;
    int rc = 0;

    sv_fake_psci(PSCI_AFF_OFF, 1);
    TEST_ASSERT_TRUE(sv_held_case("stale OFF", 0, &rc, &attempts));
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_INT(0, attempts);
}

/* PSCI contradicts itself: OFF, then ALREADY_ON. The tasks stay. */
static void test_resurrect_already_on_keeps_queue(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    uint64_t attempts;
    int rc = 0;

    cpu_supervisor_forget_faults_for_test(SV_CPU);
    sv_fake_psci(PSCI_AFF_OFF, UINT32_MAX);
    TEST_ASSERT_TRUE(sv_held_case("false OFF", 0, &rc, &attempts));
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_INT(1, attempts);
}

enum sv_how {
    SV_OFF,             /* psci_cpu_off() and nothing else */
    SV_FAULT,           /* a page fault, see the top of the file */
    SV_OFF_LOCKED,      /* holding its own run-queue lock */
    SV_OFF_WAIT_LOCKED, /* holding its task's wait_lock */
    SV_OFF_MUTEX,       /* its task holding sv_lost_mutex */
    SV_OFF_NESTED,      /* as SV_OFF_LOCKED, after a fault inside its dump */
};
static pi_mutex_t sv_lost_mutex = PI_MUTEX_INIT;

static void sv_stop_cpu(enum sv_how how)
{
    (void)irq_save();
    if (how == SV_FAULT) {
#if defined(PLATFORM_RASPI5)
        (void)*(volatile uint64_t *)(uintptr_t)0x00007F0000000000ULL;
#else
        (void)fault_dump_begin();
        fault_dump_end();
#endif
    } else if (how == SV_OFF_LOCKED) {
        sched_test_take_own_rq_lock();
    } else if (how == SV_OFF_WAIT_LOCKED) {
        (void)task_wait_lock_inspect(task_current());
    } else if (how == SV_OFF_MUTEX) {
        (void)pi_mutex_trylock(&sv_lost_mutex);
    } else if (how == SV_OFF_NESTED) {
        cpu_par_cpu_lost_unread();
        sched_test_take_own_rq_lock();
    }
    psci_cpu_off();
}

/* Holds its CPU, so that tasks queue up behind it, and takes it down once
 * sv_release is set. */
static void sv_off_task(void *arg)
{
    (void)irq_save();
    sv_holding = 1;
    while (!sv_release) {
        timer_busy_wait_us(10);
    }
    sv_holding = 0;
    sv_stop_cpu((enum sv_how)(uintptr_t)arg);
}

static struct task *sv_spawn_dying_task(uint32_t cpu, enum sv_how how)
{
    sv_holding = 0;
    sv_release = 0;
    struct task *t = sv_spawn(sv_off_task, (uint32_t)how, cpu);
    return t && sv_wait_set(&sv_holding) ? t : NULL;
}

static struct task *sv_spawn_off_task(uint32_t cpu)
{
    return sv_spawn_dying_task(cpu, SV_OFF);
}

/* Let it go; the PSCI state after that. */
static int sv_turn_off(uint32_t cpu)
{
    int state = PSCI_AFF_ON;
    sv_release = 1;
    for (uint32_t ms = 0; ms < SV_WAIT_MS && state != PSCI_AFF_OFF; ms++) {
        sleep_ms(1);
        state = psci_affinity_info(cpu_logical_map[cpu]);
    }
    return state;
}

/* Task slots in use, once tasks that have ended are reclaimed. */
static uint32_t sv_slots(void)
{
    uint32_t used = 0;
    sleep_ms(50);
    while (task_reclaim_orphan()) {
    }
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        used += task_slot(i)->id != 0 ? 1u : 0u;
    }
    return used;
}

/* What the last death of a CPU did to the task `id`, or -1. */
static int sv_fate(uint32_t id)
{
    const struct sched_dead_list *l = cpu_supervisor_last_dead_for_test();
    for (uint32_t i = 0; i < l->count; i++) {
        if (l->task[i].id == id) {
            return (int)l->task[i].fate;
        }
    }
    return -1;
}

static uint32_t sv_ms_since(uint64_t t0)
{
    return (uint32_t)((timer_get_count() - t0) * 1000u / timer_get_frequency());
}

/* #216: a CPU that is really off comes back, and works. */
static void test_supervisor_restarts_cpu_that_is_off(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    const uint32_t cpu = SV_CPU;
    const uint64_t mpidr = cpu_logical_map[cpu];
    const uint32_t online0 = cpus_online;
    struct task *old_idle = sched_cpu_rq(cpu)->idle_task;
    struct cpu_supervisor_stats s0, s1;

    cpu_supervisor_forget_faults_for_test(cpu);
    const uint32_t slots0 = sv_slots();
    int state0 = psci_affinity_info(mpidr);
    struct task *off = sv_spawn_off_task(cpu);
    TEST_ASSERT_NOT_NULL(off);
    /* Pinned tasks waiting on the CPU when it dies: it runs them later. */
    bool spawned = sv_spawn_busy(cpu);
    int state1 = sv_turn_off(cpu);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_ON, state0);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state1);

    cpu_supervisor_get_stats(&s0);
    cpu_supervisor_seed_for_test();
    uint32_t ticks = 0;
    do {
        sleep_ms(30);
        cpu_supervisor_tick_for_test();
        ticks++;
        cpu_supervisor_get_stats(&s1);
    } while (ticks < SV_TICKS &&
             s1.resurrect_attempts[cpu] == s0.resurrect_attempts[cpu]);
    int state2 = psci_affinity_info(mpidr);
    uint32_t alive = sv_count_progressing();
    sv_finish_busy(cpu);
    const uint32_t slots1 = sv_slots();

    uart_printf("[SV] off: psci %d->%d->%d after %u ticks, "
                "progressing=%u of %u, online=%u cpus_online %u->%u, "
                "task slots %u->%u\n",
                state0, state1, state2, ticks, alive, SV_TASKS,
                cpu_is_online(cpu) ? 1u : 0u, online0, cpus_online, slots0, slots1);
    TEST_ASSERT_TRUE_MESSAGE(spawned, "task_create failed");
    /* psci_cpu_off() marks the CPU, so one look is enough. The threshold is for
     * one that stands still without a word (the PSCI test above). */
    TEST_ASSERT_EQUAL_INT(1, ticks);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_ON, state2);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_attempts[cpu] + 1, s1.resurrect_attempts[cpu]);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_successes[cpu] + 1, s1.resurrect_successes[cpu]);
    TEST_ASSERT_EQUAL_INT(SV_TASKS, alive);
    TEST_ASSERT_TRUE(cpu_is_online(cpu));
    TEST_ASSERT_EQUAL_INT(online0, cpus_online);
    /* Neither the task that was running nor an idle task is left behind. */
    TEST_ASSERT_EQUAL_PTR(old_idle, sched_cpu_rq(cpu)->idle_task);
    TEST_ASSERT_EQUAL_INT(slots0, slots1);
}

/* #1692: while a CPU is off no task goes there, and one queued between its
 * restart and its first schedule() runs. */
#define SV_UNPINNED  16u
#define SV_NOWHERE   0xFFu
static volatile uint32_t sv_ran_on[SV_UNPINNED];

static void sv_where_task(void *arg)
{
    sv_ran_on[(uintptr_t)arg] = cpu_id();
}

static void test_cpu_that_is_off_gets_no_tasks(void)
{
    const uint32_t cpu = cpu_last_online();
    if (cpu == 0) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    const uint32_t online0 = cpus_online;
    cpu_supervisor_forget_faults_for_test(cpu);
    struct task *off = sv_spawn_off_task(cpu);
    TEST_ASSERT_NOT_NULL(off);
    int state = sv_turn_off(cpu);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);

    bool online1 = cpu_is_online(cpu);
    uint32_t count1 = cpus_online;
    for (uint32_t i = 0; i < SV_UNPINNED; i++) {
        sv_ran_on[i] = SV_NOWHERE;
        struct task *t = task_create("sv_any", sv_where_task, (void *)(uintptr_t)i);
        if (t) {
            (void)scheduler_add_task(t);
        }
    }
    uint32_t ran = 0;
    for (uint32_t ms = 0; ms < SV_WAIT_MS && ran < SV_UNPINNED; ms++) {
        sleep_ms(1);
        ran = 0;
        for (uint32_t i = 0; i < SV_UNPINNED; i++) {
            ran += sv_ran_on[i] != SV_NOWHERE ? 1u : 0u;
        }
    }
    struct task *pin = task_create("sv_pin", sv_where_task, NULL);
    TEST_ASSERT_NOT_NULL(pin);
    task_set_affinity(pin, cpu);
    int refused = scheduler_add_task(pin);
    int pin_queued = sched_test_find_queued(pin);
    if (refused != 0) {
        scheduler_terminate_task(pin);
        task_destroy(pin);
    }

    /* The boot flag is set before the CPU's first schedule(). */
    int rc = cpu_supervisor_resurrect(cpu);
    bool online2 = cpu_is_online(cpu);
    bool spawned = sv_spawn_busy(cpu);
    uint32_t alive = sv_count_progressing();
    sv_finish_busy(cpu);

    uart_printf("[SV] no tasks while off: cpu%u online=%u cpus_online %u->%u->%u, "
                "unpinned ran=%u of %u, pinned add=%d queued=%d; restart=%d "
                "online=%u progressing=%u of %u\n", cpu, online1 ? 1u : 0u,
                online0, count1, cpus_online, ran, SV_UNPINNED, refused,
                pin_queued, rc, online2 ? 1u : 0u, alive, SV_TASKS);
    TEST_ASSERT_FALSE(online1);
    TEST_ASSERT_EQUAL_INT(online0 - 1u, count1);
    TEST_ASSERT_EQUAL_INT(SV_UNPINNED, ran);
    TEST_ASSERT_EQUAL_INT(-1, refused);
    TEST_ASSERT_EQUAL_INT(-1, pin_queued);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(online2);
    TEST_ASSERT_TRUE(spawned);
    TEST_ASSERT_EQUAL_INT(SV_TASKS, alive);
    TEST_ASSERT_EQUAL_INT(online0, cpus_online);
}

/* ---- What the death of a CPU means (#1733) ---- */

/* A short task queued on `cpu` behind the one that takes it down. It records
 * where it ran in sv_ran_on[slot]. */
static struct task *sv_queue_behind(uint32_t cpu, uint32_t slot, bool pinned)
{
    sv_ran_on[slot] = SV_NOWHERE;
    struct task *t = task_create(pinned ? "sv_pinned" : "sv_free", sv_where_task,
                                 (void *)(uintptr_t)slot);
    if (t != NULL) {
        if (pinned) {
            task_set_affinity(t, cpu);
        }
        (void)scheduler_add_task_to_cpu(t, cpu);
    }
    return t;
}

static bool sv_ran(uint32_t slot)
{
    for (uint32_t ms = 0; ms < SV_WAIT_MS && sv_ran_on[slot] == SV_NOWHERE; ms++) {
        sleep_ms(1);
    }
    return sv_ran_on[slot] != SV_NOWHERE;
}

/* Blocks until it is woken, then records where it runs. */
static void sv_sleeper_task(void *arg)
{
    task_sleep_ms(600000u);
    sv_ran_on[(uintptr_t)arg] = cpu_id();
}

static struct task *sv_wait_blocked(struct task *t)
{
    for (uint32_t ms = 0; t && ms < SV_WAIT_MS && t->state != TASK_BLOCKED; ms++) {
        sleep_ms(1);
    }
    return t && t->state == TASK_BLOCKED ? t : NULL;
}

static struct task *sv_spawn_sleeper(uint32_t cpu, uint32_t slot)
{
    sv_ran_on[slot] = SV_NOWHERE;
    return sv_wait_blocked(sv_spawn(sv_sleeper_task, slot, cpu));
}

/* A task as schedule() leaves it when `cpu` stops halfway through switching to
 * it: off the queue, not yet current. */
static struct task *sv_half_switched(uint32_t cpu)
{
    struct task *t = task_create("sv_half", sv_where_task, NULL);
    if (t != NULL) {
        t->assigned_cpu = cpu;
        t->on_cpu = cpu + 1u;
        t->state = TASK_RUNNING;
    }
    return t;
}

/* The running task is over, for everybody who asks; an unpinned queued task
 * runs elsewhere, and so does one the CPU was stealing; a pinned one runs on its
 * CPU once that is back. So does one that is woken while the CPU is off. Every
 * task the CPU was in is over, one of another CPU is not. */
static void test_death_settles_the_tasks(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU;
    cpu_supervisor_forget_faults_for_test(cpu);
    const uint32_t slots0 = sv_slots();

    struct task *sleeper = sv_spawn_sleeper(cpu, 2);
    struct task *dying = sv_spawn_dying_task(cpu, SV_FAULT);
    TEST_ASSERT_TRUE(sleeper != NULL && dying != NULL);
    const uint32_t dying_gen = dying->generation, dying_id = dying->id;
    struct task *pinned = sv_queue_behind(cpu, 0, true);
    struct task *unpinned = sv_queue_behind(cpu, 1, false);
    TEST_ASSERT_TRUE(pinned != NULL && unpinned != NULL);
    const uint32_t pinned_id = pinned->id, unpinned_id = unpinned->id;
    int state = sv_turn_off(cpu);
    const bool over_early = task_is_over(dying, dying_gen);
    task_sleep_wake(sleeper);
    struct task *half = sv_half_switched(cpu), *other = sv_half_switched(1u);
    /* As sched_try_steal() leaves it on its way to the thief's queue. */
    struct task *stolen = task_create("sv_stolen", sv_where_task, (void *)(uintptr_t)3);
    TEST_ASSERT_TRUE(half != NULL && other != NULL && stolen != NULL);
    const uint32_t half_id = half->id, stolen_id = stolen->id;
    sv_ran_on[3] = SV_NOWHERE;
    stolen->in_transit = (uint8_t)(cpu + 1u);

    int rc = cpu_supervisor_resurrect(cpu);
    const bool over = task_is_over(dying, dying_gen);
    const int kill = task_kill(dying, dying_gen);
    const bool pinned_ran = sv_ran(0), unpinned_ran = sv_ran(1), woken_ran = sv_ran(2);
    const bool stolen_ran = sv_ran(3);
    const int half_fate = sv_fate(half_id), other_fate = sv_fate(other->id);
    const bool other_kept = other->state == TASK_RUNNING && other->on_cpu == 2u;
    other->on_cpu = 0;
    other->state = TASK_TERMINATED;
    task_destroy(other);
    const uint32_t slots1 = sv_slots();

    uart_printf("[SV] death: rc=%d over %u->%u kill=%d fates %d %d %d, pinned on "
                "%u, unpinned on %u, slots %u->%u\n", rc, over_early ? 1u : 0u,
                over ? 1u : 0u, kill, sv_fate(dying_id), sv_fate(pinned_id),
                sv_fate(unpinned_id), sv_ran_on[0], sv_ran_on[1], slots0, slots1);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_FALSE(over_early);      /* else the test proves nothing */
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE_MESSAGE(over, "the task that died with its CPU still counts");
    /* Its slot is still its own, for whoever has the pointer. */
    TEST_ASSERT_EQUAL_INT(TASK_KILL_ALREADY, kill);
    TEST_ASSERT_TRUE_MESSAGE(stolen_ran, "a task in the dead CPU's hands was lost");
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_MOVED, sv_fate(stolen_id));
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_RUNNING, sv_fate(dying_id));
    TEST_ASSERT_TRUE(pinned_ran);
    TEST_ASSERT_EQUAL_INT(cpu, sv_ran_on[0]);
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_KEPT, sv_fate(pinned_id));
    TEST_ASSERT_TRUE(unpinned_ran);
    TEST_ASSERT_TRUE_MESSAGE(sv_ran_on[1] != cpu, "not moved off the dead CPU");
#if !CONFIG_WORK_STEALING
    /* With stealing another CPU may have taken it before the death. */
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_MOVED, sv_fate(unpinned_id));
#endif
    TEST_ASSERT_TRUE_MESSAGE(woken_ran, "a wake while the CPU was off was lost");
    TEST_ASSERT_EQUAL_INT(cpu, sv_ran_on[2]);
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_RUNNING, half_fate);
    TEST_ASSERT_EQUAL_INT(-1, other_fate);
    TEST_ASSERT_TRUE_MESSAGE(other_kept, "a task of a live CPU was ended");
    TEST_ASSERT_EQUAL_INT(slots0, slots1);
}

/*
 * The CPU dies with its own run-queue lock held. Every path that needs the
 * lock gives up in bounded time, before and after the supervisor looks, and
 * the CPU is retired.
 */
static void test_death_with_the_queue_locked(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU, online0 = cpus_online;
    cpu_supervisor_forget_faults_for_test(cpu);
    const uint32_t slots0 = sv_slots();

    struct task *early = sv_spawn_sleeper(cpu, 0);
    struct task *late = sv_spawn_sleeper(cpu, 1);
    struct task *burst[4];      /* woken at once: more than there are CPUs */
    for (uint32_t i = 0; i < 4u; i++) {
        burst[i] = sv_spawn_sleeper(cpu, 5u + i);
        TEST_ASSERT_NOT_NULL(burst[i]);
    }
    TEST_ASSERT_TRUE(early != NULL && late != NULL);
    const uint32_t early_gen = early->generation, late_gen = late->generation;
    struct task *dying = sv_spawn_dying_task(cpu, SV_OFF_LOCKED);
    TEST_ASSERT_NOT_NULL(dying);
    const uint32_t dying_gen = dying->generation;
    struct task *pinned = sv_queue_behind(cpu, 2, true);
    struct task *unpinned = sv_queue_behind(cpu, 3, false);
    TEST_ASSERT_TRUE(pinned != NULL && unpinned != NULL);
    const uint32_t pinned_gen = pinned->generation;
    const uint32_t pinned_id = pinned->id;
    int state = sv_turn_off(cpu);

    uint64_t t0 = timer_get_count();
    task_sleep_wake(early);
    const uint32_t wake_ms = sv_ms_since(t0);
    const bool early_over = task_is_over(early, early_gen);

    t0 = timer_get_count();
    int rc = cpu_supervisor_resurrect(cpu);
    const uint32_t settle_ms = sv_ms_since(t0);
    const enum cpu_state after = cpu_state(cpu);
    const uint32_t online1 = cpus_online;

    /* Everybody else, from now on without any wait. */
    t0 = timer_get_count();
    task_sleep_wake(late);
    for (uint32_t i = 0; i < 4u; i++) {
        task_sleep_wake(burst[i]);
    }
    const int again = cpu_supervisor_resurrect(cpu);
    struct task *mover = task_create("sv_mover", sv_where_task, (void *)(uintptr_t)4);
    TEST_ASSERT_NOT_NULL(mover);
    sv_ran_on[4] = SV_NOWHERE;
    task_set_affinity(mover, CPU_AFFINITY_ANY);
    const int refused = scheduler_add_task_to_cpu(mover, cpu);
    (void)scheduler_add_task(mover);
    const int kill = task_kill(pinned, pinned_gen);
    const uint32_t later_ms = sv_ms_since(t0);
    const bool late_over = task_is_over(late, late_gen);
    const bool unpinned_ran = sv_ran(3), mover_ran = sv_ran(4);
    const uint32_t unpinned_on = sv_ran_on[3];
    const bool dying_over = task_is_over(dying, dying_gen);
    const bool pinned_over = task_is_over(pinned, pinned_gen);
    const int pinned_fate = sv_fate(pinned_id);

    const uint32_t slots1 = sv_slots();     /* every one can be freed */

    /* Give the CPU back to the other tests. */
    cpu_supervisor_forget_faults_for_test(cpu);
    const int back = cpu_supervisor_resurrect(cpu);
    const bool spawned = sv_spawn_busy(cpu);
    const uint32_t alive = sv_count_progressing();
    sv_finish_busy(cpu);

    uart_printf("[SV] locked: wake %u ms, supervisor %u ms rc=%d again=%d state=%u, "
                "others %u ms, over: running %u early %u late %u pinned %u (kill %d), "
                "unpinned on %u; back=%d progressing=%u\n", wake_ms, settle_ms, rc,
                again, (uint32_t)after, later_ms, dying_over ? 1u : 0u,
                early_over ? 1u : 0u, late_over ? 1u : 0u, pinned_over ? 1u : 0u,
                kill, unpinned_on, back, alive);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_TRUE_MESSAGE(wake_ms < 2000u, "a wake waited for a lock nobody will release");
    TEST_ASSERT_TRUE(early_over);
    TEST_ASSERT_EQUAL_INT(-5, rc);
    TEST_ASSERT_EQUAL_INT(-5, again);
    TEST_ASSERT_TRUE(settle_ms < 5000u);
    TEST_ASSERT_EQUAL_INT(CPU_RETIRED, after);
    TEST_ASSERT_EQUAL_INT(online0 - 1u, online1);
    TEST_ASSERT_TRUE(later_ms < 500u);
    TEST_ASSERT_TRUE(late_over);
    TEST_ASSERT_TRUE(dying_over);
    TEST_ASSERT_TRUE(pinned_over);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_ALREADY, kill);
    TEST_ASSERT_EQUAL_INT(slots0, slots1);
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_ENDED, pinned_fate);
    TEST_ASSERT_EQUAL_INT(-1, refused);
    TEST_ASSERT_TRUE(unpinned_ran && unpinned_on != cpu);
    TEST_ASSERT_TRUE(mover_ran);
    TEST_ASSERT_EQUAL_INT(0, back);
    TEST_ASSERT_TRUE(spawned);
    TEST_ASSERT_EQUAL_INT(SV_TASKS, alive);
}

/*
 * A CPU that went wrong inside its fault dump recorded only the slot of its
 * task (#1866). It halts and is not off, but if PSCI says OFF it is retired
 * all the same (here it is off), and the slot is reused. The new task there is
 * not the lost one. The run-queue lock is only the short way to a retirement.
 */
static void test_retired_cpu_does_not_name_a_reused_slot(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU;
    cpu_supervisor_forget_faults_for_test(cpu);

    struct task *dying = sv_spawn_dying_task(cpu, SV_OFF_NESTED);
    TEST_ASSERT_NOT_NULL(dying);
    const uint32_t gen = dying->generation;
    const int state = sv_turn_off(cpu);
    const bool lost = !task_is_over(dying, gen) && cpu_par_never_runs_for_test(dying);

    const int rc = cpu_supervisor_resurrect(cpu);
    const bool over = task_is_over(dying, gen);
    const int freed = task_destroy_gen(dying, gen);

    /* Take free slots until the lost task's comes up. */
    static struct task *fill[MAX_TASKS];
    uint32_t n = 0;
    bool reused = false;
    while (n < MAX_TASKS && !reused) {
        fill[n] = task_create("sv_reuse", sv_where_task, NULL);
        if (fill[n] == NULL) {
            break;
        }
        reused = fill[n++] == dying;
    }
    const bool mistaken = reused && cpu_par_never_runs_for_test(dying);
    while (n > 0) {
        scheduler_terminate_task(fill[--n]);
        task_destroy(fill[n]);
    }

    cpu_supervisor_forget_faults_for_test(cpu);
    const int back = cpu_supervisor_resurrect(cpu);

    uart_printf("[SV] nested: psci %d lost=%u rc=%d over=%u freed=%d reused=%u "
                "mistaken=%u back=%d\n", state, lost ? 1u : 0u, rc, over ? 1u : 0u,
                freed, reused ? 1u : 0u, mistaken ? 1u : 0u, back);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_TRUE(lost);
    TEST_ASSERT_EQUAL_INT(-5, rc);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_INT(1, freed);
    TEST_ASSERT_TRUE(reused);
    TEST_ASSERT_FALSE_MESSAGE(mistaken, "a live task counts as the lost one");
    TEST_ASSERT_EQUAL_INT(0, back);
}

/* The supervisor's look at the CPUs, later than task_destroy() waits. */
static void sv_late_supervisor_task(void *arg)
{
    (void)arg;
    sleep_ms(3000);
    /* Not seeded: the CPU's counters have moved since the last look. */
    cpu_supervisor_tick_for_test();
    sv_done[0] = 1;
}

/* A kill of the task right after the fault waits for the supervisor, which
 * needs one look at a CPU that reported its fault. */
static void test_kill_of_a_task_whose_cpu_just_died(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU;
    cpu_supervisor_forget_faults_for_test(cpu);
    const uint32_t slots0 = sv_slots();
    struct task *dying = sv_spawn_dying_task(cpu, SV_FAULT);
    TEST_ASSERT_NOT_NULL(dying);
    const uint32_t gen = dying->generation;
    const int state = sv_turn_off(cpu);

    sv_done[0] = 0;
    cpu_supervisor_set_running_for_test(true);
    struct task *sup = sv_spawn(sv_late_supervisor_task, 0, 1u);
    const int kill = task_kill(dying, gen);
    cpu_supervisor_set_running_for_test(false);
    const bool looked = sup != NULL && sv_wait_set(&sv_done[0]);
    const bool online = cpu_is_online(cpu);
    const uint32_t slots1 = sv_slots();

    uart_printf("[SV] kill after the fault: %d, online=%u, slots %u->%u\n", kill,
                online ? 1u : 0u, slots0, slots1);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_TRUE(looked);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill);
    TEST_ASSERT_TRUE_MESSAGE(online, "one look was not enough");
    TEST_ASSERT_EQUAL_INT(slots0, slots1);
}

/* The CPU dies in an inspection of its own task, whose wait lock is lost. A
 * kill gives up until the supervisor has ended the task. The slot is not used
 * again, because of the lock in it. */
static void test_death_with_the_wait_lock_held(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU;
    cpu_supervisor_forget_faults_for_test(cpu);
    struct task *dying = sv_spawn_dying_task(cpu, SV_OFF_WAIT_LOCKED);
    TEST_ASSERT_NOT_NULL(dying);
    const uint32_t gen = dying->generation, id = dying->id;
    const int state = sv_turn_off(cpu);

    const uint64_t t0 = timer_get_count();
    const int kill = task_kill(dying, gen);
    const uint32_t kill_ms = sv_ms_since(t0);
    const int rc = cpu_supervisor_resurrect(cpu);
    const uint32_t all_ms = sv_ms_since(t0);
    const int fate = sv_fate(id);
    const bool over = task_is_over(dying, gen);
    const int again = task_kill(dying, gen);
    const bool kept = task_destroy_gen(dying, gen) == 0 && dying->id == id;

    /* Nobody else ever releases it. */
#if defined(CONFIG_LOCKDEP)
    dying->wait_lock.lock.ld_owner = 0;
#endif
    __atomic_store_n(&dying->wait_lock.lock.lock, 0u, __ATOMIC_RELEASE);
    dying->slot_fate = TASK_SLOT_NORMAL;
    task_destroy(dying);
    cpu_supervisor_forget_faults_for_test(cpu);
    const int back = cpu_supervisor_resurrect(cpu);

    uart_printf("[SV] wait lock lost: kill=%d in %u ms, rc=%d after %u ms, fate %d, "
                "back=%d\n", kill, kill_ms, rc, all_ms, fate, back);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_EQUAL_INT(TASK_KILL_BUSY, kill);
    TEST_ASSERT_TRUE(kill_ms < 3000u);
    TEST_ASSERT_EQUAL_INT(-5, rc);
    TEST_ASSERT_TRUE(all_ms < 8000u);
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_RUNNING, fate);
    TEST_ASSERT_TRUE_MESSAGE(over, "the task that died with its CPU still counts");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_ALREADY, again);
    TEST_ASSERT_TRUE(kept);
    TEST_ASSERT_EQUAL_INT(0, back);
}

/* The owner of a mutex dies with its CPU. The mutex points to its slot, which
 * nobody may reuse then (#1500). */
static void test_death_of_a_mutex_owner_keeps_its_slot(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU;
    cpu_supervisor_forget_faults_for_test(cpu);
    struct task *dying = sv_spawn_dying_task(cpu, SV_OFF_MUTEX);
    TEST_ASSERT_NOT_NULL(dying);
    const uint32_t gen = dying->generation, id = dying->id;
    const int state = sv_turn_off(cpu);
    const int rc = cpu_supervisor_resurrect(cpu);
    const bool over = task_is_over(dying, gen);
    const int destroyed = task_destroy_gen(dying, gen);
    while (task_reclaim_orphan()) {
    }
    const bool kept = dying->id == id && dying->generation == gen &&
                      sv_lost_mutex.owner == dying;

    /* Clean up what nothing else does. */
    memset(&sv_lost_mutex, 0, sizeof(sv_lost_mutex));
    dying->pi_mutexes_held = 0;
    dying->slot_fate = TASK_SLOT_NORMAL;
    task_destroy(dying);

    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_TRUE(over);
    TEST_ASSERT_EQUAL_INT(0, destroyed);
    TEST_ASSERT_TRUE_MESSAGE(kept, "a locked mutex points to a free slot");
}

/* An EL0 task waits for the restarted CPU and is the first it runs: it needs its
 * own page tables at once. It would be ended by a fault without them. */
static void test_kept_el0_task_runs_on_the_restarted_cpu(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU, each_ms = 1000u;
    cpu_supervisor_forget_faults_for_test(cpu);
    struct task *el0 = task_create_user("sv_el0", user_abi_sleep_loop_main,
                                        (void *)(uintptr_t)each_ms, TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(el0);
    const uint32_t id = el0->id, gen = el0->generation;
    task_set_affinity(el0, cpu);
    (void)scheduler_add_task(el0);
    const bool sleeps = sv_wait_blocked(el0) != NULL;
    const bool dies = sv_spawn_dying_task(cpu, SV_OFF) != NULL;
    const int state = sv_turn_off(cpu);
    bool waits = false;
    for (uint32_t ms = 0; ms < SV_WAIT_MS && !waits; ms++) {
        sleep_ms(1);
        waits = sched_test_find_queued(el0) == (int)cpu;
    }
    const uint32_t switches = el0->switches;
    const int rc = cpu_supervisor_resurrect(cpu);
    const int fate = sv_fate(id);
    /* In its next sleep: it was at EL0 in between. */
    const bool sleeps_again = sv_wait_blocked(el0) != NULL && el0->generation == gen &&
                              el0->switches != switches;
    const int kill = task_kill(el0, gen);

    uart_printf("[SV] EL0: slept=%u queued while off=%u rc=%d fate %d, sleeps "
                "again=%u kill=%d\n", sleeps ? 1u : 0u, waits ? 1u : 0u, rc, fate,
                sleeps_again ? 1u : 0u, kill);
    TEST_ASSERT_TRUE(sleeps && dies && waits);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(SCHED_DEAD_KEPT, fate);
    TEST_ASSERT_TRUE_MESSAGE(sleeps_again, "the EL0 task did not get back to EL0");
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, kill);
}

static pi_mutex_t sv_mutex = PI_MUTEX_INIT;

static void sv_mutex_task(void *arg)
{
    pi_mutex_lock(&sv_mutex);
    sv_ran_on[(uintptr_t)arg] = cpu_id();
    pi_mutex_unlock(&sv_mutex);
}

/* A mutex is not handed to a waiter that can never run: the next one gets it. */
static void test_mutex_passes_over_a_waiter_of_a_retired_cpu(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU;
    cpu_supervisor_forget_faults_for_test(cpu);
    const uint32_t slots0 = sv_slots();
    sv_ran_on[0] = SV_NOWHERE;
    sv_ran_on[1] = SV_NOWHERE;

    pi_mutex_lock(&sv_mutex);
    struct task *first = sv_wait_blocked(sv_spawn(sv_mutex_task, 0, cpu));
    struct task *second = sv_wait_blocked(sv_spawn(sv_mutex_task, 1, 1u));
    const uint32_t gen = first ? first->generation : 0;
    const bool dies = sv_spawn_dying_task(cpu, SV_OFF_LOCKED) != NULL;
    const int state = sv_turn_off(cpu);
    const int rc = cpu_supervisor_resurrect(cpu);
    pi_mutex_unlock(&sv_mutex);

    const bool second_ran = sv_ran(1);
    const bool first_over = first && task_is_over(first, gen);
    const bool is_free = pi_mutex_trylock(&sv_mutex) != 0;
    if (is_free) {
        pi_mutex_unlock(&sv_mutex);
    }
    const uint32_t slots1 = sv_slots();
    cpu_supervisor_forget_faults_for_test(cpu);
    const int back = cpu_supervisor_resurrect(cpu);

    uart_printf("[SV] mutex: rc=%d first over=%u, second ran=%u, free=%u, "
                "slots %u->%u, back=%d\n", rc, first_over ? 1u : 0u,
                second_ran ? 1u : 0u, is_free ? 1u : 0u, slots0, slots1, back);
    TEST_ASSERT_TRUE(first != NULL && second != NULL && dies);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_EQUAL_INT(-5, rc);
    TEST_ASSERT_TRUE(first_over);
    TEST_ASSERT_TRUE_MESSAGE(second_ran, "the mutex stayed with a dead waiter");
    TEST_ASSERT_TRUE(is_free);
    TEST_ASSERT_EQUAL_INT(slots0, slots1);
    TEST_ASSERT_EQUAL_INT(0, back);
}

/* One death of `cpu` with a pinned task queued; the restart's return code. */
static int sv_die_once(uint32_t cpu, uint32_t slot, struct task **pinned)
{
    *pinned = NULL;
    if (sv_spawn_dying_task(cpu, SV_FAULT) == NULL) {
        return 1;
    }
    *pinned = sv_queue_behind(cpu, slot, true);
    if (sv_turn_off(cpu) != PSCI_AFF_OFF) {
        return 2;
    }
    return cpu_supervisor_resurrect(cpu);
}

/* CPU_FAULT_LIMIT deaths within the window, and the CPU stays off. */
static void test_too_many_faults_retire_the_cpu(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    _Static_assert(CPU_FAULT_LIMIT == 3u && CPU_FAULT_WINDOW_S == 3600u,
                   "the owner's decision");
    const uint32_t cpu = SV_CPU;
    struct task *pinned;
    int rc[5];
    cpu_supervisor_forget_faults_for_test(cpu);

    /* Two deaths, and a third when both are too old: restarted. */
    rc[0] = sv_die_once(cpu, 0, &pinned);
    bool ran = sv_ran(0);
    rc[1] = sv_die_once(cpu, 1, &pinned);
    ran = sv_ran(1) && ran;
    cpu_supervisor_age_faults_for_test(cpu, CPU_FAULT_WINDOW_S + 1u);
    rc[2] = sv_die_once(cpu, 2, &pinned);
    ran = sv_ran(2) && ran;
    /* The second within the hour, then the third. */
    rc[3] = sv_die_once(cpu, 3, &pinned);
    ran = sv_ran(3) && ran;
    /* PSCI says OFF for the CPU, which works: not the third. */
    uint64_t attempts = 0;
    int false_off = 0;
    sv_fake_psci(PSCI_AFF_OFF, UINT32_MAX);
    const bool untouched = sv_held_case("false OFF at the limit", 0, &false_off, &attempts);
    /* The same while it starts. */
    sv_fake_psci(PSCI_AFF_OFF, UINT32_MAX);
    smp_set_cpu_state(cpu, CPU_STARTING);
    const int starting_off = cpu_supervisor_resurrect(cpu);
    const enum cpu_state starting = cpu_state(cpu);
    smp_set_cpu_state(cpu, CPU_ONLINE);
    cpu_supervisor_set_affinity_info_for_test(NULL);
    rc[4] = sv_die_once(cpu, 4, &pinned);
    const enum cpu_state after = cpu_state(cpu);
    const int state = psci_affinity_info(cpu_logical_map[cpu]);
    const struct sched_dead_list *dead = cpu_supervisor_last_dead_for_test();
    /* As an owner that waited for it does (bench_kernel.c reap_unfinished). */
    bool ended = pinned != NULL && dead->count == 2u &&
                 sv_fate(pinned->id) == SCHED_DEAD_ENDED;
    if (ended) {
        const uint32_t gen = pinned->generation;
        scheduler_terminate_task(pinned);
        ended = task_is_over(pinned, gen) && task_destroy_gen(pinned, gen) == 1;
    }

    /* The supervisor leaves it alone from now on. */
    struct cpu_supervisor_stats s0, s1;
    cpu_supervisor_get_stats(&s0);
    cpu_supervisor_seed_for_test();
    for (uint32_t n = 0; n < SV_TICKS; n++) {
        cpu_supervisor_tick_for_test();
    }
    cpu_supervisor_get_stats(&s1);
    const enum cpu_state later = cpu_state(cpu);

    cpu_supervisor_forget_faults_for_test(cpu);
    const int back = cpu_supervisor_resurrect(cpu);

    uart_printf("[SV] faults: rc %d %d (an hour) %d %d %d, state %u, psci %d, "
                "pinned ended=%u, back=%d\n", rc[0], rc[1], rc[2], rc[3], rc[4],
                (uint32_t)after, state, ended ? 1u : 0u, back);
    for (uint32_t i = 0; i < 4u; i++) {
        TEST_ASSERT_EQUAL_INT(0, rc[i]);
    }
    TEST_ASSERT_TRUE(ran);
    TEST_ASSERT_EQUAL_INT(-2, false_off);
    TEST_ASSERT_TRUE_MESSAGE(untouched, "a CPU that runs was retired");
    TEST_ASSERT_EQUAL_INT(-2, starting_off);
    TEST_ASSERT_EQUAL_INT(CPU_STARTING, starting);
    TEST_ASSERT_EQUAL_INT(-5, rc[4]);
    TEST_ASSERT_EQUAL_INT(CPU_RETIRED, after);
    TEST_ASSERT_EQUAL_INT(CPU_RETIRED, later);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_TRUE(ended);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_attempts[cpu], s1.resurrect_attempts[cpu]);
    TEST_ASSERT_EQUAL_INT(0, back);
}

static int sv_cpu_on_rc;
static int sv_cpu_on(uint64_t mpidr, uintptr_t entry, uintptr_t context)
{
    (void)mpidr;
    (void)entry;
    (void)context;
    return sv_cpu_on_rc;
}

/* CPU_ON fails, then "succeeds" without a CPU that reports: neither is a
 * success, and the pinned task still waits for the CPU. */
static void test_restart_counts_when_the_cpu_reports(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
    }
    const uint32_t cpu = SV_CPU;
    struct cpu_supervisor_stats s0, s1, s2;
    cpu_supervisor_forget_faults_for_test(cpu);
    TEST_ASSERT_NOT_NULL(sv_spawn_dying_task(cpu, SV_OFF));
    TEST_ASSERT_NOT_NULL(sv_queue_behind(cpu, 0, true));
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, sv_turn_off(cpu));

    cpu_supervisor_get_stats(&s0);
    cpu_supervisor_set_cpu_on_for_test(sv_cpu_on);
    sv_cpu_on_rc = PSCI_INTERNAL_FAILURE;
    const int failed = cpu_supervisor_resurrect(cpu);
    const enum cpu_state state1 = cpu_state(cpu);
    sv_cpu_on_rc = PSCI_SUCCESS;
    const int silent = cpu_supervisor_resurrect(cpu);
    const enum cpu_state state2 = cpu_state(cpu);
    cpu_supervisor_get_stats(&s1);
    cpu_supervisor_set_cpu_on_for_test(NULL);
    const int back = cpu_supervisor_resurrect(cpu);
    const bool ran = sv_ran(0);
    cpu_supervisor_get_stats(&s2);

    uart_printf("[SV] reports: failed=%d state %u, silent=%d state %u, back=%d, "
                "successes %lu->%lu->%lu, pinned on %u\n", failed, (uint32_t)state1,
                silent, (uint32_t)state2, back,
                (unsigned long)s0.resurrect_successes[cpu],
                (unsigned long)s1.resurrect_successes[cpu],
                (unsigned long)s2.resurrect_successes[cpu], sv_ran_on[0]);
    TEST_ASSERT_EQUAL_INT(-4, failed);
    TEST_ASSERT_EQUAL_INT(CPU_OFF, state1);
    TEST_ASSERT_EQUAL_INT(0, silent);
    TEST_ASSERT_EQUAL_INT(CPU_STARTING, state2);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_successes[cpu], s1.resurrect_successes[cpu]);
    TEST_ASSERT_EQUAL_INT(0, back);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_successes[cpu] + 1, s2.resurrect_successes[cpu]);
    TEST_ASSERT_TRUE(ran);
    TEST_ASSERT_EQUAL_INT(cpu, sv_ran_on[0]);
}

/* ---- Parallel loops ---- */

#define SV_ITEMS    64u
struct sv_loop {
    volatile uint32_t *cpus;        /* mask of the CPUs that took part */
    uint32_t victim;                /* the CPU that dies in the loop, or MAX_CPUS */
};
static volatile uint32_t sv_loop_cpus;

/* A CPU that has an item waits for the others, so that all get one. */
static bool sv_loop_fn(const void *arg, uint32_t begin, uint32_t end, uint32_t lane)
{
    const struct sv_loop *l = arg;
    (void)begin;
    (void)end;
    (void)lane;
    const uint32_t cpu = cpu_id();
    if (cpu == l->victim && cpu_state(cpu) == CPU_ONLINE) {
        sv_stop_cpu(SV_FAULT);
    }
    __atomic_fetch_or(l->cpus, 1u << cpu, __ATOMIC_ACQ_REL);
    timer_busy_wait_us(500);
    return true;
}

static uint32_t sv_run_loop(uint32_t victim, uint32_t *lanes)
{
    sv_loop_cpus = 0;
    const struct sv_loop l = { .cpus = &sv_loop_cpus, .victim = victim };
    *lanes = cpu_par_begin(MAX_CPUS);
    (void)cpu_par_for(sv_loop_fn, &l, sizeof(l), SV_ITEMS, 1u);
    cpu_par_end();
    return sv_loop_cpus;
}

/* A CPU that dies in a parallel loop is out of the pool until it is back,
 * and then works in the next loop. */
static void test_restarted_cpu_joins_parallel_loops(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs two secondary CPUs");
    }
    const uint32_t cpu = SV_CPU, bit = 1u << cpu;
    struct cpu_par_stats lost, back;
    uint32_t lanes0, lanes1, lanes2, lanes3;
    cpu_supervisor_forget_faults_for_test(cpu);

    const uint32_t cpus0 = sv_run_loop(MAX_CPUS, &lanes0);
    (void)sv_run_loop(cpu, &lanes1);
    int state = PSCI_AFF_ON;
    for (uint32_t ms = 0; ms < SV_WAIT_MS && state != PSCI_AFF_OFF; ms++) {
        sleep_ms(1);
        state = psci_affinity_info(cpu_logical_map[cpu]);
    }
    cpu_par_get_stats(&lost);
    const uint32_t cpus2 = sv_run_loop(MAX_CPUS, &lanes2);
    const int rc = cpu_supervisor_resurrect(cpu);
    cpu_par_get_stats(&back);
    const uint32_t cpus3 = sv_run_loop(MAX_CPUS, &lanes3);

    uart_printf("[SV] loops: lanes %u, %u, %u, %u; CPUs 0x%x, dead 0x%x, back 0x%x; "
                "lost CPUs 0x%x->0x%x\n", lanes0, lanes1, lanes2, lanes3, cpus0,
                cpus2, cpus3, lost.lost_cpus, back.lost_cpus);
    TEST_ASSERT_TRUE((cpus0 & bit) != 0);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_OFF, state);
    TEST_ASSERT_TRUE((lost.lost_cpus & bit) != 0);
    TEST_ASSERT_EQUAL_INT(lanes0 - 1u, lanes2);
    TEST_ASSERT_EQUAL_INT(0, cpus2 & bit);
    TEST_ASSERT_EQUAL_INT(0, rc);
    TEST_ASSERT_EQUAL_INT(0, back.lost_cpus & bit);
    TEST_ASSERT_EQUAL_INT(lanes0, lanes3);
    TEST_ASSERT_TRUE_MESSAGE((cpus3 & bit) != 0, "the restarted CPU got no work");
}

/* A failed assert can leave a CPU off: later suites need it. */
static void sv_bring_all_back(void)
{
    sv_release = 1;
    cpu_supervisor_set_affinity_info_for_test(NULL);
    cpu_supervisor_set_cpu_on_for_test(NULL);
    for (uint32_t c = 1; c < cpu_count; c++) {
        cpu_supervisor_forget_faults_for_test(c);
        if (!cpu_is_online(c)) {
            (void)cpu_supervisor_resurrect(c);
        }
        cpu_supervisor_forget_faults_for_test(c);
    }
}

#endif /* CPU_SUPERVISOR_TEST_HOOKS */

int test_suite_cpu_supervisor(void)
{
    UNITY_BEGIN();
#if defined(CPU_SUPERVISOR_TEST_HOOKS)
    RUN_TEST(test_supervisor_leaves_busy_cpu_alone);
    RUN_TEST(test_supervisor_asks_psci_before_restart);
    RUN_TEST(test_resurrect_refuses_cpu_that_is_on);
    RUN_TEST(test_resurrect_needs_psci_off);
    RUN_TEST(test_resurrect_rechecks_under_queue_lock);
    RUN_TEST(test_resurrect_already_on_keeps_queue);
    RUN_TEST(test_supervisor_restarts_cpu_that_is_off);
    RUN_TEST(test_cpu_that_is_off_gets_no_tasks);
    RUN_TEST(test_death_settles_the_tasks);
    RUN_TEST(test_death_with_the_queue_locked);
    RUN_TEST(test_retired_cpu_does_not_name_a_reused_slot);
    RUN_TEST(test_kill_of_a_task_whose_cpu_just_died);
    RUN_TEST(test_death_with_the_wait_lock_held);
    RUN_TEST(test_death_of_a_mutex_owner_keeps_its_slot);
    RUN_TEST(test_kept_el0_task_runs_on_the_restarted_cpu);
    RUN_TEST(test_mutex_passes_over_a_waiter_of_a_retired_cpu);
    RUN_TEST(test_too_many_faults_retire_the_cpu);
    RUN_TEST(test_restart_counts_when_the_cpu_reports);
    RUN_TEST(test_restarted_cpu_joins_parallel_loops);
    sv_bring_all_back();
#endif
    RUN_TEST(test_resurrect_rejects_cpu_zero);
    RUN_TEST(test_resurrect_rejects_out_of_range);
    RUN_TEST(test_resurrect_rejects_unconfigured_cpu);
    RUN_TEST(test_get_stats_zero_baseline);
    RUN_TEST(test_get_stats_null_safe);
    return UNITY_END();
}
