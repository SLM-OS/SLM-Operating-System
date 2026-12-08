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
static volatile int rl_waiter_kept_wake;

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
    /* A wake meant for this task's own later wait, pending before it
     * contends: lock_yielding's back-off sleeps must hand it back
     * (task_backoff_sleep_ms), not consume it as task_sleep_ms would. */
    struct task *self = task_current();
    task_sleep_wake(self);
    rl_waiter_sleeps = rust_rtlock_test_hold(rl_waiter_cb, NULL);
    rl_waiter_kept_wake = (self->flags & TASK_FLAG_WAKEUP_PENDING) != 0;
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
    rl_waiter_kept_wake = 0;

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
    TEST_ASSERT_TRUE_MESSAGE(rl_waiter_kept_wake,
        "lock_yielding's back-off sleep consumed the waiter's pending wake");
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

/* ---------- slm_task_runs_masked: a property of the task -------------- */

/*
 * The predicate Rust RtLock uses for "masked by design" (#1104) reads the
 * task's entry_masked byte, not the CPU: a task keeps its masked entry state
 * wherever it runs, idle tasks never qualify, and on this build (QEMU or
 * x86-64: every task unmasked at entry, or x86's own setup) a freshly
 * started task does not qualify.
 */
static volatile int pr_started;
static volatile int pr_runs_masked;
static volatile int pr_entry_masked;

static void pr_entry(void *arg)
{
    (void)arg;
    pr_runs_masked = slm_task_runs_masked() ? 1 : 0;
    pr_entry_masked = task_current()->entry_masked;
    pr_started = 1;
    task_exit();
}

static void test_rtlock_task_runs_masked_predicate(void)
{
    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);
    TEST_ASSERT_FALSE(slm_task_current_is_idle());

    /* A task started here: the trampoline did not leave it masked. */
    pr_started = 0;
    pr_runs_masked = -1;
    pr_entry_masked = -1;
    struct task *t = task_create_with_priority("rtlock-pred", pr_entry, NULL, self->priority);
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, cpu_id());
    scheduler_add_task_to_cpu(t, cpu_id());
    bool started = rl_wait(&pr_started);
    if (!started) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
    TEST_ASSERT_TRUE(started);
    TEST_ASSERT_EQUAL_INT(0, pr_entry_masked);
    TEST_ASSERT_EQUAL_INT(0, pr_runs_masked);

    /* The flag, not the CPU, decides (what a JETSON_HW_TICK=OFF secondary
     * task carries after being stolen by CPU 0, task_entry_unmasks_irq(0)
     * being true there and here). */
    uint8_t saved = self->entry_masked;
    self->entry_masked = 1;
    bool flagged = slm_task_runs_masked();
    self->entry_masked = 0;
    bool unflagged = slm_task_runs_masked();
    self->entry_masked = saved;
    TEST_ASSERT_TRUE_MESSAGE(flagged, "slm_task_runs_masked ignores the task's entry_masked");
    TEST_ASSERT_FALSE(unflagged);

    /* The FFI is task_runs_masked(task_current()). */
    TEST_ASSERT_TRUE(task_runs_masked(self) == slm_task_runs_masked());

    /* An idle task never qualifies, whatever its byte says; idle tasks
     * have ordinary nonzero ids (no running task has id 0). */
    struct task *idle = sched_cpu_rq(cpu_id())->idle_task;
    TEST_ASSERT_NOT_NULL(idle);
    TEST_ASSERT_TRUE(is_idle_task(idle));
    TEST_ASSERT_NOT_EQUAL(0u, idle->id);
    TEST_ASSERT_NOT_EQUAL(0u, self->id);
    uint8_t idle_saved = idle->entry_masked;
    idle->entry_masked = 1;
    bool idle_qualifies = task_runs_masked(idle);
    idle->entry_masked = idle_saved;
    TEST_ASSERT_FALSE_MESSAGE(idle_qualifies, "an idle task counted as masked by design");
}

/* ---------- a wake that ends a back-off sleep early is kept ----------- */

/*
 * A HIGH task on this CPU waits until the test task is on the sleep queue
 * inside task_backoff_sleep_ms(BW_SLEEP_MS), wakes it with task_sleep_wake,
 * then holds the CPU past the sleep's deadline. The test task therefore
 * resumes after its deadline, yet the wake ended its sleep: it must come
 * back as TASK_FLAG_WAKEUP_PENDING (task_sleep_wake records the early
 * removal as TASK_FLAG_SLEEP_WOKEN; nothing is inferred from the clock).
 */
#define BW_SLEEP_MS 200u
#define BW_HOLD_MS  300u

static struct task *volatile bw_target;
static volatile int bw_woke_blocked;
static volatile int bw_done;

static void bw_waker_entry(void *arg)
{
    (void)arg;
    struct task *t = bw_target;
    for (uint32_t i = 0; i < RL_WAIT_MS && t->state != TASK_BLOCKED; i++) {
        task_sleep_ms(1);
    }
    bw_woke_blocked = (t->state == TASK_BLOCKED);
    task_sleep_wake(t);
    /* Keep the CPU past the sleeper's deadline. */
    uint64_t freq = timer_get_frequency();
    uint64_t end = timer_get_count() + (freq / 1000u) * BW_HOLD_MS;
    while (timer_get_count() < end) {
    }
    bw_done = 1;
    task_exit();
}

