/*
 * test_rtlock.c - Kernel tests for the Rust runtime's lock type,
 * sync::RtLock (#1104, runtime/src/sync.rs).
 *
 *   - test_rtlock_netpump_path_irqs_masked: the #1093 path. net_pump runs
 *     the telemetry publishers inside the lwIP core lock with IRQs masked;
 *     they take Rust locks (mm::model_mem stats, the eviction registry by
 *     try_lock, msg_router). The test runs that path once with IRQs on
 *     (the task-side use of each class) and once with IRQs masked, as
 *     net_pump does. On a lockdep kernel the `LOCKDEP: rust` report count
 *     must not move: a lock on this path that a preemptible task can hold
 *     with IRQs on, waited on here with IRQs masked, is reported and fails
 *     the test. On a LOCKDEP=OFF kernel it still checks the masked pass
 *     completes and publishes.
 *
 *   - test_rtlock_high_waiter_lower_holder_same_cpu: the scheduler is strict
 *     priority per CPU. A HIGH task waiting in lock_yielding on a lock a
 *     LOW task holds on the same CPU is picked again after every yield, so
 *     the holder only runs once the waiter sleeps (sync.rs,
 *     SLEEP_AFTER_YIELDS). The holder (LOW) and the waiter (HIGH) are
 *     pinned to and queued on CPU 0, as test_pi_mutex.c's tasks are.
 */

#include "unity.h"
#include "../include/admin_telemetry.h"
#include "../include/tcp_telemetry_server.h"
#include "../include/slm_ffi.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/timer.h"

#include <stdbool.h>
#include <stdint.h>

/* runtime/src/lib.rs */
extern uint32_t rust_rtlock_test_hold(void (*cb)(void *), void *arg);
#ifdef CONFIG_LOCKDEP
extern uint32_t rust_lockdep_report_count(void);
#endif

/* ---------- net_pump path with IRQs masked ---------------------------- */

static void pump_once_published(void)
{
    admin_telemetry_periodic_reset_for_tests();
    admin_telemetry_periodic_pump(0u);                              /* baseline */
    admin_telemetry_periodic_pump(TELEMETRY_PERIODIC_INTERVAL_MS);  /* publish  */
    tcp_telemetry_server_poll();
}

static void test_rtlock_netpump_path_irqs_masked(void)
{
#ifdef CONFIG_LOCKDEP
    uint32_t before = rust_lockdep_report_count();
#endif
    /* The task side: every class on the path taken by a task, IRQs on. */
    pump_once_published();

    /* net_pump's side: the same calls with IRQs masked. */
    uint64_t flags = slm_irq_save();
    pump_once_published();
    slm_irq_restore(flags);

    struct admin_telemetry_periodic_stats st;
    admin_telemetry_get_periodic_stats(&st);
    TEST_ASSERT_EQUAL_UINT64(1u, st.memory_published);
#ifdef CONFIG_LOCKDEP
    TEST_ASSERT_TRUE_MESSAGE(rust_lockdep_report_count() == before,
        "a Rust lock on the net_pump path was reported (LOCKDEP: rust line above)");
#endif
}

/* ---------- HIGH waiter, LOW holder, one CPU --------------------------- */

static volatile int rl_holder_locked;
static volatile int rl_waiter_started;
static volatile int rl_holder_done;
static volatile int rl_waiter_done;
static volatile uint32_t rl_seq;
static volatile uint32_t rl_release_seq;
static volatile uint32_t rl_acquire_seq;
static volatile uint32_t rl_waiter_sleeps;

#define RL_WAIT_MS 3000u

static void rl_holder_cb(void *arg)
{
    (void)arg;
    rl_holder_locked = 1;
    /* Keep the lock until the HIGH waiter is spinning on it. Each yield
     * returns here while nothing of higher priority is ready. */
    while (!rl_waiter_started) {
        yield();
    }
    for (int i = 0; i < 3; i++) {
        yield();
    }
    rl_release_seq = ++rl_seq;
}

static void rl_waiter_cb(void *arg)
{
    (void)arg;
    rl_acquire_seq = ++rl_seq;
}

static void rl_holder_entry(void *arg)
{
    (void)arg;
    (void)rust_rtlock_test_hold(rl_holder_cb, NULL);
    rl_holder_done = 1;
    task_exit();
}

