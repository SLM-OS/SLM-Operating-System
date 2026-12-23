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
 *   - a CPU that turned itself off with psci_cpu_off() is found and comes
 *     back. The fault that leads there on a Pi 5 is not made here.
 */

#include "unity.h"
#include "../include/cpu_supervisor.h"
#include "../include/smp.h"
#include "../include/sched.h"
#include "../include/spinlock.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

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
        .online = cpu_data[cpu].online ? 1u : 0u,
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

    sv_fake_psci(PSCI_AFF_OFF, UINT32_MAX);
    TEST_ASSERT_TRUE(sv_held_case("false OFF", 0, &rc, &attempts));
    TEST_ASSERT_EQUAL_INT(-2, rc);
    TEST_ASSERT_EQUAL_INT(1, attempts);
}

/* Takes its CPU down once sv_release is set, and what is queued with it. */
static void sv_off_task(void *arg)
{
    (void)arg;
    (void)irq_save();
    sv_holding = 1;
    while (!sv_release) {
        timer_busy_wait_us(10);
    }
    sv_holding = 0;
    psci_cpu_off();
}

static struct task *sv_spawn_off_task(uint32_t cpu)
{
    sv_holding = 0;
    sv_release = 0;
    struct task *t = sv_spawn(sv_off_task, 0, cpu);
    return t && sv_wait_set(&sv_holding) ? t : NULL;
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

/* Free the slot of a task that went down with its CPU. */
static void sv_bury(struct task *t)
{
    t->flags = 0;
    t->on_cpu = 0;
    __atomic_store_n(&t->state, TASK_TERMINATED, __ATOMIC_RELEASE);
    task_destroy(t);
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

    int state0 = psci_affinity_info(mpidr);
    struct task *off = sv_spawn_off_task(cpu);
    TEST_ASSERT_NOT_NULL(off);
    /* Tasks waiting on the CPU when it dies: lost, as before #1686. */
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
    uint32_t left = 0;
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        left += sched_test_find_queued(sv_task[i]) >= 0 ? 1u : 0u;
    }

    /* Put them on the restarted CPU: it must run them. */
    sleep_ms(50);
    for (uint32_t i = 0; i < SV_TASKS; i++) {
        if (sv_task[i] && sched_test_find_queued(sv_task[i]) < 0 &&
            sv_task[i]->state == TASK_READY) {
            scheduler_add_task_to_cpu(sv_task[i], cpu);
        }
    }
    uint32_t alive = sv_count_progressing();
    sv_finish_busy(cpu);
    sv_bury(off);
    if (sched_cpu_rq(cpu)->idle_task != old_idle) {
        sv_bury(old_idle);
    }

    uart_printf("[SV] off: psci %d->%d->%d after %u ticks, still queued=%u, "
                "progressing=%u of %u, online=%u cpus_online %u->%u\n",
                state0, state1, state2, ticks, left, alive, SV_TASKS,
                cpu_data[cpu].online ? 1u : 0u, online0, cpus_online);
    TEST_ASSERT_TRUE_MESSAGE(spawned, "task_create failed");
    TEST_ASSERT_EQUAL_INT(SUPERVISOR_TEST_THRESHOLD, ticks);
    TEST_ASSERT_EQUAL_INT(PSCI_AFF_ON, state2);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_attempts[cpu] + 1, s1.resurrect_attempts[cpu]);
    TEST_ASSERT_EQUAL_INT(s0.resurrect_successes[cpu] + 1, s1.resurrect_successes[cpu]);
    TEST_ASSERT_EQUAL_INT(0, left);
    TEST_ASSERT_EQUAL_INT(SV_TASKS, alive);
    TEST_ASSERT_TRUE(cpu_data[cpu].online);
    TEST_ASSERT_EQUAL_INT(online0, cpus_online);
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
    struct task *old_idle = sched_cpu_rq(cpu)->idle_task;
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
    sv_bury(off);
    if (sched_cpu_rq(cpu)->idle_task != old_idle) {
        sv_bury(old_idle);
    }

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
#endif
    RUN_TEST(test_resurrect_rejects_cpu_zero);
    RUN_TEST(test_resurrect_rejects_out_of_range);
    RUN_TEST(test_resurrect_rejects_unconfigured_cpu);
    RUN_TEST(test_get_stats_zero_baseline);
    RUN_TEST(test_get_stats_null_safe);
    return UNITY_END();
}