static void test_rtlock_backoff_sleep_keeps_early_wake(void)
{
    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);
    bw_target = self;
    bw_woke_blocked = 0;
    bw_done = 0;

    uint8_t pri = self->priority < TASK_PRIORITY_CRITICAL
                      ? (uint8_t)(self->priority + 1u) : TASK_PRIORITY_CRITICAL;
    struct task *w = task_create_with_priority("rtlock-waker", bw_waker_entry, NULL, pri);
    TEST_ASSERT_NOT_NULL(w);
    task_set_affinity(w, cpu_id());
    scheduler_add_task_to_cpu(w, cpu_id());

    task_backoff_sleep_ms(BW_SLEEP_MS);
    bool kept = (self->flags & TASK_FLAG_WAKEUP_PENDING) != 0;
    bool woken = (self->flags & TASK_FLAG_SLEEP_WOKEN) != 0;

    bool finished = rl_wait(&bw_done);  /* consumes the kept wake on its first sleep */
    if (!finished) {
        scheduler_terminate_task(w);
        task_destroy(w);
    }
    self->flags &= (uint8_t)~TASK_FLAG_WAKEUP_PENDING;

    TEST_ASSERT_TRUE_MESSAGE(finished, "waker task did not finish");
    TEST_ASSERT_TRUE_MESSAGE(bw_woke_blocked,
        "the waker never saw the test task blocked in the back-off sleep");
    TEST_ASSERT_TRUE_MESSAGE(kept, "a wake that ended the back-off sleep early was dropped");
    TEST_ASSERT_FALSE_MESSAGE(woken, "TASK_FLAG_SLEEP_WOKEN left set");
}

/* ---------- a reused task slot starts with no flags --------------------- */

/*
 * A task that exits with a wake pending (the lock_yielding waiter above
 * does) must not hand TASK_FLAG_WAKEUP_PENDING to the next task created in
 * its slot: that task's first task_sleep_ms would return at once. Seen as
 * test_task_sleep_ms_multiple_sleepers_wake_in_order failing (the 80 ms
 * sleeper finished first) before task creation and task_destroy cleared
 * `flags` (#1104).
 *
 * Deterministic: the slot is one this test owns. `s` is created and never
 * made runnable, so no reaper or other CPU touches it; task_sleep_wake(s)
 * sets its pending flag (it is not asleep), and the test destroys it
 * itself. task_destroy must clear the flags (first check). The bits are
 * then put back on the free slot, which is what a destroy that did not
 * clear them would leave, and the slot is claimed again: slot allocation
 * is first-free, so tasks are created, and held, until one lands in `s`'s
 * slot (bounded by MAX_TASKS). task_create must clear the flags (second
 * check). Every task the test made is terminated, never having run, and
 * destroyed.
 */
static void sr_entry(void *arg)
{
    (void)arg;
    task_exit();  /* never runs: no task here is made runnable */
}

static void sr_reclaim(struct task *t)
{
    scheduler_terminate_task(t);  /* never queued: just marks TERMINATED */
    task_destroy(t);
}

static void test_rtlock_reused_slot_has_no_stale_flags(void)
{
    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);

    struct task *s = task_create_with_priority("rtlock-slot", sr_entry, NULL, self->priority);
    TEST_ASSERT_NOT_NULL(s);
    task_sleep_wake(s);  /* not on the sleep queue: sets the pending flag */
    bool seeded = (s->flags & TASK_FLAG_WAKEUP_PENDING) != 0;
    sr_reclaim(s);
    bool freed = (s->id == 0);
    uint8_t after_destroy = s->flags;

    /* What an uncleared destroy would leave on the free slot. */
    s->flags = (uint8_t)(TASK_FLAG_WAKEUP_PENDING | TASK_FLAG_SLEEP_WOKEN);

    static struct task *held[MAX_TASKS];
    uint32_t nheld = 0;
    struct task *b = NULL;
    while (freed && nheld < MAX_TASKS) {
        struct task *t = task_create_with_priority("rtlock-fresh", sr_entry, NULL,
                                                   self->priority);
        if (!t) {
            break;
        }
        if (t == s) {
            b = t;
            break;
        }
        held[nheld++] = t;  /* a lower free slot: keep it so the next create moves on */
    }
    uint8_t flags = b ? b->flags : 0xFFu;
    if (b) {
        sr_reclaim(b);
    } else if (freed && s->id == 0) {
        s->flags = 0;  /* not claimed: leave the free slot clean */
    }
    for (uint32_t i = 0; i < nheld; i++) {
        sr_reclaim(held[i]);
    }

    TEST_ASSERT_TRUE_MESSAGE(seeded, "task_sleep_wake did not set the pending flag");
    TEST_ASSERT_TRUE_MESSAGE(freed, "task_destroy did not free the never-run task");
    TEST_ASSERT_TRUE_MESSAGE(after_destroy == 0, "task_destroy left the slot's flags set");
    TEST_ASSERT_NOT_NULL_MESSAGE(b, "the freed slot was never handed out again");
    TEST_ASSERT_TRUE_MESSAGE(flags == 0, "a new task inherited its slot's flags");
}

int test_suite_rtlock(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_rtlock_netpump_path_irqs_masked);
    RUN_TEST(test_rtlock_high_waiter_lower_holder_same_cpu);
    RUN_TEST(test_rtlock_backoff_sleep_keeps_pending_wake);
    RUN_TEST(test_rtlock_backoff_sleep_keeps_early_wake);
    RUN_TEST(test_rtlock_task_runs_masked_predicate);
    RUN_TEST(test_rtlock_reused_slot_has_no_stale_flags);
    return UNITY_END();
}