static void rl_waiter_entry(void *arg)
{
    (void)arg;
    rl_waiter_started = 1;
    rl_waiter_sleeps = rust_rtlock_test_hold(rl_waiter_cb, NULL);
    rl_waiter_done = 1;
    task_exit();
}

static struct task *rl_create(const char *name, task_entry_t entry, uint8_t pri)
{
    struct task *t = task_create_with_priority(name, entry, NULL, pri);
    if (t) {
        task_set_affinity(t, 0);
        scheduler_add_task_to_cpu(t, 0);
    }
    return t;
}

/* Sleep-poll (the harness must leave the run queue for the holder to run). */
static bool rl_wait(volatile int *flag)
{
    for (uint32_t ms = 0; ms < RL_WAIT_MS; ms++) {
        if (*flag) {
            return true;
        }
        task_sleep_ms(1);
    }
    return *flag != 0;
}

static void test_rtlock_high_waiter_lower_holder_same_cpu(void)
{
    rl_holder_locked = 0;
    rl_waiter_started = 0;
    rl_holder_done = 0;
    rl_waiter_done = 0;
    rl_seq = 0;
    rl_release_seq = 0;
    rl_acquire_seq = 0;
    rl_waiter_sleeps = 0;

    struct task *holder = rl_create("rtlock-holder", rl_holder_entry, TASK_PRIORITY_LOW);
    TEST_ASSERT_NOT_NULL(holder);
    bool locked = rl_wait(&rl_holder_locked);
    struct task *waiter = NULL;
    if (locked) {
        waiter = rl_create("rtlock-waiter", rl_waiter_entry, TASK_PRIORITY_HIGH);
    }
    bool done = locked && waiter && rl_wait(&rl_waiter_done) && rl_wait(&rl_holder_done);

    if (!rl_holder_done) {
        scheduler_terminate_task(holder);
        task_destroy(holder);
    }
    if (waiter && !rl_waiter_done) {
        scheduler_terminate_task(waiter);
        task_destroy(waiter);
    }

    TEST_ASSERT_TRUE_MESSAGE(locked, "LOW holder never took the lock");
    TEST_ASSERT_NOT_NULL(waiter);
    TEST_ASSERT_TRUE_MESSAGE(done, "HIGH waiter or LOW holder did not finish (livelock)");
    TEST_ASSERT_TRUE(rl_release_seq > 0);
    TEST_ASSERT_TRUE(rl_acquire_seq > rl_release_seq);
    TEST_ASSERT_TRUE_MESSAGE(rl_waiter_sleeps > 0,
        "the waiter got the lock without sleeping: the holder never had to run");
}

/* ---------- lock back-off keeps a pending wake ------------------------- */

/*
 * lock_yielding's 1 ms back-off sleeps through task_backoff_sleep_ms, which
 * must not eat a task_sleep_wake meant for the caller's own wait
 * (TASK_FLAG_WAKEUP_PENDING, #332): the next task_sleep_ms still returns
 * at once.
 */
static void test_rtlock_backoff_sleep_keeps_pending_wake(void)
{
    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);
    task_sleep_wake(self);  /* not on the sleep queue: sets the pending flag */
    TEST_ASSERT_TRUE((self->flags & TASK_FLAG_WAKEUP_PENDING) != 0);

    task_backoff_sleep_ms(1);
    bool kept = (self->flags & TASK_FLAG_WAKEUP_PENDING) != 0;

    uint64_t freq = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    task_sleep_ms(1000);  /* the kept wake ends this at once */
    uint64_t elapsed_ms = freq ? (timer_get_count() - t0) * 1000u / freq : 0;

    TEST_ASSERT_TRUE_MESSAGE(kept, "the back-off sleep consumed the pending wake");
    TEST_ASSERT_TRUE_MESSAGE(elapsed_ms < 500u, "the caller's own wait did not see the wake");
    TEST_ASSERT_TRUE((self->flags & TASK_FLAG_WAKEUP_PENDING) == 0);
}

int test_suite_rtlock(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_rtlock_netpump_path_irqs_masked);
    RUN_TEST(test_rtlock_high_waiter_lower_holder_same_cpu);
    RUN_TEST(test_rtlock_backoff_sleep_keeps_pending_wake);
    return UNITY_END();
}
