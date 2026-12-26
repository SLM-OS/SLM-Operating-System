/*
 * Scheduler Tests
 *
 * Tests for priority-based scheduling and deadline boost functionality.
 */

#include "unity.h"
#include "task.h"
#include "sched.h"
#include "sched_policy.h"
#include "slm_ffi.h"
#include "spinlock.h"
#include "smp.h"
#include "timer.h"
#include "platform.h"
#include "uart.h"
#include "string.h"
#include "slot_trace.h"
#include "sched_diag.h"
#include "test_wait.h"
#include "race_inject.h"
#include "sched_test_release.h"
#include "switch_check.h"
#include "arch.h"
#include <stdint.h>
#include <stdbool.h>

/* AI scheduler types (always available — header-only) */
#include "ai_types.h"

#ifdef CONFIG_AI_SCHEDULER
#include "ai_inference.h"
#include "ai_state.h"
#include "runtime_model.h"
extern void sched_rebalance_tick(uint32_t cpu);
#endif
#include <limits.h>

/* Test state for tracking task execution order */
static DEFINE_SPINLOCK(test_lock);
static volatile int execution_order[8];
static volatile int execution_index = 0;

/* Simple delay loop */
static void test_delay(volatile uint32_t count)
{
    while (count--) {
        __asm__ volatile("nop");
    }
}

/* Wall-clock wait for every task in ts[0..n) to reach TASK_TERMINATED
 * (#1202, #1205: a wait bounded by a yield count expires sooner when a
 * context switch gets faster). Returns elapsed us, or -1 on a timeout. */
struct sched_wait_tasks {
    struct task *const *ts;
    int n;
    uint32_t delay;     /* test_delay() count before each check, as the old
                         * loops did between yields; 0 for none */
};

static bool sched_all_terminated(void *ctx)
{
    const struct sched_wait_tasks *w = ctx;
    if (w->delay) {
        test_delay(w->delay);
    }
    for (int i = 0; i < w->n; i++) {
        if (__atomic_load_n(&w->ts[i]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
            return false;
        }
    }
    return true;
}

static long long sched_wait_all_terminated(const char *what,
                                           struct task *const *ts, int n,
                                           uint32_t delay, uint64_t timeout_us)
{
    struct sched_wait_tasks w = { ts, n, delay };
    return test_wait_until(what, sched_all_terminated, &w, timeout_us);
}

/*
 * No-op entry function for unit tests.
 * Tasks with this entry will just exit immediately if scheduled.
 * This prevents crashes when testing tasks that get added to the scheduler.
 */
static void nop_entry(void *arg)
{
    (void)arg;
    task_exit();
}

/* sched_test_release(): see sched_test_release.h (#1396). race_inject
 * point owned by S0 (#1365 range 100-199). */
#define RI_S0_ADD_REMOVE  101u   /* test_release_of_picked_task, add -> remove */

/*
 * #1233 reproductions (scheduler-correctness gauntlet, epic #1365). Each
 * test that checks where the scheduler placed an unpinned task has a
 * TEST_RACE_WINDOW() right after the placement. With RACE_INJECT=ON the
 * window spins 20 ms on the caller's CPU (IRQs as the caller has them),
 * which gives an idle CPU time to steal the task: the old tests, which
 * read assigned_cpu with the other CPUs free to steal, then fail in most
 * iterations (WORK_STEALING=ON). The tests below take their reading inside
 * a CPU fence (test_wait.h), so the window cannot change it. Without
 * RACE_INJECT the window is empty. Point ids: S6 range 700-799.
 */
#define RI_S6_BENCH_LOOP          700u   /* bench_switch_task, check -> lock */
#define RI_S6_PINNED_CPU0         701u
#define RI_S6_POLICY_ASSIGN       702u
#define RI_S6_INERT_LIGHT         703u
#define RI_S6_REDIRECT            704u
#define RI_S6_CFG_DISABLE         705u
#define RI_S6_CFG_AGGRESSIVE      706u
#define RI_S6_REBALANCE           707u
#define RI_S6_MIGRATE_STOLEN      708u
#define RI_S6_ANY_AVOIDS_ISO      709u   /* round 2: same-shape tests */
#define RI_S6_ROUND_ROBIN         710u
#define RI_S6_ISO_DISPATCH        711u
#define RI_S6_POLICY_BYPASS       712u
#define RI_S6_S5_ISOLATION        713u
#define RI_S6_HEUR_DISTRIBUTE     714u
#define RI_S6_AI_MLP_SWITCH       715u
#define RI_S6_DEADLINE_BOOST      716u   /* round 2b: never-run reclaims */
#define RI_S6_QUEUE_BENCH         717u
#define RI_S6_THRESHOLDS          718u
#define RI_S6_PINNED_ISOLATED     719u   /* round 3: pinned to CPU 1 */
#define RI_S6_MULTI_ISOLATED      720u   /* round 4; fenced in round 5 */
#define RI_S6_FFI_CREATE_GET      721u   /* round 4: #1513 create -> get */
#define RI_S6_MIXED_PRIO          722u   /* #1515: CRITICAL, switch-in -> record */

#if defined(CONFIG_RACE_INJECT)
#define TEST_RACE_WINDOW_US 20000u
static void test_race_window(uint32_t id)
{
    race_inject_arm(id, TEST_RACE_WINDOW_US, 1u, RACE_INJECT_ANY_CPU);
    RACE_INJECT_POINT(id);
}
#define TEST_RACE_WINDOW(id) test_race_window(id)
/* Armed by test_benchmark_context_switch for its whole run. */
#define TEST_RACE_WINDOW_LOOP() RACE_INJECT_POINT(RI_S6_BENCH_LOOP)
#else
#define TEST_RACE_WINDOW(id) do { } while (0)
#define TEST_RACE_WINDOW_LOOP() do { } while (0)
#endif

/* Reclaim a task that was created (and maybe queued and dequeued) but never
 * ran: its slot and its STACK_SIZE stack. The fenced tests below use this
 * instead of the older `t->id = 0`, which frees the slot but leaks the
 * 256 KB stack, so that they can be repeated (TEST_REPEAT=200 and more)
 * without running the PMM dry.
 *
 * unrun_note(t) right after task_create records the slot's id and
 * generation. reap_unrun(t, queued_on) first checks the premise of the
 * reclaim (#1233) and returns false if it does not hold:
 *  - the slot still holds the task the test created: same id and same
 *    generation as noted (a reaper that destroyed it bumps the generation
 *    and clears the id; a task_create that reused the slot gives a new id),
 *  - the task never ran: switches == 0, on_cpu == 0, state still
 *    TASK_READY (so not run to its exit),
 *  - it was not moved: assigned_cpu is still `queued_on`, the CPU read
 *    right after the test queued it (UNRUN_ANY_CPU when it was never
 *    queued or is meant to move).
 * A task another CPU stole and ran before the remove fails the first or the
 * second part; one a thief held off every queue when the remove ran (so the
 * remove missed it) and then queued on its own CPU fails the third.
 *
 * On a failed premise the values are printed as "[reap_unrun]" and the slot
 * is NOT touched: the task is not the test's to reclaim any more (it may
 * be queued or running elsewhere, already destroyed by the run-queue
 * reaper, or a new task in a reused slot), and a never-run reclaim of it
 * would be the #1213 class this check is there to catch. The scheduler
 * finishes and reaps a task that ran or was moved; a leak is possible only
 * on a failing test. On a held premise the reclaim is
 * task_destroy_gen() with the noted generation, so it frees only the
 * test's own task. Each test asserts the result after its fence, so with
 * the fence removed these tests fail without a double destroy. */
#define UNRUN_ANY_CPU UINT32_MAX
#define UNRUN_MSG "task ran or moved before its never-run reclaim (see [reap_unrun])"
static struct {
    uint32_t id;
    uint32_t gen;
} unrun_ref[MAX_TASKS];

static uint32_t unrun_slot(const struct task *t)
{
    return (uint32_t)(t - task_slot(0));
}

static void unrun_note(struct task *t)
{
    if (t == NULL) {
        return;
    }
    uint32_t i = unrun_slot(t);
    if (i < MAX_TASKS) {
        unrun_ref[i].id = t->id;
        unrun_ref[i].gen = __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE);
    }
}

static bool reap_unrun(struct task *t, uint32_t queued_on)
{
    uint32_t i = unrun_slot(t);
    uint32_t id0 = 0;
    uint32_t gen0 = 0;
    if (i < MAX_TASKS) {
        id0 = unrun_ref[i].id;
        gen0 = unrun_ref[i].gen;
        unrun_ref[i].id = 0;            /* one reclaim per note */
    }
    uint32_t id = t->id;
    uint32_t gen = __atomic_load_n(&t->generation, __ATOMIC_ACQUIRE);
    uint64_t sw = t->switches;
    uint32_t on = __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE);
    task_state_t st = t->state;
    uint32_t cpu = t->assigned_cpu;
    bool same = id0 != 0 && id == id0 && gen == gen0;
    bool ok = same && sw == 0 && on == 0 && st == TASK_READY &&
              (queued_on == UNRUN_ANY_CPU || cpu == queued_on);
    if (!ok) {
        uart_printf("[reap_unrun] id=%u (noted %u) gen=%u (noted %u) "
                    "switches=%llu on_cpu=%u state=%d assigned_cpu=%u "
                    "queued_on=%d; slot not touched\n",
                    (unsigned)id, (unsigned)id0, (unsigned)gen,
                    (unsigned)gen0, (unsigned long long)sw, (unsigned)on,
                    (int)st, (unsigned)cpu,
                    queued_on == UNRUN_ANY_CPU ? -1 : (int)queued_on);
        return false;
    }
    t->state = TASK_TERMINATED;
    return task_destroy_gen(t, gen0) == 1;
}

/* Bound on test_cpu_fence_begin(): the other CPUs are idle in these tests,
 * so a pinned spinner normally runs within microseconds; 5 s leaves room
 * for a loaded QEMU host. */
#define SCHED_FENCE_TIMEOUT_US TEST_WAIT_S(5)

/* ============================================================================
 * Regression Tests: DAIF Context Switch Preservation
 * ============================================================================ */

#if !defined(PLATFORM_X86_64)
/*
 * Regression test: DAIF register is saved and restored across context switches.
 * Previously, DAIF was not part of cpu_context, meaning a task's interrupt
 * mask state could leak to/from other tasks.
 */
static void test_daif_saved_in_context(void)
{
    struct task *t = task_create_with_priority("daif_test", nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);

    /* Set a known DAIF value in the task's context (all exceptions masked) */
    t->context.daif = 0x3C0;  /* D=1, A=1, I=1, F=1 */

    /* Verify it's preserved in the struct */
    TEST_ASSERT_EQUAL_HEX64(0x3C0, t->context.daif);

    /* Set a different value (only IRQ masked) */
    t->context.daif = 0x080;  /* I=1 only */
    TEST_ASSERT_EQUAL_HEX64(0x080, t->context.daif);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Test: New task's DAIF starts with IRQ masked (0x080).
 * This prevents timer interrupts from firing during the fragile first
 * context switch into the task. IRQs are unmasked when the task calls
 * spin_unlock_irqrestore or explicitly clears the I bit.
 */
static void test_new_task_daif_irq_masked(void)
{
    struct task *t = task_create_with_priority("daif_init", nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);

    /* New tasks should have IRQ masked to survive first context switch */
    TEST_ASSERT_EQUAL_HEX64(0x080, t->context.daif);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Regression test: No task is ever created with DAIF=0.
 * DAIF=0 means all exceptions unmasked, which caused the original bug where
 * timer interrupts fired during the first context switch into a new task,
 * corrupting the context switch. Tasks at all priority levels must have
 * DAIF=0x080 (IRQ masked) on creation.
 */
static void test_daif_not_zero_on_create(void)
{
    struct task *low = task_create_with_priority("daif_low", nop_entry, NULL,
                                                  TASK_PRIORITY_LOW);
    struct task *normal = task_create_with_priority("daif_norm", nop_entry, NULL,
                                                     TASK_PRIORITY_NORMAL);
    struct task *high = task_create_with_priority("daif_high", nop_entry, NULL,
                                                   TASK_PRIORITY_HIGH);
    struct task *critical = task_create_with_priority("daif_crit", nop_entry, NULL,
                                                       TASK_PRIORITY_CRITICAL);

    TEST_ASSERT_NOT_NULL(low);
    TEST_ASSERT_NOT_NULL(normal);
    TEST_ASSERT_NOT_NULL(high);
    TEST_ASSERT_NOT_NULL(critical);

    /* No task should ever have DAIF=0 (all exceptions unmasked) */
    TEST_ASSERT_TRUE(low->context.daif != 0);
    TEST_ASSERT_TRUE(normal->context.daif != 0);
    TEST_ASSERT_TRUE(high->context.daif != 0);
    TEST_ASSERT_TRUE(critical->context.daif != 0);

    /* All should specifically be 0x080 (IRQ masked) */
    TEST_ASSERT_EQUAL_HEX64(0x080, low->context.daif);
    TEST_ASSERT_EQUAL_HEX64(0x080, normal->context.daif);
    TEST_ASSERT_EQUAL_HEX64(0x080, high->context.daif);
    TEST_ASSERT_EQUAL_HEX64(0x080, critical->context.daif);

    low->state = TASK_TERMINATED;
    task_destroy(low);
    normal->state = TASK_TERMINATED;
    task_destroy(normal);
    high->state = TASK_TERMINATED;
    task_destroy(high);
    critical->state = TASK_TERMINATED;
    task_destroy(critical);
}

/*
 * Regression test: Multiple tasks all have IRQ masked in initial context.
 * This catches regressions where someone might memset the context to zero
 * without re-applying the DAIF=0x080 initialization afterward.
 */
static void test_task_create_multiple_all_irq_masked(void)
{
    #define MULTI_DAIF_COUNT 6
    struct task *tasks[MULTI_DAIF_COUNT];

    /* Create tasks in a batch */
    for (int i = 0; i < MULTI_DAIF_COUNT; i++) {
        tasks[i] = task_create_with_priority("daif_multi", nop_entry, NULL,
                                              TASK_PRIORITY_NORMAL);
        TEST_ASSERT_NOT_NULL(tasks[i]);
    }

    /* Verify every single task has IRQ masked */
    for (int i = 0; i < MULTI_DAIF_COUNT; i++) {
        TEST_ASSERT_EQUAL_HEX64(0x080, tasks[i]->context.daif);
    }

    /* Clean up */
    for (int i = 0; i < MULTI_DAIF_COUNT; i++) {
        tasks[i]->state = TASK_TERMINATED;
        task_destroy(tasks[i]);
    }
    #undef MULTI_DAIF_COUNT
}

/*
 * Regression test: Idle task (ID 1) also has IRQs masked in its saved context.
 * The idle task is created by scheduler_init(), not task_create_with_priority(),
 * so it follows a different code path. This verifies that path also sets
 * DAIF correctly to prevent timer ISR corruption during context switch.
 *
 * Only the I bit is checked. This is CPU 0's live idle task, and the value is
 * from its last switch-out: 0x080 from its own yield(), 0x3c0 when a tick
 * preempted it (exception entry masks D, A, I and F). An exact 0x080 held only
 * while the shell polled the console without sleeping and CPU 0 never idled.
 */
static void test_idle_task_daif(void)
{
    struct task *idle = task_get(1);
    TEST_ASSERT_NOT_NULL(idle);

    TEST_ASSERT_EQUAL_HEX64(0x080, idle->context.daif & 0x080);
}
#endif /* !PLATFORM_X86_64 */

/* ============================================================================
 * Unit Tests: task_slot() accessor (#321)
 * ============================================================================ */

/*
 * task_slot(idx) returns the i-th entry of the task table directly,
 * independent of the monotonic task-ID counter. Use case: iterating
 * all live tasks from diagnostic code (`tasks`, `top`, slm.tasks(),
 * /proc-like VFS listings) without missing tasks whose IDs have
 * grown past MAX_TASKS.
 */

/* Bounds: task_slot returns NULL for out-of-range indices. */
static void test_task_slot_out_of_range_returns_null(void)
{
    TEST_ASSERT_NULL(task_slot(MAX_TASKS));
    TEST_ASSERT_NULL(task_slot(MAX_TASKS + 1));
    TEST_ASSERT_NULL(task_slot(UINT32_MAX));
}

/* In-range: task_slot returns a non-NULL slot pointer for every valid
 * index, whether or not the slot currently holds a live task. The
 * empty-slot marker is t->id == 0 (per task_destroy). */
static void test_task_slot_in_range_returns_slot(void)
{
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        TEST_ASSERT_NOT_NULL_MESSAGE(task_slot(i),
            "task_slot returned NULL for an in-range index");
    }
}

/* Creating a task populates some slot; iterating via task_slot must
 * find it by its name (not by id, which we do not control). */
static void test_task_slot_finds_created_task(void)
{
    struct task *t = task_create_with_priority("slot_test",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);
    uint32_t created_id = t->id;
    TEST_ASSERT_NOT_EQUAL(0, created_id);

    bool found = false;
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *s = task_slot(i);
        if (s && s->id == created_id) {
            found = true;
            break;
        }
    }
    TEST_ASSERT_MESSAGE(found,
        "task_slot iteration did not find the just-created task");

    /* Clean up */
    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * After task_destroy, the slot that held the task is marked free via
 * t->id == 0 (see task.c:586-587). Iterating via task_slot must skip
 * that slot based on id==0, NOT state, because state stays
 * TASK_TERMINATED on freed slots (state is not reset by task_destroy).
 */
static void test_task_slot_skips_freed_by_id(void)
{
    struct task *t = task_create_with_priority("slot_free_test",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);

    /* Capture the pointer to the exact slot this task occupies so we
     * can find it again after destroy. */
    struct task *slot_ptr = t;
    uint32_t created_id = t->id;

    t->state = TASK_TERMINATED;
    task_destroy(t);

    /* Same slot pointer is still valid; id has been zeroed. */
    TEST_ASSERT_EQUAL_UINT32(0, slot_ptr->id);

    /* A fresh iteration via task_slot must not re-discover the now-free
     * slot under its old id — id == 0 is the documented free marker. */
    (void)created_id;
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *s = task_slot(i);
        if (s == slot_ptr) {
            TEST_ASSERT_MESSAGE(s->id == 0,
                "Freed slot kept non-zero id after task_destroy");
        }
    }
}

/* ============================================================================
 * Unit Tests: is_idle_task() predicate (#200/#622)
 * ============================================================================ */

/*
 * is_idle_task() is the O(1) flag-bit guard used by scheduler_terminate_task,
 * task_destroy, and cmd_kill to refuse operations on per-CPU idle tasks
 * (Linux PF_IDLE pattern). Cover the three contracts a future refactor
 * might break:
 *   1. NULL-safe — must not deref.
 *   2. Returns false for any non-idle task created via task_create.
 *   3. Returns true for the per-CPU idle task created by scheduler_init.
 */

static void test_is_idle_task_null_returns_false(void)
{
    TEST_ASSERT_FALSE(is_idle_task(NULL));
}

static void test_is_idle_task_regular_task_returns_false(void)
{
    struct task *t = task_create_with_priority("not_idle", nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_FALSE(is_idle_task(t));

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

static void test_is_idle_task_cpu0_idle_returns_true(void)
{
    struct cpu_runqueue *rq = sched_cpu_rq(0);
    TEST_ASSERT_NOT_NULL(rq);
    TEST_ASSERT_NOT_NULL(rq->idle_task);
    TEST_ASSERT_MESSAGE(is_idle_task(rq->idle_task),
        "CPU 0 idle missing TASK_FLAG_IDLE — scheduler_init must set it");
}

/* ============================================================================
 * Unit Tests: Stack canary diagnostic (#601)
 *
 * Cover the public canary API documented in task.h. Tests pre-empt
 * a future regression where the canary pattern, byte count, or
 * stack_base placement drifts and the panic-time inventory silently
 * stops detecting overflow.
 * ============================================================================ */

/*
 * task_create plants the canary at stack_base, so a freshly created
 * task always reports intact (broken == 0).
 */
static void test_canary_intact_on_task_create(void)
{
    struct task *t = task_create_with_priority("canary_intact",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_NOT_NULL(t->stack_base);

    TEST_ASSERT_EQUAL_INT(0, task_canary_check(t));

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Overwriting the canary region must be detected. Restoring it must
 * make the check pass again — proves the check reads from where the
 * init writes (no drifting offset).
 */
static void test_canary_detects_overwrite(void)
{
    struct task *t = task_create_with_priority("canary_overwrite",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_NOT_NULL(t->stack_base);

    /* Save the original canary bytes so we can restore after. */
    uint8_t saved[TASK_STACK_CANARY_BYTES];
    for (uint32_t i = 0; i < TASK_STACK_CANARY_BYTES; i++) {
        saved[i] = ((uint8_t *)t->stack_base)[i];
    }

    /* Overwrite the entire 64-byte canary region with zeros — would
     * be the smashed-canary state under a stack overflow. */
    for (uint32_t i = 0; i < TASK_STACK_CANARY_BYTES; i++) {
        ((uint8_t *)t->stack_base)[i] = 0;
    }
    TEST_ASSERT_EQUAL_INT(1, task_canary_check(t));

    /* Restore exact bytes — check should now pass. */
    for (uint32_t i = 0; i < TASK_STACK_CANARY_BYTES; i++) {
        ((uint8_t *)t->stack_base)[i] = saved[i];
    }
    TEST_ASSERT_EQUAL_INT(0, task_canary_check(t));

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * A single-byte change anywhere in the 64-byte region must trip the
 * check — not just zeroing the whole region. Loop over all 64 byte
 * positions and confirm each is covered.
 */
static void test_canary_detects_single_byte_overwrite(void)
{
    struct task *t = task_create_with_priority("canary_byte",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);

    uint8_t *cs = (uint8_t *)t->stack_base;
    for (uint32_t i = 0; i < TASK_STACK_CANARY_BYTES; i++) {
        uint8_t orig = cs[i];
        cs[i] ^= 0xFF;  /* flip all bits in this byte */
        /* Failure message would carry the offset, but Unity-light
         * doesn't have TEST_ASSERT_EQUAL_INT_MESSAGE; the fail line
         * + offset comment in the source narrows it well enough. */
        TEST_ASSERT_EQUAL_INT(1, task_canary_check(t));
        cs[i] = orig;
    }
    TEST_ASSERT_EQUAL_INT(0, task_canary_check(t));

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * task_canary_check_all returns the count of broken canaries.
 * Test as a DELTA against whatever the baseline is — the test
 * harness may already have broken canaries from unrelated state
 * (this isn't the test that asserts a clean baseline; that's the
 * job of the system's overall integrity, surfaced via the
 * `canary` shell command). What this test asserts is that
 * corrupting one new task adds exactly one to the count, and
 * restoring removes exactly one.
 */
static void test_canary_check_all_returns_count(void)
{
    struct task *a = task_create_with_priority("canary_all_a",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    struct task *b = task_create_with_priority("canary_all_b",
                                               nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);

    int baseline = task_canary_check_all();

    /* Corrupt task `a`'s canary region. */
    uint8_t *cs = (uint8_t *)a->stack_base;
    uint8_t saved = cs[0];
    cs[0] ^= 0xFF;
    int with_one_broken = task_canary_check_all();
    TEST_ASSERT_EQUAL_INT(baseline + 1, with_one_broken);

    /* Restore so cleanup is clean. */
    cs[0] = saved;
    TEST_ASSERT_EQUAL_INT(baseline, task_canary_check_all());

    a->state = TASK_TERMINATED;
    task_destroy(a);
    b->state = TASK_TERMINATED;
    task_destroy(b);
}

/*
 * task_canary_check must tolerate NULL / freed tasks without
 * crashing. Returns 0 in both cases per its contract.
 */
static void test_canary_check_null_and_dead_safe(void)
{
    TEST_ASSERT_EQUAL_INT(0, task_canary_check(NULL));

    /* Build a "dead" task struct on the test stack: id == 0 means
     * the slot is free per task.c convention. */
    struct task dead;
    for (size_t i = 0; i < sizeof(dead); i++) {
        ((uint8_t *)&dead)[i] = 0;
    }
    /* Even with a non-null stack_base, id==0 must short-circuit. */
    uint64_t fake_stack_dummy = 0;
    dead.stack_base = &fake_stack_dummy;
    TEST_ASSERT_EQUAL_INT(0, task_canary_check(&dead));
}

/* ============================================================================
 * Unit Tests: task_sleep_ms() scheduler-blocking sleep (#319)
 * ============================================================================ */

/*
 * task_sleep_ms(0) is a no-op — returns without enqueueing or yielding.
 * Measuring wall clock is overkill; just confirm it returns promptly.
 */
static void test_task_sleep_ms_zero_returns_immediately(void)
{
    uint64_t freq = timer_get_frequency();
    uint64_t start = timer_get_count();
    task_sleep_ms(0);
    uint64_t elapsed = timer_get_count() - start;

    /* Should complete in well under a millisecond — no scheduler round-trip. */
    TEST_ASSERT_LESS_THAN(freq / 1000, elapsed);
}

/*
 * task_sleep_ms(N) must sleep at least N ms. Measure CNTPCT delta
 * across the call and convert to milliseconds.
 *
 * Upper bound: on a single-task test harness, the sleep queue wake
 * happens via the next scheduler_tick from whichever CPU is running
 * (coop-preempt or real IRQ). Some slop is expected — use a 4x cap
 * so the test is robust to host scheduling jitter under QEMU.
 */
static void test_task_sleep_ms_sleeps_at_least_ms(void)
{
    const uint32_t sleep_ms_request = 50;

    uint64_t freq = timer_get_frequency();
    uint64_t start = timer_get_count();
    task_sleep_ms(sleep_ms_request);
    uint64_t elapsed = timer_get_count() - start;

    uint64_t elapsed_ms = (elapsed * 1000) / freq;

    TEST_ASSERT_GREATER_OR_EQUAL(sleep_ms_request, elapsed_ms);
    TEST_ASSERT_LESS_THAN(sleep_ms_request * 4, elapsed_ms);
}

/*
 * After task_sleep_ms returns, the task must be TASK_READY (not
 * TASK_BLOCKED — task_wake_sleepers set it back) and wake_time_ns
 * must be cleared so a subsequent sleep works correctly.
 */
static void test_task_sleep_ms_clears_wake_state(void)
{
    task_sleep_ms(10);

    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);
    TEST_ASSERT_EQUAL_UINT64(0, self->wake_time_ns);
    TEST_ASSERT_NULL(self->sleep_next);
    /* State is TASK_RUNNING while the task is executing (us). */
    TEST_ASSERT_TRUE(self->state == TASK_RUNNING ||
                     self->state == TASK_READY);
}

/*
 * Multi-sleeper: two concurrent sleepers with different deadlines must
 * both run their post-sleep code, and the shorter sleeper must finish
 * first. Exercises the sleep queue with > 1 entry (single-entry case
 * is covered above) and proves task_wake_sleepers walks the whole
 * list rather than just the head.
 *
 * Shared state lives in file-scope statics rather than a per-test
 * context struct because the sleeper entry functions are plain
 * task_entry_t callbacks — there's no hook to pass a closure through.
 * Reset at the top of the test runner so re-entry behaves cleanly.
 */
static volatile uint32_t sleep_multi_order[2];
static volatile uint32_t sleep_multi_finished_count;

static void sleep_short_entry(void *arg)
{
    (void)arg;
    task_sleep_ms(20);
    uint32_t n = __atomic_fetch_add(&sleep_multi_finished_count, 1,
                                    __ATOMIC_SEQ_CST);
    sleep_multi_order[n] = 1;  /* short sleeper identifier */
    task_exit();
}

static void sleep_long_entry(void *arg)
{
    (void)arg;
    task_sleep_ms(80);
    uint32_t n = __atomic_fetch_add(&sleep_multi_finished_count, 1,
                                    __ATOMIC_SEQ_CST);
    sleep_multi_order[n] = 2;  /* long sleeper identifier */
    task_exit();
}

static void test_task_sleep_ms_multiple_sleepers_wake_in_order(void)
{
    sleep_multi_order[0] = 0;
    sleep_multi_order[1] = 0;
    sleep_multi_finished_count = 0;

    struct task *s = task_create_with_priority("sleep_short",
                                               sleep_short_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    struct task *l = task_create_with_priority("sleep_long",
                                               sleep_long_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NOT_NULL(l);

    /* task_create_with_priority does not auto-enqueue; tasks only run
     * once explicitly added to a CPU run queue. Add atomically under
     * IRQ-save so neither lands before the other. Pin to CPU 0 to
     * keep wake ordering observable on multi-CPU test hosts. */
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(s, 0);
    scheduler_add_task_to_cpu(l, 0);
    irq_restore(flags);

    /* Poll for both sleepers to finish, bounded by a generous wall-clock
     * timeout (500 ms >> 80 ms long sleep + test-harness jitter). */
    uint64_t freq = timer_get_frequency();
    uint64_t deadline = timer_get_count() + (freq / 1000) * 500;
    while (sleep_multi_finished_count < 2) {
        if (timer_get_count() > deadline) break;
        yield();
    }

    /* Reclaim slots before asserting, so a test-result assertion
     * failure can't leak them into subsequent tests. If the timeout
     * branch above fired, tasks may still be sleeping — force them
     * to TERMINATED via scheduler_terminate_task before destroy per
     * kernel/CLAUDE.md "Leaky tests that block CPU 1" note. */
    if (s->state != TASK_TERMINATED) scheduler_terminate_task(s);
    if (l->state != TASK_TERMINATED) scheduler_terminate_task(l);
    task_destroy(s);
    task_destroy(l);

    TEST_ASSERT_EQUAL_UINT32(2, sleep_multi_finished_count);
    /* Short sleeper (id 1) must finish before the long sleeper (id 2). */
    TEST_ASSERT_EQUAL_UINT32(1, sleep_multi_order[0]);
    TEST_ASSERT_EQUAL_UINT32(2, sleep_multi_order[1]);
}

/* ============================================================================
 * Unit Tests: task_sleep_wake — early-wake API (#332)
 * ============================================================================ */

/*
 * task_sleep_wake on a task that is sleeping must wake it well before
 * its deadline. The waker task fires task_sleep_wake on the sleeper
 * shortly after the sleeper enters task_sleep_ms; the sleeper must
 * return in much less than the requested sleep duration.
 *
 * Lower bound: ~0 ms (immediate next scheduler dispatch).
 * Upper bound: a small fraction of the requested 200 ms sleep, with
 * enough slack for QEMU/coop-preempt jitter. We use 100 ms as a
 * conservative ceiling (half the requested sleep duration).
 */
static volatile struct task *sleep_wake_target = NULL;
static volatile uint64_t     sleep_wake_woke_at = 0;
static volatile bool         sleep_wake_finished = false;

static void sleep_wake_sleeper_entry(void *arg)
{
    (void)arg;
    sleep_wake_target = task_current();
    task_sleep_ms(200);
    sleep_wake_woke_at = timer_get_count();
    sleep_wake_finished = true;
    task_exit();
}

static void test_task_sleep_wake_early_wake(void)
{
    sleep_wake_target = NULL;
    sleep_wake_woke_at = 0;
    sleep_wake_finished = false;

    struct task *s = task_create_with_priority("sleep_wake_s",
                                               sleep_wake_sleeper_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(s);

    uint64_t freq = timer_get_frequency();
    uint64_t start = timer_get_count();

    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(s, 0);
    irq_restore(flags);

    /* Spin until the sleeper has registered itself, bounded so a
     * regression that prevents the sleeper from running can't hang
     * the test. */
    uint64_t reg_deadline = start + (freq / 1000) * 50;
    while (sleep_wake_target == NULL) {
        if (timer_get_count() > reg_deadline) break;
        yield();
    }
    TEST_ASSERT_NOT_NULL((const void *)sleep_wake_target);

    /* Fire the wake. */
    task_sleep_wake((struct task *)sleep_wake_target);

    /* Wait for the sleeper to finish, bounded. */
    uint64_t finish_deadline = timer_get_count() + (freq / 1000) * 150;
    while (!sleep_wake_finished) {
        if (timer_get_count() > finish_deadline) break;
        yield();
    }

    if (s->state != TASK_TERMINATED) scheduler_terminate_task(s);
    task_destroy(s);

    TEST_ASSERT_TRUE(sleep_wake_finished);
    uint64_t elapsed_ms = ((sleep_wake_woke_at - start) * 1000) / freq;
    /* Requested sleep was 200 ms; wake must land well under that. */
    TEST_ASSERT_LESS_THAN(100, elapsed_ms);
}

/*
 * task_sleep_wake on a task that has not yet entered task_sleep_ms
 * (the wake-before-sleep race) must set TASK_FLAG_WAKEUP_PENDING.
 * The next task_sleep_ms call must observe the flag, consume it, and
 * return immediately.
 *
 * Drive this by calling task_sleep_wake(self) followed directly by
 * task_sleep_ms(200): the requested sleep should return in well under
 * the 200 ms requested.
 */
static void test_task_sleep_wake_before_sleep_sets_pending(void)
{
    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);

    uint64_t freq = timer_get_frequency();
    uint64_t start = timer_get_count();

    /* Pre-set the wake. self is not on the sleep queue, so this lands
     * on TASK_FLAG_WAKEUP_PENDING. */
    task_sleep_wake(self);

    /* The flag should now be visible on self. */
    TEST_ASSERT_TRUE((self->flags & TASK_FLAG_WAKEUP_PENDING) != 0);

    /* task_sleep_ms must consume the flag and return immediately. */
    task_sleep_ms(200);

    uint64_t elapsed = timer_get_count() - start;
    uint64_t elapsed_ms = (elapsed * 1000) / freq;

    /* Should be far below the requested 200 ms. */
    TEST_ASSERT_LESS_THAN(50, elapsed_ms);

    /* Flag must be cleared so subsequent sleeps work normally. */
    TEST_ASSERT_TRUE((self->flags & TASK_FLAG_WAKEUP_PENDING) == 0);
}

/* ============================================================================
 * Unit Tests: Deadline Boost Logic
 * ============================================================================ */

/*
 * Test: Task with no deadline has effective_priority == base priority
 */
static void test_no_deadline_no_boost(void)
{
    struct task *t = task_create_with_priority("test_no_dl", NULL, NULL, TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);

    /* No deadline set - effective should equal base */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, t->priority);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, t->effective_priority);
    TEST_ASSERT_EQUAL_UINT64(0, t->deadline_ns);

    /* Clean up - mark as terminated so destroy works */
    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Test: Setting deadline updates task field
 */
static void test_deadline_field_set(void)
{
    struct task *t = task_create_with_priority("test_dl", NULL, NULL, TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);

    uint64_t deadline = 1000000000ULL; /* 1 second */
    task_set_deadline(t, deadline);

    TEST_ASSERT_EQUAL_UINT64(deadline, t->deadline_ns);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Test: Distant deadline (> 100ms) does not boost priority
 *
 * This test requires adding task to queue to trigger boost calculation.
 * Use direct CPU 0 assignment to test boost logic in isolation.
 */
static void test_distant_deadline_no_boost(void)
{
    struct task *t = task_create_with_priority("dist_dl", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* #1233 class: the task is queued unpinned on CPU 0, so with only the
     * caller's IRQs masked another CPU could steal it. A thief that has
     * taken it off CPU 0's queue but not yet queued it on its own is in no
     * queue, so scheduler_remove_task() misses it and the reclaim below
     * destroys a task the thief then queues (#1495). Seen on benchmark code
     * as the panic "pick_next_task: stale TERMINATED/DESTROYED task at
     * queue head (CPU 2, task='5ms_dl', state=3)" in 1 WORK_STEALING=ON
     * suite run. The add, read and remove therefore run inside a CPU
     * fence (test_wait.h). The deadline is set inside the fence, right
     * before the add, so the fence's start-up time cannot use it up. */
    uint8_t eff = 0;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("dist_dl", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        uint64_t now = slm_get_time_ns();
        task_set_deadline(t, now + (200 * 1000000ULL));

        /* Add to CPU 0 directly - this triggers boost calculation */
        scheduler_add_task_to_cpu(t, 0);
        TEST_RACE_WINDOW(RI_S6_DEADLINE_BOOST);
        eff = t->effective_priority;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = reap_unrun(t, 0u);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* With 200ms remaining, no boost should be applied */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW, eff);
}

/*
 * Test: Deadline < 100ms gets +1 boost
 *
 * Use 90ms to stay safely in the 50-100ms range.
 */
static void test_deadline_100ms_boost_plus_one(void)
{
    struct task *t = task_create_with_priority("90ms_dl", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* #1233 class: the task is queued unpinned on CPU 0, so with only the
     * caller's IRQs masked another CPU could steal it. A thief that has
     * taken it off CPU 0's queue but not yet queued it on its own is in no
     * queue, so scheduler_remove_task() misses it and the reclaim below
     * destroys a task the thief then queues (#1495). Seen on benchmark code
     * as the panic "pick_next_task: stale TERMINATED/DESTROYED task at
     * queue head (CPU 2, task='5ms_dl', state=3)" in 1 WORK_STEALING=ON
     * suite run. The add, read and remove therefore run inside a CPU
     * fence (test_wait.h). The deadline is set inside the fence, right
     * before the add, so the fence's start-up time cannot use it up. */
    uint8_t eff = 0;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("90ms_dl", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        uint64_t now = slm_get_time_ns();
        task_set_deadline(t, now + (90 * 1000000ULL));

        /* Add to CPU 0 directly - this triggers boost calculation */
        scheduler_add_task_to_cpu(t, 0);
        TEST_RACE_WINDOW(RI_S6_DEADLINE_BOOST);
        eff = t->effective_priority;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = reap_unrun(t, 0u);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* Should be boosted by +1 (LOW=2 -> 3) */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW + 1, eff);
}

/*
 * Test: Deadline < 50ms boosts to HIGH
 *
 * Use 45ms to stay safely in the 10-50ms range even after setup time.
 */
static void test_deadline_50ms_boost_to_high(void)
{
    struct task *t = task_create_with_priority("45ms_dl", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* #1233 class: the task is queued unpinned on CPU 0, so with only the
     * caller's IRQs masked another CPU could steal it. A thief that has
     * taken it off CPU 0's queue but not yet queued it on its own is in no
     * queue, so scheduler_remove_task() misses it and the reclaim below
     * destroys a task the thief then queues (#1495). Seen on benchmark code
     * as the panic "pick_next_task: stale TERMINATED/DESTROYED task at
     * queue head (CPU 2, task='5ms_dl', state=3)" in 1 WORK_STEALING=ON
     * suite run. The add, read and remove therefore run inside a CPU
     * fence (test_wait.h). The deadline is set inside the fence, right
     * before the add, so the fence's start-up time cannot use it up. */
    uint8_t eff = 0;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("45ms_dl", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        uint64_t now = slm_get_time_ns();
        task_set_deadline(t, now + (45 * 1000000ULL));

        /* Add to CPU 0 directly - this triggers boost calculation */
        scheduler_add_task_to_cpu(t, 0);
        TEST_RACE_WINDOW(RI_S6_DEADLINE_BOOST);
        eff = t->effective_priority;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = reap_unrun(t, 0u);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* Should be boosted to HIGH (not CRITICAL) */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, eff);
}

/*
 * Test: Deadline < 10ms boosts to CRITICAL
 *
 * Use 5ms offset and CPU 0 for deterministic testing.
 */
static void test_deadline_10ms_boost_to_critical(void)
{
    struct task *t = task_create_with_priority("5ms_dl", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* #1233 class: the task is queued unpinned on CPU 0, so with only the
     * caller's IRQs masked another CPU could steal it. A thief that has
     * taken it off CPU 0's queue but not yet queued it on its own is in no
     * queue, so scheduler_remove_task() misses it and the reclaim below
     * destroys a task the thief then queues (#1495). Seen on benchmark code
     * as the panic "pick_next_task: stale TERMINATED/DESTROYED task at
     * queue head (CPU 2, task='5ms_dl', state=3)" in 1 WORK_STEALING=ON
     * suite run. The add, read and remove therefore run inside a CPU
     * fence (test_wait.h). The deadline is set inside the fence, right
     * before the add, so the fence's start-up time cannot use it up. */
    uint8_t eff = 0;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("5ms_dl", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        uint64_t now = slm_get_time_ns();
        task_set_deadline(t, now + (5 * 1000000ULL));

        /* Add to CPU 0 directly - this triggers boost calculation */
        scheduler_add_task_to_cpu(t, 0);
        TEST_RACE_WINDOW(RI_S6_DEADLINE_BOOST);
        eff = t->effective_priority;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = reap_unrun(t, 0u);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* Should be boosted to CRITICAL */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL, eff);
}

/*
 * Test: Missed deadline (past) boosts to CRITICAL
 *
 * Use CPU 0 directly for deterministic testing.
 */
static void test_missed_deadline_boost_to_critical(void)
{
    struct task *t = task_create_with_priority("past_dl", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* #1233 class: the task is queued unpinned on CPU 0, so with only the
     * caller's IRQs masked another CPU could steal it. A thief that has
     * taken it off CPU 0's queue but not yet queued it on its own is in no
     * queue, so scheduler_remove_task() misses it and the reclaim below
     * destroys a task the thief then queues (#1495). Seen on benchmark code
     * as the panic "pick_next_task: stale TERMINATED/DESTROYED task at
     * queue head (CPU 2, task='5ms_dl', state=3)" in 1 WORK_STEALING=ON
     * suite run. The add, read and remove therefore run inside a CPU
     * fence (test_wait.h). The deadline is set inside the fence, right
     * before the add, so the fence's start-up time cannot use it up. */
    uint8_t eff = 0;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("past_dl", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        uint64_t now = slm_get_time_ns();
        task_set_deadline(t, now > 1000000ULL ? now - 1000000ULL : 1);

        /* Add to CPU 0 directly - this triggers boost calculation */
        scheduler_add_task_to_cpu(t, 0);
        TEST_RACE_WINDOW(RI_S6_DEADLINE_BOOST);
        eff = t->effective_priority;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = reap_unrun(t, 0u);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* Missed deadline should be CRITICAL */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL, eff);
}

/* ============================================================================
 * Unit Tests: Priority Setting
 * ============================================================================ */

/*
 * Test: task_set_priority updates priority field
 */
static void test_set_priority_updates_field(void)
{
    struct task *t = task_create("set_pri", NULL, NULL);
    TEST_ASSERT_NOT_NULL(t);

    /* Default is NORMAL */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, t->priority);

    /* Set to HIGH */
    task_set_priority(t, TASK_PRIORITY_HIGH);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, t->priority);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Test: Priority clamped to valid range
 */
static void test_priority_clamped_to_max(void)
{
    struct task *t = task_create("clamp", NULL, NULL);
    TEST_ASSERT_NOT_NULL(t);

    /* Try to set priority above MAX (7) */
    task_set_priority(t, 100);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_MAX, t->priority);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/* ============================================================================
 * Unit Tests: FFI Task API
 * ============================================================================ */

/*
 * Test: slm_task_create returns valid task ID
 */
/*
 * Signal for blocking FFI test tasks.
 * The task waits for this flag before exiting, giving tests time to
 * inspect/modify the task on SMP systems where the task may start
 * running immediately on another CPU.
 */
static volatile bool ffi_task_proceed = false;

/*
 * Blocking task for FFI tests.
 * Waits for ffi_task_proceed flag before exiting.
 */
static void blocking_ffi_task(void *arg)
{
    (void)arg;
    while (!ffi_task_proceed) {
        yield();
    }
}

/*
 * Task for test_ffi_task_create_returns_id. It does not exit until the test
 * has looked it up (#1513): slm_task_create() queues it unpinned, so another
 * CPU can run it at once, and a task that yielded once and returned could be
 * run to its exit and reaped (slot id cleared) before the test's
 * task_get(id), which then returned NULL (1 of 200 WORK_STEALING=ON suites).
 * `arg` points at the gate the test opens after the lookup (release store,
 * acquire load). The 2 s bound only keeps the task from spinning for ever
 * if the test is broken; the test opens the gate before any assert.
 */
static uint32_t ffi_create_gate;

static void dummy_task(void *arg)
{
    uint32_t *gate = arg;
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (__atomic_load_n(gate, __ATOMIC_ACQUIRE) == 0 &&
           timer_get_count() - t0 < 2u * f) {
        yield();
    }
}

static void test_ffi_task_create_returns_id(void)
{
    __atomic_store_n(&ffi_create_gate, 0u, __ATOMIC_RELEASE);
    uint32_t id = slm_task_create("ffi_test", dummy_task, &ffi_create_gate);
    TEST_RACE_WINDOW(RI_S6_FFI_CREATE_GET);
    /* Verify task exists (the gate keeps it from exiting before this). */
    struct task *t = id != 0 ? task_get(id) : NULL;
    __atomic_store_n(&ffi_create_gate, 1u, __ATOMIC_RELEASE);
    TEST_ASSERT(id != 0);
    TEST_ASSERT_NOT_NULL(t);

    /* Wait for task to complete (it yields once then exits). Wall-clock
     * bound: the old 500,000 yields lasted 1.15 s on Pi 5 with the NC axis
     * (2.3 us per yield, C1 run 2); 2 s, rounded up. */
    TEST_ASSERT_MESSAGE(test_wait_task_terminated("ffi_test", t, TEST_WAIT_S(2)) >= 0,
                        "ffi_test task did not complete");
    task_destroy(t);
}

/*
 * Test: slm_task_set_priority works via FFI
 */
static void test_ffi_set_priority(void)
{
    /* Reset signal so task blocks */
    ffi_task_proceed = false;

    /* Create the task and queue it on CPU 0 (scheduler_add_task_to_cpu),
     * not through slm_task_create's round-robin dispatch. The task is not
     * pinned (cpu_affinity stays ANY), so another CPU may steal and run
     * it; that only moves where it runs. The test reads no placement and
     * does not reclaim the task as never-run: it waits for the task to
     * exit, so a steal cannot change what it checks. */
    struct task *t = task_create("ffi_pri", (task_entry_t)blocking_ffi_task, NULL);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_add_task_to_cpu(t, 0);

    /* Raise the spinner's priority and release it in one IRQ-masked
     * step. Otherwise a CPU 0 timer tick between the two lets the HIGH
     * spinner preempt this NORMAL test task, and strict priority never
     * runs us again to set ffi_task_proceed: a livelock that appeared
     * once QEMU CPU 0 took real timer IRQs (#1051). */
    irq_flags_t flags = irq_save();
    int ret = slm_task_set_priority(t->id, TASK_PRIORITY_HIGH);
    uint8_t prio = t->priority;
    ffi_task_proceed = true;   /* signal task to exit */
    irq_restore(flags);

    TEST_ASSERT_EQUAL_INT(SLM_OK, ret);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, prio);

    /* Wait for task to complete (2 s: see test_ffi_task_create_returns_id). */
    TEST_ASSERT_MESSAGE(test_wait_task_terminated("ffi_pri", t, TEST_WAIT_S(2)) >= 0,
                        "ffi_pri task did not complete");
    task_destroy(t);
}

/*
 * Test: slm_task_set_deadline works via FFI
 */
static void test_ffi_set_deadline(void)
{
    /* Reset signal so task blocks */
    ffi_task_proceed = false;

    /* Queued on CPU 0, not pinned: same as test_ffi_set_priority. */
    struct task *t = task_create("ffi_dl", (task_entry_t)blocking_ffi_task, NULL);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_add_task_to_cpu(t, 0);

    /* Same IRQ-masked set-and-release as test_ffi_set_priority: this
     * deadline is already in the past, so the next tick boosts the
     * spinner to critical priority and it would starve this task. */
    uint64_t deadline = 999999999ULL;
    irq_flags_t flags = irq_save();
    int ret = slm_task_set_deadline(t->id, deadline);
    uint64_t got = t->deadline_ns;
    ffi_task_proceed = true;   /* signal task to exit */
    irq_restore(flags);

    TEST_ASSERT_EQUAL_INT(SLM_OK, ret);
    TEST_ASSERT_EQUAL_UINT64(deadline, got);

    /* Wait for task to complete (2 s: see test_ffi_task_create_returns_id). */
    TEST_ASSERT_MESSAGE(test_wait_task_terminated("ffi_dl", t, TEST_WAIT_S(2)) >= 0,
                        "ffi_dl task did not complete");
    task_destroy(t);
}

/*
 * Test: FFI functions return error for invalid task ID
 */
static void test_ffi_invalid_task_id(void)
{
    int ret = slm_task_set_priority(99999, TASK_PRIORITY_HIGH);
    TEST_ASSERT_EQUAL_INT(SLM_ERR_INVALID, ret);

    ret = slm_task_set_deadline(99999, 1000);
    TEST_ASSERT_EQUAL_INT(SLM_ERR_INVALID, ret);
}

/* ============================================================================
 * Integration Tests: Priority Ordering
 * ============================================================================
 *
 * These tests verify that tasks actually run in priority order.
 * They create tasks on a secondary CPU and track execution order.
 */

/*
 * Barrier for SMP-safe priority ordering tests.
 * Tasks wait on this barrier before recording their execution order.
 * This ensures all tasks are queued before any starts recording.
 */
static volatile bool order_barrier_released = false;

/* Task that records its ID in the execution order array */
static void order_tracking_task(void *arg)
{
    int task_id = (int)(uintptr_t)arg;

    /* Wait at barrier until all tasks are queued */
    while (!order_barrier_released) {
        /* Spin-wait - don't yield to avoid scheduler interference */
        __asm__ volatile("yield" ::: "memory");
    }

    irq_flags_t flags = spin_lock_irqsave(&test_lock);
    if (execution_index < 8) {
        execution_order[execution_index++] = task_id;
    }
    spin_unlock_irqrestore(&test_lock, flags);

    /* Small delay to ensure tasks don't all run simultaneously */
    test_delay(10000);
}

/*
 * Test: High priority task runs before low priority task
 *
 * This test queues a LOW priority task, then a HIGH priority task.
 * Due to priority ordering, HIGH should run first.
 */
static void test_high_priority_runs_first(void)
{
    /* Reset execution tracking and barrier */
    execution_index = 0;
    for (int i = 0; i < 8; i++) execution_order[i] = -1;
    order_barrier_released = false;

    /* Create tasks with different priorities */
    struct task *low = task_create_with_priority("low", order_tracking_task,
                                                  (void *)1, TASK_PRIORITY_LOW);
    struct task *high = task_create_with_priority("high", order_tracking_task,
                                                   (void *)2, TASK_PRIORITY_HIGH);

    TEST_ASSERT_NOT_NULL(low);
    TEST_ASSERT_NOT_NULL(high);

    /* Pin to CPU 0: single-CPU priority-ordering assertion. Without
     * pinning, a work-stealing idle CPU can take LOW off CPU 0's
     * deque (FIFO) before CPU 0 wakes up and picks HIGH. */
    low->cpu_affinity = 0;
    high->cpu_affinity = 0;

    /* Lower our priority below all test tasks BEFORE adding them.
     * This ensures when barrier is released, scheduler picks by priority. */
    struct task *self = task_current();
    uint8_t saved_pri = self->effective_priority;
    self->priority = TASK_PRIORITY_IDLE;
    self->effective_priority = TASK_PRIORITY_IDLE;

    /* Add LOW first, then HIGH - but HIGH should run first due to priority.
     * Use CPU 0 and disable IRQs to add atomically. */
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(low, 0);
    scheduler_add_task_to_cpu(high, 0);
    /* Release the barrier before re-enabling IRQs: the tasks are all
     * queued, so recording order is still decided by priority. Releasing
     * after irq_restore let a CPU 0 timer tick switch to a HIGH spinner
     * that never yields to the scheduler while this task sits at IDLE
     * priority, so the barrier was never released (#1051). */
    __asm__ volatile("dmb sy" ::: "memory");
    order_barrier_released = true;
    irq_restore(flags);

    /* Wait for both tasks to complete, yielding to let them run.
     * Wall-clock bound, 1 s: the old count of yields with a short delay
     * lasted milliseconds, and a yield can run other tasks for milliseconds
     * (C1 run 2), so 1 s is the floor for a wait not measured on its own. */
    {
        struct task *const ts[] = { low, high };
        (void)sched_wait_all_terminated("prio_order", ts, 2, 10000, TEST_WAIT_S(1));
    }

    /* Restore our priority */
    self->priority = saved_pri;
    self->effective_priority = saved_pri;

    /* Verify execution order: HIGH (2) should run before LOW (1) */
    TEST_ASSERT_EQUAL_INT(2, execution_order[0]); /* HIGH ran first */
    TEST_ASSERT_EQUAL_INT(1, execution_order[1]); /* LOW ran second */

    task_destroy(high);
    task_destroy(low);
}

/*
 * Test: Multiple priority levels execute in correct order
 *
 * Queues tasks at IDLE, LOW, NORMAL, HIGH, CRITICAL priorities.
 * Verifies they execute in descending priority order.
 */
static void test_priority_ordering_multiple_levels(void)
{
    /* Reset execution tracking and barrier */
    execution_index = 0;
    for (int i = 0; i < 8; i++) execution_order[i] = -1;
    order_barrier_released = false;

    /* Create tasks at different priority levels */
    struct task *idle = task_create_with_priority("p_idle", order_tracking_task,
                                                   (void *)0, TASK_PRIORITY_IDLE);
    struct task *low = task_create_with_priority("p_low", order_tracking_task,
                                                  (void *)2, TASK_PRIORITY_LOW);
    struct task *normal = task_create_with_priority("p_norm", order_tracking_task,
                                                     (void *)4, TASK_PRIORITY_NORMAL);
    struct task *high = task_create_with_priority("p_high", order_tracking_task,
                                                   (void *)6, TASK_PRIORITY_HIGH);
    struct task *critical = task_create_with_priority("p_crit", order_tracking_task,
                                                       (void *)7, TASK_PRIORITY_CRITICAL);

    TEST_ASSERT_NOT_NULL(idle);
    TEST_ASSERT_NOT_NULL(low);
    TEST_ASSERT_NOT_NULL(normal);
    TEST_ASSERT_NOT_NULL(high);
    TEST_ASSERT_NOT_NULL(critical);

    /* Pin to CPU 0 so work-stealing can't reorder the tasks FIFO
     * from another CPU's idle loop. This test asserts strict
     * priority ordering within CPU 0's runqueue; it is not testing
     * cross-CPU placement. */
    idle->cpu_affinity = 0;
    low->cpu_affinity = 0;
    normal->cpu_affinity = 0;
    high->cpu_affinity = 0;
    critical->cpu_affinity = 0;

    /* Lower our priority below all test tasks BEFORE adding them */
    struct task *self = task_current();
    uint8_t saved_pri = self->effective_priority;
    self->priority = TASK_PRIORITY_IDLE;
    self->effective_priority = TASK_PRIORITY_IDLE;

    /* Add tasks to CPU 0 (same as test task).
     * Disable IRQs to prevent preemption while adding all tasks. */
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(normal, 0);
    scheduler_add_task_to_cpu(idle, 0);
    scheduler_add_task_to_cpu(critical, 0);
    scheduler_add_task_to_cpu(low, 0);
    scheduler_add_task_to_cpu(high, 0);
    /* Release the barrier before re-enabling IRQs: the tasks are all
     * queued, so recording order is still decided by priority. Releasing
     * after irq_restore let a CPU 0 timer tick switch to a HIGH spinner
     * that never yields to the scheduler while this task sits at IDLE
     * priority, so the barrier was never released (#1051). */
    __asm__ volatile("dmb sy" ::: "memory");
    order_barrier_released = true;
    irq_restore(flags);

    /* Wait for all tasks to complete, yielding to let them run.
     * Wall-clock bound, 1 s: the old count of yields with a short delay
     * lasted milliseconds, and a yield can run other tasks for milliseconds
     * (C1 run 2), so 1 s is the floor for a wait not measured on its own. */
    {
        struct task *const ts[] = { idle, low, normal, high, critical };
        (void)sched_wait_all_terminated("prio_all_levels", ts, 5, 10000, TEST_WAIT_S(1));
    }

    /* Restore our priority */
    self->priority = saved_pri;
    self->effective_priority = saved_pri;

    /* Verify execution order: CRITICAL(7), HIGH(6), NORMAL(4), LOW(2), IDLE(0) */
    TEST_ASSERT_EQUAL_INT(7, execution_order[0]); /* CRITICAL first */
    TEST_ASSERT_EQUAL_INT(6, execution_order[1]); /* HIGH second */
    TEST_ASSERT_EQUAL_INT(4, execution_order[2]); /* NORMAL third */
    TEST_ASSERT_EQUAL_INT(2, execution_order[3]); /* LOW fourth */
    TEST_ASSERT_EQUAL_INT(0, execution_order[4]); /* IDLE last */

    task_destroy(critical);
    task_destroy(high);
    task_destroy(normal);
    task_destroy(low);
    task_destroy(idle);
}

/*
 * Test: Deadline boost affects execution order
 *
 * Two LOW priority tasks, but one has an urgent deadline.
 * The urgent one should run first due to deadline boost.
 */
static void test_deadline_boost_affects_order(void)
{
    /* Reset execution tracking and barrier */
    execution_index = 0;
    for (int i = 0; i < 8; i++) execution_order[i] = -1;
    order_barrier_released = false;

    uint64_t now = slm_get_time_ns();

    /* Create two LOW priority tasks */
    struct task *no_deadline = task_create_with_priority("no_dl", order_tracking_task,
                                                          (void *)1, TASK_PRIORITY_LOW);
    struct task *urgent = task_create_with_priority("urgent", order_tracking_task,
                                                     (void *)2, TASK_PRIORITY_LOW);

    TEST_ASSERT_NOT_NULL(no_deadline);
    TEST_ASSERT_NOT_NULL(urgent);

    /* Pin to CPU 0: the deadline-boost assertion is about CPU 0's
     * priority scheduler seeing the boost; work-stealing thieves
     * don't know about deadlines and would take no_deadline FIFO. */
    no_deadline->cpu_affinity = 0;
    urgent->cpu_affinity = 0;

    /* Set urgent deadline (5ms) - will boost to CRITICAL */
    task_set_deadline(urgent, now + (5 * 1000000ULL));

    /* Lower our priority below all test tasks BEFORE adding them */
    struct task *self = task_current();
    uint8_t saved_pri = self->effective_priority;
    self->priority = TASK_PRIORITY_IDLE;
    self->effective_priority = TASK_PRIORITY_IDLE;

    /* Add no_deadline first, then urgent.
     * Use CPU 0 and disable IRQs to add atomically. */
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(no_deadline, 0);
    scheduler_add_task_to_cpu(urgent, 0);
    /* Release the barrier before re-enabling IRQs: the tasks are all
     * queued, so recording order is still decided by priority. Releasing
     * after irq_restore let a CPU 0 timer tick switch to a HIGH spinner
     * that never yields to the scheduler while this task sits at IDLE
     * priority, so the barrier was never released (#1051). */
    __asm__ volatile("dmb sy" ::: "memory");
    order_barrier_released = true;
    irq_restore(flags);

    /* Wait for completion, yielding to let tasks run.
     * Wall-clock bound, 1 s: the old count of yields with a short delay
     * lasted milliseconds, and a yield can run other tasks for milliseconds
     * (C1 run 2), so 1 s is the floor for a wait not measured on its own. */
    {
        struct task *const ts[] = { no_deadline, urgent };
        (void)sched_wait_all_terminated("deadline_order", ts, 2, 10000, TEST_WAIT_S(1));
    }

    /* Restore our priority */
    self->priority = saved_pri;
    self->effective_priority = saved_pri;

    /* Urgent (2) should run first despite being added second */
    TEST_ASSERT_EQUAL_INT(2, execution_order[0]); /* Urgent ran first */
    TEST_ASSERT_EQUAL_INT(1, execution_order[1]); /* No deadline ran second */

    task_destroy(urgent);
    task_destroy(no_deadline);
}

/* ============================================================================
 * Unit Tests: Core Isolation
 * ============================================================================ */

/*
 * Test: sched_isolate_core marks core as isolated
 */
static void test_isolate_core_marks_isolated(void)
{
    /* CPU 1 should not be isolated initially */
    TEST_ASSERT_EQUAL_INT(0, sched_is_core_isolated(1));
    TEST_ASSERT_EQUAL_UINT32(0, sched_get_isolated_cores());

    /* Isolate CPU 1 */
    int ret = sched_isolate_core(1);
    TEST_ASSERT_EQUAL_INT(0, ret);

    /* Verify it's now isolated */
    TEST_ASSERT_EQUAL_INT(1, sched_is_core_isolated(1));
    TEST_ASSERT_EQUAL_UINT32(0x2, sched_get_isolated_cores()); /* bit 1 set */

    /* Clean up */
    sched_unisolate_core(1);
    TEST_ASSERT_EQUAL_INT(0, sched_is_core_isolated(1));
}

/*
 * Test: Cannot isolate CPU 0 (boot CPU)
 */
static void test_cannot_isolate_cpu0(void)
{
    int ret = sched_isolate_core(0);
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_EQUAL_INT(0, sched_is_core_isolated(0));
}

/*
 * Test: Invalid CPU returns error
 */
static void test_isolate_invalid_cpu(void)
{
    int ret = sched_isolate_core(99);
    TEST_ASSERT_EQUAL_INT(-1, ret);
}

/*
 * Test: Task with CPU_AFFINITY_ANY avoids isolated cores
 *
 * Isolate CPU 1, create a task with CPU_AFFINITY_ANY.
 * The task should be placed on CPU 0 (not the isolated CPU 1).
 */
static void test_affinity_any_avoids_isolated(void)
{
    /* Isolate CPU 1 */
    sched_isolate_core(1);

    /* Create task with no affinity (CPU_AFFINITY_ANY) */
    struct task *t = task_create_with_priority("any_aff", nop_entry, NULL, TASK_PRIORITY_NORMAL);
    unrun_note(t);
    uint32_t affinity = t ? t->cpu_affinity : 0u;

    /* #1233: read the placement inside a CPU fence. With IRQs masked on
     * the caller only, CPU 2 or 3 could steal the task off CPU 1 before
     * the read and the `!= 1` check would pass on a wrong placement. The
     * assert also used to sit inside the IRQs-masked region. */
    uint32_t placed = UINT32_MAX;
    uint32_t queued_on = UNRUN_ANY_CPU;
    bool unrun = true;
    irq_flags_t flags;
    bool fenced = t != NULL &&
        test_cpu_fence_begin("any_aff", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        scheduler_add_task(t);
        queued_on = t->assigned_cpu;
        TEST_RACE_WINDOW(RI_S6_ANY_AVOIDS_ISO);
        placed = t->assigned_cpu;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }

    /* Clean up before asserting */
    sched_unisolate_core(1);
    if (t) {
        unrun = reap_unrun(t, queued_on);
    }

    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT32(CPU_AFFINITY_ANY, affinity);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* Task should NOT be assigned to isolated CPU 1 */
    TEST_ASSERT(placed != 1);
}

/*
 * Test: Pinned task runs on isolated core
 *
 * Isolate CPU 1, create a task pinned to CPU 1.
 * The task should still be placed on CPU 1 despite isolation.
 */
static void test_pinned_task_runs_on_isolated(void)
{
    /* Isolate CPU 1 */
    sched_isolate_core(1);

    /* Create task pinned to CPU 1 */
    struct task *t = task_create_with_priority("pinned", nop_entry, NULL, TASK_PRIORITY_NORMAL);
    unrun_note(t);

    /* Set affinity to CPU 1 before adding to scheduler */
    if (t) {
        t->cpu_affinity = 1;
    }

    /* #1233 class: the task is queued on CPU 1 (and CPU 1 is notified),
     * so with only the caller's IRQs masked CPU 1 could pick and run it
     * between the add and the remove, and the never-run reclaim would then
     * destroy a task that ran (#1213 class; the #1162 shape that
     * test_migrate_ready_task_updates_assigned_cpu guards with a spinner).
     * The add, read and remove therefore run inside a CPU fence, whose
     * spinner holds CPU 1 (pinned, so isolation does not keep it off).
     * The assert used to sit inside the IRQs-masked region. */
    uint32_t placed = UINT32_MAX;
    uint32_t queued_on = UNRUN_ANY_CPU;
    bool unrun = true;
    irq_flags_t flags;
    bool fenced = t != NULL &&
        test_cpu_fence_begin("pinned_iso", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        scheduler_add_task(t);
        queued_on = t->assigned_cpu;
        TEST_RACE_WINDOW(RI_S6_PINNED_ISOLATED);
        placed = t->assigned_cpu;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }

    /* Clean up before asserting */
    sched_unisolate_core(1);
    if (t) {
        unrun = reap_unrun(t, queued_on);
    }

    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* Task should be on isolated CPU 1 (pinned overrides isolation) */
    TEST_ASSERT_EQUAL_UINT32(1, placed);
}

/*
 * Test: sched_set_task_affinity updates affinity
 */
static void test_set_affinity_updates_field(void)
{
    struct task *t = task_create("aff_test", nop_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);

    /* Default is CPU_AFFINITY_ANY */
    TEST_ASSERT_EQUAL_UINT32(CPU_AFFINITY_ANY, t->cpu_affinity);

    /* Set to CPU 1 */
    int ret = sched_set_task_affinity(t, 1);
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_UINT32(1, t->cpu_affinity);

    /* Set back to ANY */
    ret = sched_set_task_affinity(t, CPU_AFFINITY_ANY);
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_UINT32(CPU_AFFINITY_ANY, t->cpu_affinity);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

/*
 * Test: sched_set_task_affinity rejects invalid CPU
 */
static void test_set_affinity_invalid_cpu(void)
{
    struct task *t = task_create("aff_inv", nop_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);

    int ret = sched_set_task_affinity(t, 99);
    TEST_ASSERT_EQUAL_INT(-1, ret);

    /* Affinity should be unchanged */
    TEST_ASSERT_EQUAL_UINT32(CPU_AFFINITY_ANY, t->cpu_affinity);

    t->state = TASK_TERMINATED;
    task_destroy(t);
}

static volatile bool migrate_spin_release;
static volatile bool migrate_spin_started;

/* Holds its CPU without yielding until released. */
static void migrate_spin_entry(void *arg);

/*
 * Runs after the test whether it passed or not. A failed assert returns from
 * the test before its own release, which left the spinner holding CPU 1 at
 * high priority: every later test that needs CPU 1 then hung, and one
 * failure became a suite timeout (#475 W10). Then waits for the spinner to
 * leave, so the next test starts with CPU 1 free.
 */
static volatile bool migrate_spin_done;

static void migrate_spin_cleanup(void)
{
    migrate_spin_release = true;
    for (uint32_t i = 0; i < 1000u && migrate_spin_started &&
                         !migrate_spin_done; i++) {
        task_sleep_ms(1);
    }
}

static void migrate_spin_entry(void *arg)
{
    (void)arg;
    migrate_spin_started = true;
    while (!migrate_spin_release) {
        __asm__ volatile("" ::: "memory");
    }
    migrate_spin_done = true;
    task_exit();
}

/* Keep CPU 1 busy with a HIGH spinner, so a task queued there stays queued:
 * since #1396 the add wakes an idle CPU at once and a nop task would run and
 * exit before the test looks at it. Release with migrate_spin_release;
 * migrate_spin_cleanup() covers a failed assert. */
static bool migrate_hold_cpu1(void)
{
    migrate_spin_release = false;
    migrate_spin_started = false;
    migrate_spin_done = false;
    struct task *spin = task_create_with_priority("mig_spin", migrate_spin_entry,
                                                  NULL, TASK_PRIORITY_HIGH);
    if (!spin) {
        return false;
    }
    spin->cpu_affinity = 1;
    scheduler_add_task_to_cpu(spin, 1);
    for (uint32_t i = 0; i < 1000u && !migrate_spin_started; i++) {
        task_sleep_ms(1);
    }
    return migrate_spin_started;
}

/*
 * Regression test: sched_migrate_task must not double-queue a task
 * that was stolen between the assigned_cpu read and the rq_lock acquire.
 *
 * Race (fixed April 16, 2026, commit f7cae25):
 *   Thread A (CPU 0): reads task->assigned_cpu = 1
 *   Thread B (stealer on CPU 2): pulls task from CPU 1's queue onto CPU 2's
 *   Thread A: acquires rq_lock[1] and rq_lock[3]
 *   Thread A: calls remove_from_cpu_queue_locked(task, 1) — returns 0
 *             (task no longer on CPU 1's queue, but the old code ignored
 *              the return value)
 *   Thread A: calls add_to_cpu_queue_locked(task, 3) — LINKS the task into
 *             CPU 3's queue while it is already on CPU 2's queue, setting
 *             task->next to corrupt one of the two queues' linked lists.
 *   Both CPUs pick the task and run its entry wrapper on shared stack state.
 *
 * This test simulates the stolen-task case by manually removing the task
 * from its queue (via scheduler_remove_task) before calling sched_migrate_task.
 * The fix returns 1 (not moved, #1241) without adding the task to the target
 * queue. The task's `next` pointer and the target queue's head/tail are
 * left untouched — there's nothing to queue because the task isn't here.
 * Since #1241 it also leaves task->assigned_cpu alone: the task is in
 * another mover's hands, and that mover's enqueue sets assigned_cpu under
 * the destination's rq_lock. Writing the target here (the April 2026 code)
 * made assigned_cpu name a queue that does not hold the task whenever the
 * thief had already queued it on a third CPU (test_sched_lifecycle.c).
 */
static void test_migrate_stolen_task_no_double_queue(void)
{
    if (cpu_count < 4) {
        TEST_IGNORE_MESSAGE("Requires cpu_count >= 4 for CPU 1 / CPU 3 migration");
        return;
    }

    TEST_ASSERT_TRUE_MESSAGE(migrate_hold_cpu1(), "CPU 1 spinner did not start");

    struct task *t = task_create("mig_stolen", nop_entry, NULL);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* Everything from the placement to the migration runs inside a CPU
     * fence and is asserted after it (#1233; see
     * test_policy_custom_assign_cpu_called). The task is unpinned: outside
     * the fence CPU 1 could run it, or under WORK_STEALING CPU 2 or 3 could
     * steal it, before the "placed on CPU 1" read and the queue walks. */
    struct cpu_runqueue *rq1 = sched_cpu_rq(1);
    struct cpu_runqueue *rq3 = sched_cpu_rq(3);
    uint32_t placed = UINT32_MAX;
    bool found_on_cpu1 = true;
    bool rq3_head_same = false;
    bool rq3_ready_same = false;
    int ret = -1;
    uint32_t migrated_to = UINT32_MAX;
    bool never_ran = false;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("mig_stolen", SCHED_FENCE_TIMEOUT_US,
                                       &flags);
    if (fenced) {
        /* Place on CPU 1's queue. Default affinity is ANY, which is fine
         * for sched_migrate_task's affinity check. */
        scheduler_add_task_to_cpu(t, 1);
        TEST_RACE_WINDOW(RI_S6_MIGRATE_STOLEN);
        placed = t->assigned_cpu;

        /* Simulate a work-stealing thief pulling the task from CPU 1's
         * queue. scheduler_remove_task removes from the task's current
         * assigned CPU without changing the task state (same path a
         * thief's remove_from_cpu_queue_locked takes during steal
         * validation). */
        scheduler_remove_task(t);

        /* Premise (#1233): until here the task never ran. Read before the
         * test forces the state to READY below, which would hide a task a
         * CPU had run to its exit. Asserted after the fence; with the
         * fence removed CPU 1 can run it in the race window. If it ran,
         * nothing below touches it (no state, sentinel or migrate on a
         * task that may be running or already reaped). */
        never_ran = placed == 1 && t->switches == 0 &&
            __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0 &&
            t->state == TASK_READY;

        /* After the simulated steal, task is not in CPU 1's queue. */
        found_on_cpu1 = false;
        for (struct task *cur = rq1->head; cur; cur = cur->next) {
            if (cur == t) { found_on_cpu1 = true; break; }
        }

        if (!never_ran) {
            uart_printf("[reap_unrun] mig_stolen: ran before the migrate "
                        "(placed=%u switches=%llu state=%d)\n",
                        (unsigned)placed, (unsigned long long)t->switches,
                        (int)t->state);
        } else {
            /* Snapshot the target queue before migration. */
            struct task *rq3_head_before = rq3->head;
            uint32_t rq3_ready_before = rq3->ready_count;

            /* Set state to READY explicitly — scheduler_remove_task leaves
             * state unchanged, but sched_migrate_task's READY check is what
             * selects the branch under test. */
            t->state = TASK_READY;

            /* Preserve a sentinel in task->next so we can detect the bug:
             * the old code would overwrite task->next in
             * add_to_cpu_queue_locked when linking the task into CPU 3's
             * queue. The fix leaves it alone. */
            t->next = (struct task *)0xDEADBEEFCAFEBABEULL;

            ret = sched_migrate_task(t, 3);
            migrated_to = t->assigned_cpu;
            rq3_head_same = rq3->head == rq3_head_before;
            rq3_ready_same = rq3->ready_count == rq3_ready_before;
        }
        fenced = test_cpu_fence_end(flags);
    }
    bool sentinel_intact = never_ran &&
        t->next == (struct task *)0xDEADBEEFCAFEBABEULL;
    bool unrun = true;
    if (placed == UINT32_MAX ||
        (never_ran && !found_on_cpu1 && rq3_head_same && rq3_ready_same)) {
        /* Not queued anywhere and never ran: reclaim it (reap_unrun also
         * checks the slot is still this task). A double-queued task is
         * left where it is, as before, for CPU 3 to run; a task that ran
         * is left to the scheduler. */
        t->next = NULL;
        unrun = reap_unrun(t, UNRUN_ANY_CPU);
    }

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_EQUAL_UINT32(1, placed);
    TEST_ASSERT_TRUE_MESSAGE(never_ran, UNRUN_MSG);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_MESSAGE(!found_on_cpu1,
        "task should not appear in CPU 1's rq after remove");
    /* #1241 round 2: a READY task on no queue (in another mover's hands)
     * is not moved, and the call says so (1) instead of claiming success. */
    TEST_ASSERT_MESSAGE(ret == 1, "migrate of a task in transit returns 1 (not moved)");

    /* #1241: assigned_cpu is not rewritten for a task this call did not
     * move (it stays what the last enqueue set, CPU 1 here). */
    TEST_ASSERT_MESSAGE(migrated_to == 1,
        "task->assigned_cpu must not be rewritten for a task not on old_cpu's queue");

    /* Task must NOT be linked into CPU 3's queue — it was already "stolen"
     * and is logically somewhere else. If the fix regresses, the task is
     * now at rq3->head or ready_count has incremented. */
    TEST_ASSERT_MESSAGE(rq3_head_same,
        "CPU 3 rq head changed — task was double-queued");
    TEST_ASSERT_MESSAGE(rq3_ready_same,
        "CPU 3 ready_count changed — task was double-queued");

    /* task->next was not overwritten — sentinel intact. */
    TEST_ASSERT_MESSAGE(sentinel_intact,
        "task->next was clobbered — add_to_cpu_queue_locked ran unexpectedly");
}

/*
 * Companion test to test_migrate_stolen_task_no_double_queue: when
 * migration succeeds on a still-queued task, task->assigned_cpu
 * reflects the new target. Physical queue-move is NOT asserted here
 * — that observation is inherently racy on Pi 5 under cooperative
 * preemption (CPU 3 wakes, runs nop_entry → task_exit → task leaves
 * the queue before our walk) and the "stolen" branch test already
 * covers the queue-state invariant for its specific scenario. This
 * test's name is deliberately scoped to the assigned_cpu semantic.
 */
static void test_migrate_ready_task_updates_assigned_cpu(void)
{
    if (cpu_count < 4) {
        TEST_IGNORE_MESSAGE("Requires cpu_count >= 4 for CPU 1 / CPU 3 migration");
        return;
    }

    /* CPU 1 is idle and would run the task before the migrate (#1162).
     * Keep it busy with a higher-priority spinner until the migrate is done. */
    TEST_ASSERT_TRUE(migrate_hold_cpu1());

    struct task *t = task_create_with_priority("mig_ok", nop_entry, NULL,
                                               TASK_PRIORITY_NORMAL);
    TEST_ASSERT_NOT_NULL(t);
    struct sched_test_held held = sched_test_hold(t);

    /* Pin to CPU 1 so work-stealing thieves on CPU 2 / CPU 3
     * can't yank the task before we exercise the migrate path
     * (CPU_AFFINITY_ANY would race with a thief under
     * CONFIG_WORK_STEALING). */
    t->cpu_affinity = 1;
    scheduler_add_task_to_cpu(t, 1);
    TEST_ASSERT_EQUAL_UINT32(1, t->assigned_cpu);

    /* The migration's SEMANTIC effect is that task->assigned_cpu
     * becomes the target CPU. The prior version of this test also
     * walked CPU 1's and CPU 3's queues to observe physical link
     * state, but that observation is inherently racy on Pi 5
     * under cooperative preemption: as soon as CPU 1 or CPU 3 is
     * idle and sees a TASK_READY with matching affinity, it runs
     * nop_entry → task_exit → the task leaves the queue before
     * we can walk it. Assigned-cpu is the authoritative semantic
     * check; physical-queue walks are implementation-bound and
     * duplicate what test_migrate_stolen_task_no_double_queue
     * already covers for the "stolen" branch. */

    /* Relax affinity so the migrate call passes the target check. */
    t->cpu_affinity = 3;
    int ret = sched_migrate_task(t, 3);
    migrate_spin_release = true;
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_UINT32(3, t->assigned_cpu);

    /* CPU 3 may already have run and reaped it. */
    sched_test_release(held);
}

/*
 * Test: every CPU but CPU 0 can be isolated at once, and a task with
 * CPU_AFFINITY_ANY then goes to CPU 0, the only CPU left (#1272).
 *
 * All of CPUs 1 to cpu_count - 1 are isolated, not a fixed 1 to 3: with
 * six CPUs (Jetson) a fixed set left CPUs 4 and 5 eligible. The values the
 * test checks are read into locals and every piece of state it changed
 * (isolation, the masked IRQs, the queued task) is restored before the
 * first assertion. A failed Unity assertion returns from the test (#512),
 * so an assertion placed before the cleanup leaked all three into the rest
 * of the suite. test_isolation_test_left_state_clean, which runs next,
 * checks that nothing is left over.
 */
/* True when t is on rq's queue. Caller holds the other CPUs in a fence
 * with IRQs masked, so the list does not change under the walk. */
static bool multi_iso_on_queue(struct cpu_runqueue *rq, const struct task *t)
{
    for (struct task *cur = rq->head; cur; cur = cur->next) {
        if (cur == t) {
            return true;
        }
    }
    return false;
}

static void test_multiple_cores_isolated(void)
{
    uint32_t expected = 0;
    for (uint32_t cpu = 1; cpu < cpu_count && cpu < 32; cpu++) {
        sched_isolate_core(cpu);
        expected |= 1u << cpu;
    }
    uint32_t isolated = sched_get_isolated_cores();

    /* Task with CPU_AFFINITY_ANY should go to CPU 0 (only non-isolated).
     *
     * CPU fence (#1233). Isolation alone does not keep the task on CPU 0:
     * an isolated CPU does not start a steal, but one that was already
     * inside sched_try_steal() when it was isolated can still take it.
     * While such a thief holds the task (off CPU 0's queue, not yet queued
     * or run) it reads READY, switches 0, on_cpu 0, assigned_cpu 0, so
     * scheduler_remove_task() silently misses it and reap_unrun() alone
     * would free a task the thief holds (#1213 class). The fence's pinned
     * spinners run on the isolated CPUs too (as in
     * test_pinned_task_runs_on_isolated), and each CPU must be running its
     * spinner, so out of any steal, before the add. Inside the fence the
     * test also records whether the task is still on CPU 0's queue right
     * before the remove, and that the remove took it off (ready_count one
     * lower, task gone from the queue) (other CPUs held, so the walk is safe, as in
     * test_migrate_stolen_task_no_double_queue); if it is not, the task is
     * not reclaimed and the test fails. Race window 720 between the add
     * and the reads. */
    struct task *t = task_create_with_priority("multi", nop_entry, NULL, TASK_PRIORITY_NORMAL);
    unrun_note(t);
    uint32_t assigned = UINT32_MAX;
    bool on_rq0 = false;
    bool removed = false;
    uint32_t ready_before = 0;
    uint32_t ready_after = 0;
    bool unrun = true;
    irq_flags_t flags;
    bool fenced = t != NULL &&
        test_cpu_fence_begin("multi_iso", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        scheduler_add_task(t);
        TEST_RACE_WINDOW(RI_S6_MULTI_ISOLATED);
        assigned = t->assigned_cpu;
        struct cpu_runqueue *rq0 = sched_cpu_rq(0);
        on_rq0 = multi_iso_on_queue(rq0, t);
        ready_before = rq0->ready_count;
        scheduler_remove_task(t);
        ready_after = rq0->ready_count;
        /* The walk and the remove are two steps: also require that the
         * remove took the task off CPU 0's queue (one fewer ready, and
         * no longer on it), so a task taken between them is not
         * reclaimed either. */
        removed = ready_after + 1u == ready_before &&
                  !multi_iso_on_queue(rq0, t);
        fenced = test_cpu_fence_end(flags) && fenced;
    }
    if (t != NULL) {
        if ((!on_rq0 || !removed) && assigned != UINT32_MAX) {
            /* Not on CPU 0's queue at the remove, or the remove did not
             * take it off: a thief holds or ran it. Not the test's to
             * reclaim. */
            uart_printf("[reap_unrun] multi: not removed from CPU 0's queue "
                        "(on_rq0=%d ready %u->%u assigned_cpu=%u "
                        "switches=%llu state=%d); slot not touched\n",
                        (int)on_rq0, (unsigned)ready_before,
                        (unsigned)ready_after, (unsigned)assigned,
                        (unsigned long long)t->switches, (int)t->state);
            unrun = false;
        } else {
            unrun = reap_unrun(t, assigned == UINT32_MAX ? UNRUN_ANY_CPU : 0u);
        }
    }

    for (uint32_t cpu = 1; cpu < cpu_count && cpu < 32; cpu++) {
        sched_unisolate_core(cpu);
    }

    TEST_ASSERT_EQUAL_UINT32(expected, isolated);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(on_rq0, UNRUN_MSG);
    TEST_ASSERT_TRUE_MESSAGE(removed, UNRUN_MSG);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_EQUAL_UINT32(0, assigned);
}

/*
 * State a scheduler test must leave behind (#1272, #512): no CPU
 * isolated, local IRQs unmasked in the test task, and no task of the
 * given name still in the task table. Run right after a test that
 * isolates CPUs, masks IRQs or queues tasks, so a leak shows on that
 * test's own line instead of as unrelated failures further down.
 */
static bool sched_test_irqs_masked(void)
{
    irq_flags_t f = irq_save();
    irq_restore(f);
#if defined(PLATFORM_X86_64)
    return (f & 0x200u) == 0;           /* RFLAGS.IF clear */
#else
    return (f & 0x80u) != 0;            /* DAIF.I set */
#endif
}

static uint32_t sched_test_live_tasks_named(const char *name)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        struct task *t = task_slot(i);
        if (t != NULL && t->id != 0 && strcmp(t->name, name) == 0) {
            n++;
        }
    }
    return n;
}

static void assert_sched_state_clean(const char *task_name)
{
    TEST_ASSERT_EQUAL_HEX32(0, sched_get_isolated_cores());
    TEST_ASSERT_FALSE_MESSAGE(sched_test_irqs_masked(), "IRQs left masked");
    uint32_t live = sched_test_live_tasks_named(task_name);
    if (live != 0) {
        uart_printf("  %u task(s) named %s left in the task table\n", live, task_name);
    }
    TEST_ASSERT_MESSAGE(live == 0, "test task left in the task table");
}

static void test_isolation_test_left_state_clean(void)
{
    assert_sched_state_clean("multi");
}

static void test_round_robin_left_state_clean(void)
{
    assert_sched_state_clean("rr_test");
}

/* ============================================================================
 * Stress Tests: Scheduler Robustness
 * ============================================================================ */

/*
 * Starvation test tracking.
 * We track interleaved execution to verify:
 * 1. HIGH priority runs first (priority ordering works)
 * 2. LOW priority still completes (no starvation)
 */
#define STARV_ITERATIONS 5
static volatile int starv_order[STARV_ITERATIONS * 2];
static volatile int starv_index = 0;

/* Task records its ID each iteration */
static void starv_task_entry(void *arg)
{
    int id = (int)(uintptr_t)arg;  /* 1=LOW, 2=HIGH */

    for (int i = 0; i < STARV_ITERATIONS; i++) {
        irq_flags_t flags = spin_lock_irqsave(&test_lock);
        if (starv_index < STARV_ITERATIONS * 2) {
            starv_order[starv_index++] = id;
        }
        spin_unlock_irqrestore(&test_lock, flags);
        test_delay(1000);  /* Small delay between iterations */
    }

    task_exit();
}

/*
 * Test: Low-priority tasks are not starved
 *
 * Creates one LOW priority task and one HIGH priority task on same CPU.
 * Verifies:
 * 1. HIGH priority task runs first (correct priority ordering)
 * 2. Both tasks complete all iterations (no starvation)
 * 3. HIGH gets majority of early slots (priority is respected)
 *
 * Uses CPU 0 with IRQ protection and lowered test priority for determinism.
 */
static void test_no_starvation(void)
{
    /* Reset tracking */
    starv_index = 0;
    for (int i = 0; i < STARV_ITERATIONS * 2; i++) {
        starv_order[i] = 0;
    }

    /* Create tasks: LOW=1, HIGH=2 */
    struct task *low_task = task_create_with_priority("starv_low",
        starv_task_entry, (void *)1, TASK_PRIORITY_LOW);
    struct task *high_task = task_create_with_priority("starv_high",
        starv_task_entry, (void *)2, TASK_PRIORITY_HIGH);

    TEST_ASSERT_NOT_NULL(low_task);
    TEST_ASSERT_NOT_NULL(high_task);

    /* Pin to CPU 0: the test asserts HIGH runs first on the CPU 0
     * priority scheduler. Without pinning, a work-stealing idle CPU
     * can take LOW (FIFO) before CPU 0 wakes up and picks HIGH. */
    low_task->cpu_affinity = 0;
    high_task->cpu_affinity = 0;

    /* Add both tasks to CPU 0 atomically (HIGH should run first due to priority) */
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(low_task, 0);
    scheduler_add_task_to_cpu(high_task, 0);
    irq_restore(flags);

    /* Lower our priority below all test tasks so they can run */
    struct task *self = task_current();
    uint8_t saved_pri = self->effective_priority;
    self->priority = TASK_PRIORITY_IDLE;
    self->effective_priority = TASK_PRIORITY_IDLE;

    /* Wait for both to complete.
     * Wall-clock bound, 1 s: the old count of yields with a short delay
     * lasted milliseconds, and a yield can run other tasks for milliseconds
     * (C1 run 2), so 1 s is the floor for a wait not measured on its own. */
    {
        struct task *const ts[] = { low_task, high_task };
        (void)sched_wait_all_terminated("starvation", ts, 2, 10000, TEST_WAIT_S(1));
    }

    /* Restore our priority */
    self->priority = saved_pri;
    self->effective_priority = saved_pri;

    /* Verify both completed all iterations (no starvation) */
    int low_count = 0, high_count = 0;
    for (int i = 0; i < starv_index; i++) {
        if (starv_order[i] == 1) {
            low_count++;
        } else if (starv_order[i] == 2) {
            high_count++;
        }
    }
    TEST_ASSERT_EQUAL_INT(STARV_ITERATIONS, low_count);
    TEST_ASSERT_EQUAL_INT(STARV_ITERATIONS, high_count);

    /* Verify HIGH ran first (priority ordering works) */
    TEST_ASSERT_EQUAL_INT(2, starv_order[0]);

    /* Cleanup */
    task_destroy(high_task);
    task_destroy(low_task);
}

/*
 * Stress test with priority verification.
 * We use fewer tasks and put them all on one CPU to get deterministic ordering.
 */
#define STRESS_TASK_COUNT 5
static volatile int stress_order[STRESS_TASK_COUNT];
static volatile int stress_index = 0;
static volatile uint64_t stress_crit_switches;  /* CRITICAL's switch-ins at its record */

/* Task records its priority when it starts */
static void stress_order_task(void *arg)
{
    int priority = (int)(uintptr_t)arg;

    if (priority == TASK_PRIORITY_CRITICAL) {
        /* #1515: RACE_INJECT=ON holds the task here for two tick periods. */
        TEST_RACE_WINDOW(RI_S6_MIXED_PRIO);
    }

    irq_flags_t flags = spin_lock_irqsave(&test_lock);
    if (priority == TASK_PRIORITY_CRITICAL) {
        stress_crit_switches = task_current()->switches;
    }
    if (stress_index < STRESS_TASK_COUNT) {
        stress_order[stress_index++] = priority;
    }
    spin_unlock_irqrestore(&test_lock, flags);

    /* Small delay to ensure we don't exit before recording */
    test_delay(1000);

    task_exit();
}

/*
 * Test: Stress test with mixed priorities and deadlines
 *
 * Creates 5 tasks with different priorities on the same CPU.
 * Verifies they execute in priority order.
 * One LOW priority task has an urgent deadline and should be boosted.
 *
 * The boosted LOW and CRITICAL are then equals (7), and equals take turns:
 * a tick puts the running task behind its peer. CRITICAL is queued first, so
 * it is switched in first, but a tick between that switch-in and its record
 * lets LOW record first (#1515). The test accepts that order only if
 * CRITICAL had already had a turn, that is if it was switched in at least
 * twice by the time it records. LOW picked ahead of CRITICAL still fails,
 * unless ticks also interrupt both tasks.
 */
static void test_stress_mixed_priorities(void)
{
    /* Reset tracking */
    stress_index = 0;
    stress_crit_switches = 0;
    for (int i = 0; i < STRESS_TASK_COUNT; i++) {
        stress_order[i] = -1;
    }

    uint64_t now = slm_get_time_ns();

    /*
     * Create 5 tasks:
     * - IDLE (0)
     * - LOW (2) with urgent deadline -> should boost to CRITICAL (7)
     * - NORMAL (4)
     * - HIGH (6)
     * - CRITICAL (7)
     *
     * Expected order after deadline boost: CRITICAL, boosted-LOW, HIGH, NORMAL, IDLE
     * But since boosted-LOW becomes CRITICAL too, FIFO within same priority.
     * We add CRITICAL first, then boosted-LOW, so: CRITICAL(7), boosted(7), HIGH(6), NORMAL(4), IDLE(0)
     */
    struct task *t_idle = task_create_with_priority("st_idle",
        stress_order_task, (void *)0, TASK_PRIORITY_IDLE);
    struct task *t_low_dl = task_create_with_priority("st_low_dl",
        stress_order_task, (void *)2, TASK_PRIORITY_LOW);
    struct task *t_normal = task_create_with_priority("st_norm",
        stress_order_task, (void *)4, TASK_PRIORITY_NORMAL);
    struct task *t_high = task_create_with_priority("st_high",
        stress_order_task, (void *)6, TASK_PRIORITY_HIGH);
    struct task *t_crit = task_create_with_priority("st_crit",
        stress_order_task, (void *)7, TASK_PRIORITY_CRITICAL);

    TEST_ASSERT_NOT_NULL(t_idle);
    TEST_ASSERT_NOT_NULL(t_low_dl);
    TEST_ASSERT_NOT_NULL(t_normal);
    TEST_ASSERT_NOT_NULL(t_high);
    TEST_ASSERT_NOT_NULL(t_crit);

    /* Pin tasks to CPU 0. This test asserts strict priority ordering
     * on a single CPU's runqueue — if work-stealing is enabled and
     * the tasks have default CPU_AFFINITY_ANY, an idle CPU can pull
     * them off CPU 0's deque FIFO-style (oldest first), breaking
     * the priority-based expected order. Pinning removes the steal
     * path without changing what the test is asserting. */
    t_idle->cpu_affinity = 0;
    t_low_dl->cpu_affinity = 0;
    t_normal->cpu_affinity = 0;
    t_high->cpu_affinity = 0;
    t_crit->cpu_affinity = 0;

    /* Give t_low_dl an urgent deadline (5ms) - should boost to CRITICAL */
    task_set_deadline(t_low_dl, now + (5 * 1000000ULL));

    /* Add all tasks to CPU 0 atomically, in scrambled order.
     * Use CPU 0 (same as test) with IRQ protection for deterministic ordering. */
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(t_normal, 0);   /* NORMAL - should run 4th */
    scheduler_add_task_to_cpu(t_idle, 0);     /* IDLE - should run 5th */
    scheduler_add_task_to_cpu(t_crit, 0);     /* CRITICAL - should run 1st */
    scheduler_add_task_to_cpu(t_low_dl, 0);   /* LOW+deadline -> boosted, 2nd */
    scheduler_add_task_to_cpu(t_high, 0);     /* HIGH - should run 3rd */
    irq_restore(flags);

    /* Lower our priority below all test tasks so they can run */
    struct task *self = task_current();
    uint8_t saved_pri = self->effective_priority;
    self->priority = TASK_PRIORITY_IDLE;
    self->effective_priority = TASK_PRIORITY_IDLE;

    /* Wait for all to complete, yielding to let them run.
     * Wall-clock bound, 1 s: the old count of yields with a short delay
     * lasted milliseconds, and a yield can run other tasks for milliseconds
     * (C1 run 2), so 1 s is the floor for a wait not measured on its own. */
    {
        struct task *const ts[] = { t_idle, t_low_dl, t_normal, t_high, t_crit };
        (void)sched_wait_all_terminated("deadline_mixed", ts, 5, 10000, TEST_WAIT_S(1));
    }

    /* Restore our priority */
    self->priority = saved_pri;
    self->effective_priority = saved_pri;

    /* Verify all 5 tasks ran */
    TEST_ASSERT_EQUAL_INT(5, stress_index);

    /*
     * Verify priority ordering:
     * stress_order[0] should be CRITICAL (7)
     * stress_order[1] should be boosted LOW (effective 7, recorded as 2)
     *   (these two swapped if a tick ended CRITICAL's turn, see above)
     * stress_order[2] should be HIGH (6)
     * stress_order[3] should be NORMAL (4)
     * stress_order[4] should be IDLE (0)
     */
    if (stress_order[0] == 2 && stress_crit_switches >= 2) {
        TEST_ASSERT_EQUAL_INT(7, stress_order[1]);  /* CRITICAL, after its peer's turn */
    } else {
        TEST_ASSERT_EQUAL_INT(7, stress_order[0]);  /* CRITICAL first */
        TEST_ASSERT_EQUAL_INT(2, stress_order[1]);  /* Boosted LOW second (records base pri) */
    }
    TEST_ASSERT_EQUAL_INT(6, stress_order[2]);  /* HIGH third */
    TEST_ASSERT_EQUAL_INT(4, stress_order[3]);  /* NORMAL fourth */
    TEST_ASSERT_EQUAL_INT(0, stress_order[4]);  /* IDLE last */

    /* Cleanup */
    task_destroy(t_crit);
    task_destroy(t_low_dl);
    task_destroy(t_high);
    task_destroy(t_normal);
    task_destroy(t_idle);
}

/* ============================================================================
 * Latency and Benchmark Tests
 * ============================================================================ */

/* ============================================================================
 * task_exit race regression test (TEST-RACE-EXIT)
 *
 * Regression test for the race between task_exit() and timer-driven schedule().
 * Before the fix, the timer could fire between state=TERMINATED and
 * scheduler_remove_task(), finding a terminated task still in the run queue
 * and triggering a panic. The fix masks IRQs at the top of task_exit().
 *
 * This test runs on CPU 0 so it works on both QEMU and Pi 5.
 * ============================================================================ */

static volatile uint32_t rapid_exit_count;
static DEFINE_SPINLOCK(rapid_exit_lock);

static void rapid_exit_task(void *arg)
{
    (void)arg;
    /* Minimal work — exit immediately to maximize timer race window */
    irq_flags_t flags = spin_lock_irqsave(&rapid_exit_lock);
    rapid_exit_count++;
    spin_unlock_irqrestore(&rapid_exit_lock, flags);
    /* task_exit() is called automatically by task_entry_trampoline */
}

/* Poll condition for the rapid-exit wait; keeps the barrier the old loop
 * issued before each read of the state. */
static bool rapid_exit_done(void *ctx)
{
    struct task *t = ctx;
    smp_mb();
    return t->state == TASK_TERMINATED;
}

/*
 * Test: Rapidly create and destroy tasks on CPU 0 with timer running.
 * Exercises the task_exit/schedule race window. Before the IRQ mask fix,
 * this would panic under load (~1 in 50 iterations).
 */
static void test_rapid_task_exit_no_panic(void)
{
    rapid_exit_count = 0;
    #define RAPID_EXIT_ITERATIONS 50

    for (int i = 0; i < RAPID_EXIT_ITERATIONS; i++) {
        struct task *t = task_create("rapid", rapid_exit_task, NULL);
        TEST_ASSERT_NOT_NULL(t);
        /* Pin to CPU 0 — this tests the local task_exit race, not cross-CPU */
        scheduler_add_task_to_cpu(t, 0);

        /* Wait for task to complete, polling with yield to let the
         * scheduler run. Wall-clock bound: the old 200 yields lasted
         * 0.46 ms on Pi 5 with the NC axis (2.3 us per yield, C1 run 2);
         * 1 s, the floor in test_wait.h. */
        TEST_ASSERT_MESSAGE(test_wait_until("rapid_exit", rapid_exit_done, t,
                                            TEST_WAIT_S(1)) >= 0,
                            "Timeout waiting for rapid exit task");

        /* Give scheduler time to clean up zombie */
        yield();
    }

    TEST_ASSERT_EQUAL_UINT32(RAPID_EXIT_ITERATIONS, rapid_exit_count);
}

/* ============================================================================
 * Regression: task slot reuse while the exiting CPU is still switching out
 * of the slot (#1213)
 *
 * The sequence the #1213 slot trace recorded (first-fault traces in
 * docs/archive/lifecycle-gauntlet/run4-hw/c1/ on gauntlet-4-hw-pi5): a task
 * pinned to CPU 1 calls task_exit, which publishes TASK_TERMINATED and then
 * switches away; CPU 0 sees TERMINATED and task_destroy()s the slot while
 * CPU 1 is still in schedule() for it; CPU 1 then records the slot as its
 * rq->zombie and, from idle, reaps it with a second task_destroy() just as
 * CPU 0's next task_create() claims the same slot. The reaper's state check
 * still sees the old occupant's TERMINATED, so it clears the new task's id,
 * stack_base and stack_top mid-construction; task_create copies the
 * cleared stack_top into context.sp, and CPU 1 switches into a task whose
 * saved SP is 0. A second traced sequence ends in "task_exit: schedule
 * returned!": CPU 0 destroys the slot and builds the next task in it
 * before CPU 1 reaches switch_to, whose save half then writes the old
 * task's registers over the new task's context; the new task resumes in
 * the old task's task_exit.
 *
 * This test runs that loop as fast as it can: no yield between the wait
 * and the destroy, and the next create immediately after, so both the
 * destroy and the create land inside CPU 1's switch-out and zombie-reap
 * window as often as possible.
 *
 * Each task checks at entry that it is the task the loop just created
 * (task id, argument token) and that its SP is inside its own stack, so a
 * context or slot that was cleared or half written is reported rather
 * than run. A wedge or fault on CPU 1 shows as a wait timeout here (or a
 * fault/panic of the run).
 * ============================================================================ */

#define SLOT_REUSE_ITERS     3000
#define SLOT_REUSE_CPU       1
#define SLOT_REUSE_BUDGET_S  20

static volatile uint32_t slot_reuse_expect_id;
static volatile uint64_t slot_reuse_expect_tok;
static volatile uint32_t slot_reuse_ran;
static volatile uint32_t slot_reuse_bad;
static volatile uint32_t slot_reuse_bad_first;   /* iteration+1 of first bad */

static void slot_reuse_entry(void *arg)
{
    struct task *self = task_current();
    uint64_t sp;
#if defined(PLATFORM_X86_64)
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
#else
    __asm__ volatile("mov %0, sp" : "=r"(sp));
#endif
    uint32_t want_id = __atomic_load_n(&slot_reuse_expect_id, __ATOMIC_ACQUIRE);
    uint64_t want_tok = slot_reuse_expect_tok;
    bool ok = self && self->id == want_id && (uint64_t)(uintptr_t)arg == want_tok &&
              sp >= (uint64_t)(uintptr_t)self->stack_base &&
              sp <= (uint64_t)(uintptr_t)self->stack_top;
    if (!ok) {
        if (__atomic_fetch_add(&slot_reuse_bad, 1, __ATOMIC_RELAXED) == 0) {
            slot_reuse_bad_first = (uint32_t)want_tok;
        }
    }
    __atomic_fetch_add(&slot_reuse_ran, 1, __ATOMIC_RELEASE);
    /* task_entry_trampoline calls task_exit() on return. */
}

static void test_task_slot_reuse_under_switch(void)
{
    if (cpu_count <= SLOT_REUSE_CPU) {
        TEST_ASSERT(1);
        return;
    }

    slot_reuse_ran = 0;
    slot_reuse_bad = 0;
    slot_reuse_bad_first = 0;
    sched_isolate_core(SLOT_REUSE_CPU);

    struct task *prev_slot = NULL;
    uint32_t same_slot = 0;
    uint32_t timeouts = 0;
    uint32_t done = 0;
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    uint64_t budget = f * SLOT_REUSE_BUDGET_S;

    for (uint32_t i = 0; i < SLOT_REUSE_ITERS; i++) {
        if (timer_get_count() - t0 > budget) {
            break;
        }
        struct task *t = task_create_with_priority("slot_reuse",
            slot_reuse_entry, (void *)(uintptr_t)(i + 1), TASK_PRIORITY_HIGH);
        TEST_ASSERT_NOT_NULL(t);
        if (!t) {
            break;
        }
        if (t == prev_slot) {
            same_slot++;
        }
        prev_slot = t;
        t->cpu_affinity = SLOT_REUSE_CPU;
        slot_reuse_expect_tok = i + 1;
        __atomic_store_n(&slot_reuse_expect_id, t->id, __ATOMIC_RELEASE);
        SLOT_TRACE(ST_TEST, t, 0x401, i, 0);
        scheduler_add_task(t);

        /* Tight wait for TERMINATED (no yield), 1 s bound. */
        uint64_t w0 = timer_get_count();
        bool term = false;
        while (timer_get_count() - w0 < f) {
            if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
                term = true;
                break;
            }
        }
        if (!term) {
            timeouts++;
            uart_printf("  slot_reuse_stress: iteration %u: task id=%u state=%d "
                        "not TERMINATED after 1 s\n", i, t->id, (int)t->state);
            scheduler_terminate_task(t);
            task_destroy(t);
            break;
        }
        SLOT_TRACE(ST_TEST, t, 0x402, i, 0);
        task_destroy(t);
        done++;
    }

    sched_unisolate_core(SLOT_REUSE_CPU);

    uart_printf("  slot_reuse_stress: iterations=%u same_slot=%u ran=%u bad=%u "
                "first_bad_token=%u timeouts=%u\n",
                done, same_slot, slot_reuse_ran, slot_reuse_bad,
                slot_reuse_bad_first, timeouts);
    TEST_ASSERT_EQUAL_UINT32(0, timeouts);
    TEST_ASSERT_EQUAL_UINT32(0, slot_reuse_bad);
    TEST_ASSERT_EQUAL_UINT32(done, slot_reuse_ran);
}

/* ============================================================================
 * Regression #1229: preempt_disabled follows a task that resumes on another
 * CPU. Three tasks sleep 1 ms in a loop (blocking inside schedule()). When a
 * task resumes from schedule() on a new CPU, schedule() must clear the NEW
 * CPU's preempt_disabled, not the CPU it blocked on. Each task checks its own
 * CPU's flag after every wake-up. Before the fix the flag of the CPU it moved
 * to read 1 after the first migration, and that CPU stopped taking preemption
 * ticks (#1219 deadlock under WORK_STEALING).
 *
 * Workers:
 *   pdm_a, pdm_b  unpinned. The policy's placement and work stealing decide
 *                 where each wake-up lands; no affinity restricts them, but
 *                 in every capture so far they woke on CPUs other than 0
 *                 only (see the limits below). They are the only
 *                 workers that can resume after a steal. Whether they change
 *                 CPU at all depends on timing: in some boots every wake-up
 *                 of both lands on one CPU (#1263), so they do not carry the
 *                 coverage condition.
 *   pdm_c         makes every one of its wake-ups a cross-CPU resume: before
 *                 each sleep it sets its own affinity to the next of CPUs
 *                 1-3 with sched_set_task_affinity() (for a running task
 *                 that stores the field only), and scheduler_add_task()
 *                 places a woken task on its affinity CPU ahead of the
 *                 policy. A pinned task is never published to a steal deque,
 *                 so pdm_c covers wake-up placement only, on CPUs 1-3 only.
 *
 * The check: with IRQs masked, read cpu_id() and that CPU's flag. Masking
 * keeps the task on one CPU between the two reads; without it a preemption
 * and a steal in between would read another CPU's flag, which is 1 by
 * design while that CPU is inside schedule(). What the check sees: the flag
 * of the CPU the task is on, some time after it resumed there. What it
 * cannot see: a flag wrongly cleared on the CPU the task left (the other
 * half of #1229), and a wrong flag that another pass through schedule() on
 * the same CPU has already corrected before the task reads it.
 *
 * Further limits:
 *   - CPU 0 is not covered. pdm_c excludes it by construction, and in every
 *     capture taken for #1263 (Pi 5, Jetson UEFI-direct and the former
 *     kexec boot, QEMU; about 25,000 wake-ups of pdm_a and pdm_b) no
 *     unpinned wake-up landed on CPU 0. The flag check has never run on
 *     CPU 0.
 *   - A PI5_FIQ_TIMER build (default off) is meant to take the tick as an
 *     FIQ (on the shipped firmware it is still an IRQ, #1440); irq_save()
 *     masks it too since #1440, so the pair read is atomic there as well.
 *   - With fewer than 4 CPUs the test returns a pass without running (not
 *     an IGNORE), so a pass on such a machine says nothing.
 *
 * The run ends after PDM_C_WAKEUPS wake-ups of pdm_c (or 1 s), so the
 * unpinned workers get about that many resumes each per run. The coverage
 * condition is that pdm_c changed CPU; the printed per-worker lines show
 * whether the unpinned workers did, and on which CPUs they woke.
 *
 * History (#1263): the test used to have two unpinned workers only, relied
 * on the wake-up placement landing a task on a different CPU by itself, and
 * "migrated" the blocked task with sched_migrate_task(), which for a
 * BLOCKED task only rewrites assigned_cpu; the wake path does not read it.
 * With the per-CPU cache-line layout a woken task came back to its previous
 * CPU far more often (in 4 of 7 hardware boots 88 to 95% of the wake-ups of
 * both workers were on one CPU), failing the old coverage condition with
 * bad=0.
 * The migration loop is gone because it never steered a wake-up.
 * ============================================================================ */

#define PDM_WORKERS     3
#define PDM_PINNED      2       /* index of pdm_c */
#define PDM_C_WAKEUPS   10

/* One line per worker: only that worker writes its row while the test runs. */
struct pdm_worker {
    volatile uint32_t runs;             /* wake-ups */
    volatile uint32_t moved;            /* wake-ups on a CPU other than the last */
    volatile uint32_t bad;              /* wake-ups that read the flag nonzero */
    volatile uint32_t bad_cpu;          /* CPU of the first such read */
    volatile uint32_t cpus[MAX_CPUS];   /* wake-ups per CPU */
} __attribute__((aligned(64)));

static struct pdm_worker pdm_w[PDM_WORKERS];
static volatile uint32_t pdm_stop;

static void pdm_task(void *arg)
{
    uint32_t idx = (uint32_t)(uintptr_t)arg;
    struct pdm_worker *w = &pdm_w[idx];
    uint32_t last = cpu_id();
    struct task *self = task_current();
    while (!__atomic_load_n(&pdm_stop, __ATOMIC_ACQUIRE)) {
        if (idx == PDM_PINNED && self) {
            /* Steer the next wake-up to another CPU: 1 -> 2 -> 3 -> 1. */
            sched_set_task_affinity(self, (last % 3) + 1);
        }
        /* Block inside schedule(); the wake-up may put the task on another
         * CPU (always, for pdm_c), so schedule() returns there. */
        task_sleep_ms(1);

        /* Own CPU and its flag, read as a pair (see the comment above). */
        irq_flags_t fl = irq_save();
        uint32_t c = cpu_id();
        int pd = preempt_disabled[c].v;
        irq_restore(fl);

        if (c != last) {
            w->moved++;
            last = c;
        }
        if (pd != 0) {
            if (w->bad++ == 0) {
                w->bad_cpu = c;
            }
        }
        if (c < MAX_CPUS) {
            w->cpus[c]++;
        }
        w->runs++;
    }
}

static bool pdm_all_terminated(void *ctx)
{
    struct task **t = ctx;
    for (int i = 0; i < PDM_WORKERS; i++) {
        if (__atomic_load_n(&t[i]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
            return false;
        }
    }
    return true;
}

static void test_preempt_flag_follows_migrated_task(void)
{
    static const char *const names[PDM_WORKERS] = { "pdm_a", "pdm_b", "pdm_c" };

    if (cpu_count < 4) {
        TEST_ASSERT(1);
        return;
    }
    pdm_stop = 0;
    for (int i = 0; i < PDM_WORKERS; i++) {
        pdm_w[i].runs = 0;
        pdm_w[i].moved = 0;
        pdm_w[i].bad = 0;
        pdm_w[i].bad_cpu = 0;
        for (uint32_t c = 0; c < MAX_CPUS; c++) {
            pdm_w[i].cpus[c] = 0;
        }
    }

    struct task *t[PDM_WORKERS];
    for (int i = 0; i < PDM_WORKERS; i++) {
        t[i] = task_create(names[i], pdm_task, (void *)(uintptr_t)i);
        TEST_ASSERT_NOT_NULL(t[i]);
    }
    for (int i = 0; i < PDM_WORKERS; i++) {
        scheduler_add_task_to_cpu(t[i], 2);
    }

    /* For up to 1 s let the tasks sleep and resume; stop after
     * PDM_C_WAKEUPS wake-ups of pdm_c. */
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (timer_get_count() - t0 < f &&
           pdm_w[PDM_PINNED].runs < PDM_C_WAKEUPS) {
        yield();
    }

    __atomic_store_n(&pdm_stop, 1, __ATOMIC_RELEASE);
    long long w = test_wait_until("pdm_done", pdm_all_terminated, t,
                                  TEST_WAIT_S(1));

    uint32_t moved = 0;
    uint32_t bad = 0;
    for (int i = 0; i < PDM_WORKERS; i++) {
        moved += pdm_w[i].moved;
        bad += pdm_w[i].bad;
    }
    uart_printf("  pdm: moved=%u runs=%u/%u/%u bad=%u\n", moved,
                pdm_w[0].runs, pdm_w[1].runs, pdm_w[2].runs, bad);
    for (int i = 0; i < PDM_WORKERS; i++) {
        uart_printf("  %s: runs=%u moved=%u bad=%u", names[i],
                    pdm_w[i].runs, pdm_w[i].moved, pdm_w[i].bad);
        if (pdm_w[i].bad) {
            uart_printf(" (first on cpu %u)", pdm_w[i].bad_cpu);
        }
        uart_printf(" cpus=[");
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            if (c) {
                uart_printf(",");
            }
            uart_printf("%u", pdm_w[i].cpus[c]);
        }
        uart_printf("]\n");
    }
    if (w < 0) {
        for (int i = 0; i < PDM_WORKERS; i++) {
            if (t[i]->state != TASK_TERMINATED) {
                scheduler_terminate_task(t[i]);
            }
        }
    }
    for (int i = 0; i < PDM_WORKERS; i++) {
        task_destroy(t[i]);
    }

    TEST_ASSERT_TRUE(w >= 0);
    /* Coverage: pdm_c resumed on another CPU at least once. */
    TEST_ASSERT_TRUE(pdm_w[PDM_PINNED].moved > 0);
    TEST_ASSERT_EQUAL_UINT32(0, bad);
}

#if defined(CONFIG_RACE_INJECT)
/* ============================================================================
 * #1284 forcing (RACE_INJECT=ON test kernels only): the worker loop of
 * test_preempt_flag_follows_migrated_task under delay injection at the
 * candidate windows (pd_race_points.h), with load so that ticks switch and
 * tasks move.
 *
 * Two load designs (struct pdmf_cfg .mode):
 *
 * PDMF_MOVER (test_pdmf_unpinned_*, _masked_read_gap, the kernel-window
 * tests). Two spinners pinned to each of CPUs 1 and 2, so every tick there
 * switches between tasks. Before each sleep pdmf_a points its affinity at
 * CPU 1 and pdmf_b at CPU 2, so the wake-up queues it there; right after
 * waking it sets its affinity back to any CPU (for a running task that
 * stores the field only) and reads the flag at once, so the CPU id it reads
 * is 1 or 2 (the printed ab_cpus[] counts exactly that id, and only CPUs 1
 * and 2 appear in it). pdmf_c keeps the committed test's pinned rotation
 * over CPUs 1-3. The test task, on CPU 0, loops on yield() and moves
 * pdmf_a or pdmf_b to CPU 3 with sched_migrate_task() whenever it finds one
 * READY on CPU 1 or 2 with its affinity open: a worker requeued in its read
 * gap resumes on CPU 3 (the old test also moved workers with
 * sched_migrate_task()). The mover takes almost every such worker, so this
 * design produces mover migrations, not steals: about one steal per run
 * (printed steals[]), by CPU 3. It does not exercise stolen resumes.
 *
 * PDMF_STEAL (test_pdmf_steal, test_pdmf_steal_window). No mover and no
 * pinning of the workers. The kernel publishes a task for stealing only
 * when it is added to a run queue with its affinity open
 * (scheduler_add_task_to_cpu: a wake-up or a creation); a task requeued by
 * a tick is not published. So all three workers keep CPU_AFFINITY_ANY and
 * loop on task_sleep_ms(1) followed by a burst of masked reads
 * (cfg->burst_us): every wake-up goes through the policy's placement
 * (scheduler_add_task) and publishes the worker on the CPU it picks. One
 * spinner is pinned to each "home" CPU (1 and 2; 1, 2 and 3 when there are
 * 6 or more CPUs), which leaves the home CPUs' ready counts equal to the
 * idle CPUs' (the spinner is running, not queued), so the heuristic
 * policy's least-loaded choice falls on a busy home CPU for a share of the
 * wake-ups. Such a worker waits behind the spinner until that CPU's next
 * tick, and an idle CPU (CPU 3 on QEMU; CPUs 4 and 5 on Jetson; CPU 0
 * where the test task runs as a task) steals it first and resumes it. The
 * test task sleeps instead of yielding, so CPU 0 idles too. Before the
 * workers start, the steal counters are sampled over PDMF_BG_MS with the
 * spinners alone (bg_steals: steals of anything else). Printed per run:
 * each CPU's steal successes, its steals of a task whose on_cpu was still
 * 1 (oncpu_steals: taken while the CPU that last ran it was inside its
 * switch window switching it out; pd_race_points.h) and its switch_defer
 * count (a CPU that found the task it picked still on_cpu 1, after a steal
 * or a wake-up, defers its switch-in: ADR 0008), CPU changes between
 * consecutive reads, and the reads per CPU id. The mover design prints the
 * same counters.
 *
 * Two read shapes:
 *   PDMF_MASKED    the committed test's read (cpu_id() and the flag as a
 *                  pair with the tick masked);
 *   PDMF_UNPINNED  the read of the test as it was when #1284 was seen
 *                  (ae1399ba): cpu_id(), then the flag, with IRQs open.
 * RI_S1_PDM_READ_GAP sits between the two reads in both shapes (inside the
 * masked pair in PDMF_MASKED, where a delay can move nothing).
 *
 * Classification of a nonzero read (pdmf_classify). The task's switch
 * count (`switches`, incremented by schedule() when it picks the task as
 * next, before switch_to) is read before cpu_id() (sw0) and right after the
 * flag load (sw1); then, masked, the CPU it is on (now), that CPU's flag
 * (pd2) and the switch count again (sw2):
 *   fresh     sw1 == sw0: no switch-in between the two reads, so the task
 *             ran on CPU c throughout and read its own CPU's flag as
 *             nonzero outside the scheduler. A kernel defect.
 *   moved     sw1 != sw0, sw2 == sw1, now != c: switched between the two
 *             reads and not since, so at the flag load it was on `now`,
 *             not c: it read the flag of a CPU it had left, which is 1 by
 *             design while that CPU is inside schedule(). The test race.
 *   same_cpu  sw1 != sw0, sw2 == sw1, now == c: switched out between the
 *             reads and back on c before the flag load, then read c's flag
 *             as nonzero while running on c. A kernel defect.
 *   indet     sw2 != sw1: switched again between the flag load and the
 *             masked re-read, so the CPU at the flag load is not known.
 *   pd2       the masked re-read of the flag of the CPU the task is on is
 *             nonzero. A kernel defect.
 * Not distinguishable: a switch-in that lands between the flag load and the
 * sw1 load (two consecutive loads) makes a fresh read look moved or
 * same_cpu. What covers that case: a kernel defect that leaves a CPU's own
 * flag set outside schedule() is still set at the masked re-read, so it
 * shows as pd2 != 0 (asserted 0), and the masked shape (PDMF_MASKED, and the
 * steal design's masked reads) has no gap at all and asserts bad == 0.
 * Mutation M1 (#1229's clear reverted, S1 evidence) shows both: every bad
 * read there is fresh, and pd2 == bad. Every test asserts fresh == 0,
 * same_cpu == 0, pd2 == 0 and no unexpected witness report; the masked
 * shape and the steal design also assert no nonzero read at all. The
 * unpinned shape is expected to read moved flags under forcing; its count
 * is the reproduction of #1284's observation and is printed, not asserted.
 * ============================================================================ */

#include "race_inject.h"
#include "pd_race_points.h"
#include "pd_witness.h"

enum pdmf_shape { PDMF_MASKED, PDMF_UNPINNED };
enum pdmf_mode { PDMF_MOVER, PDMF_STEAL };

struct pdmf_point {
    uint32_t id;
    uint32_t delay_us;
};
/* Every point is armed on any CPU, without a count limit, for the run. */

struct pdmf_cfg {
    const char *name;
    enum pdmf_shape shape;
    enum pdmf_mode mode;
    uint32_t run_ms;
    uint32_t burst_us;                  /* PDMF_STEAL: reads per wake-up */
    uint32_t npts;
    struct pdmf_point pts[8];
};

struct pdmf_worker {
    volatile uint32_t runs;             /* wake-ups (bursts in PDMF_STEAL) */
    volatile uint32_t reads;
    volatile uint32_t moved;            /* CPU id changes between reads */
    volatile uint32_t bad;
    volatile uint32_t bad_fresh;
    volatile uint32_t bad_moved;
    volatile uint32_t bad_same_cpu;
    volatile uint32_t bad_indet;
    volatile uint32_t pd2_nonzero;
    volatile uint32_t bad_cpu;          /* id read before the flag, first bad */
    volatile uint32_t bad_cpu_now;      /* CPU at the re-read, first bad */
    volatile uint32_t cpus[MAX_CPUS];   /* reads per CPU id read */
} __attribute__((aligned(64)));

#define PDMF_SPINNERS_MAX   6           /* two on each home CPU */
#define PDMF_RUN_MS_DEFAULT 1000
#define PDMF_RUN_MS_STEAL   3000
#define PDMF_BG_MS          300         /* PDMF_STEAL: steals before the workers */

static struct pdmf_worker pdmf_w[PDM_WORKERS];
static volatile uint32_t pdmf_stop;
static volatile uint32_t pdmf_shape_sel;
static volatile uint32_t pdmf_nhome;    /* PDMF_STEAL: home CPUs are 1..nhome */
static volatile uint32_t pdmf_burst_us; /* PDMF_STEAL: cfg->burst_us */

static void pdmf_spin(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&pdmf_stop, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("yield" ::: "memory");
    }
}

/* Classify a nonzero read (see the block comment). c: the id read before
 * the flag; sw0/sw1: the switch count before cpu_id() and right after the
 * flag load. */
static void pdmf_classify(struct pdmf_worker *w, struct task *self,
                          uint32_t c, uint64_t sw0, uint64_t sw1)
{
    irq_flags_t fl = irq_save();
    uint32_t now = cpu_id();
    int pd2 = now < MAX_CPUS ? preempt_disabled[now].v : 0;
    uint64_t sw2 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
    irq_restore(fl);

    if (w->bad++ == 0) {
        w->bad_cpu = c;
        w->bad_cpu_now = now;
    }
    if (pd2 != 0) {
        w->pd2_nonzero++;
    }
    if (sw1 == sw0) {
        w->bad_fresh++;
    } else if (sw2 != sw1) {
        w->bad_indet++;
    } else if (now != c) {
        w->bad_moved++;
    } else {
        w->bad_same_cpu++;
    }
}

/* PDMF_MOVER worker: one read per wake-up, in the configured shape. */
static void pdmf_task(void *arg)
{
    uint32_t idx = (uint32_t)(uintptr_t)arg;
    struct pdmf_worker *w = &pdmf_w[idx];
    struct task *self = task_current();
    uint32_t last = cpu_id();
    bool unpinned = pdmf_shape_sel == PDMF_UNPINNED;
    while (!__atomic_load_n(&pdmf_stop, __ATOMIC_ACQUIRE)) {
        if (idx == PDM_PINNED) {
            sched_set_task_affinity(self, (last % 3) + 1);
        } else {
            sched_set_task_affinity(self, idx + 1);     /* a: 1, b: 2 */
        }
        task_sleep_ms(1);
        if (idx != PDM_PINNED) {
            sched_set_task_affinity(self, CPU_AFFINITY_ANY);
        }

        uint64_t sw0 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
        uint64_t sw1;
        uint32_t c;
        int pd;
        if (unpinned) {
            /* ae1399ba's read: nothing keeps the task on CPU c. */
            c = cpu_id();
            RACE_INJECT_POINT(RI_S1_PDM_READ_GAP);
            pd = preempt_disabled[c].v;
            sw1 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
        } else {
            irq_flags_t fl = irq_save();
            c = cpu_id();
            RACE_INJECT_POINT(RI_S1_PDM_READ_GAP);
            pd = preempt_disabled[c].v;
            sw1 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
            irq_restore(fl);
        }
        if (pd != 0) {
            pdmf_classify(w, self, c, sw0, sw1);
        }
        if (c != last) {
            w->moved++;
            last = c;
        }
        if (c < MAX_CPUS) {
            w->cpus[c]++;
        }
        w->reads++;
        w->runs++;
    }
}

/* PDMF_STEAL worker: unpinned; each wake-up publishes it on the CPU the
 * policy picks, then a burst of reads (in the configured shape) wherever
 * it resumed. */
static void pdmf_steal_task(void *arg)
{
    uint32_t idx = (uint32_t)(uintptr_t)arg;
    struct pdmf_worker *w = &pdmf_w[idx];
    struct task *self = task_current();
    uint64_t burst = timer_get_frequency() / 1000000u * pdmf_burst_us;
    bool unpinned = pdmf_shape_sel == PDMF_UNPINNED;
    uint32_t last = MAX_CPUS;
    while (!__atomic_load_n(&pdmf_stop, __ATOMIC_ACQUIRE)) {
        task_sleep_ms(1);

        uint64_t t0 = timer_get_count();
        while (timer_get_count() - t0 < burst &&
               !__atomic_load_n(&pdmf_stop, __ATOMIC_ACQUIRE)) {
            uint64_t sw0 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
            uint64_t sw1;
            uint32_t c;
            int pd;
            if (unpinned) {
                c = cpu_id();
                RACE_INJECT_POINT(RI_S1_PDM_READ_GAP);
                pd = preempt_disabled[c].v;
                sw1 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
            } else {
                irq_flags_t fl = irq_save();
                c = cpu_id();
                RACE_INJECT_POINT(RI_S1_PDM_READ_GAP);
                pd = preempt_disabled[c].v;
                sw1 = __atomic_load_n(&self->switches, __ATOMIC_RELAXED);
                irq_restore(fl);
            }
            if (pd != 0) {
                pdmf_classify(w, self, c, sw0, sw1);
            }
            if (last != MAX_CPUS && c != last) {
                w->moved++;
            }
            last = c;
            if (c < MAX_CPUS) {
                w->cpus[c]++;
            }
            w->reads++;
        }
        w->runs++;
    }
}

static bool pdmf_all_terminated(void *ctx)
{
    struct task **t = ctx;
    for (int i = 0; i < PDM_WORKERS + PDMF_SPINNERS_MAX; i++) {
        if (t[i] && __atomic_load_n(&t[i]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
            return false;
        }
    }
    return true;
}

static void pdmf_print_cpus(const char *label, const uint32_t *v)
{
    uart_printf(" %s=[", label);
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        uart_printf("%s%u", c ? "," : "", v[c]);
    }
    uart_printf("]");
}

static void pdmf_run(const struct pdmf_cfg *cfg)
{
    static const char *const names[PDM_WORKERS] = { "pdmf_a", "pdmf_b", "pdmf_c" };
    bool steal = cfg->mode == PDMF_STEAL;

    if (cpu_count < 4) {
        TEST_ASSERT(1);
        return;
    }
#if defined(CONFIG_PD_WITNESS)
    uint64_t pdw0 = pd_witness_unexpected();
#endif
    pdmf_stop = 0;
    pdmf_shape_sel = cfg->shape;
    pdmf_nhome = (steal && cpu_count >= 6) ? 3u : 2u;
    pdmf_burst_us = cfg->burst_us;
    for (int i = 0; i < PDM_WORKERS; i++) {
        pdmf_w[i] = (struct pdmf_worker){ 0 };
    }

    struct task *t[PDM_WORKERS + PDMF_SPINNERS_MAX] = { 0 };
    /* Mover: two spinners on each of CPUs 1 and 2. Steal: one on each home
     * CPU (see the block comment). */
    uint32_t nspin = steal ? pdmf_nhome : 4u;
    for (uint32_t i = 0; i < nspin; i++) {
        uint32_t cpu = steal ? i + 1u : i / 2u + 1u;
        t[PDM_WORKERS + i] = task_create("pdmf_spin", pdmf_spin, NULL);
        TEST_ASSERT_NOT_NULL(t[PDM_WORKERS + i]);
        t[PDM_WORKERS + i]->cpu_affinity = cpu;
        scheduler_add_task_to_cpu(t[PDM_WORKERS + i], cpu);
    }
    uint32_t bg_steals = 0;
    if (steal) {
        uint32_t b0 = 0;
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            b0 += sched_diag[c].steal_successes;
        }
        task_sleep_ms(PDMF_BG_MS);
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            bg_steals += sched_diag[c].steal_successes;
        }
        bg_steals -= b0;
    }
    for (uint32_t p = 0; p < cfg->npts; p++) {
        race_inject_arm(cfg->pts[p].id, cfg->pts[p].delay_us, 0xFFFFFFFFu,
                        RACE_INJECT_ANY_CPU);
    }
    for (int i = 0; i < PDM_WORKERS; i++) {
        t[i] = task_create(names[i], steal ? pdmf_steal_task : pdmf_task,
                           (void *)(uintptr_t)i);
        TEST_ASSERT_NOT_NULL(t[i]);
    }
    for (int i = 0; i < PDM_WORKERS; i++) {
        scheduler_add_task_to_cpu(t[i], 2);
    }

    uint32_t steals[MAX_CPUS] = { 0 };
    uint32_t defers[MAX_CPUS] = { 0 };
    uint32_t oncpu[MAX_CPUS] = { 0 };
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        steals[c] = sched_diag[c].steal_successes;
        defers[c] = sched_diag[c].switch_defer;
        oncpu[c] = pd_ri_steal_oncpu[c];
    }
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    uint32_t migrations = 0;
    while (timer_get_count() - t0 < f / 1000u * cfg->run_ms) {
        if (steal) {
            task_sleep_ms(2);   /* CPU 0 idles and may steal */
            continue;
        }
        /* Mover: an unpinned worker found READY on CPU 1 or 2 (requeued
         * by a tick there, or woken and not yet run) is moved to CPU 3
         * with sched_migrate_task(), the production move of a READY task
         * (task_set_affinity, the Lua binding). It resumes on CPU 3. */
        for (int i = 0; i < PDM_PINNED; i++) {
            uint32_t from = t[i]->assigned_cpu;
            if (__atomic_load_n(&t[i]->state, __ATOMIC_ACQUIRE) == TASK_READY &&
                (from == 1 || from == 2) && t[i]->cpu_affinity == CPU_AFFINITY_ANY &&
                sched_migrate_task(t[i], 3) == 0) {
                migrations++;
            }
        }
        yield();
    }
    __atomic_store_n(&pdmf_stop, 1, __ATOMIC_RELEASE);
    for (uint32_t p = 0; p < cfg->npts; p++) {
        race_inject_disarm(cfg->pts[p].id);
    }
    long long w = test_wait_until("pdmf_done", pdmf_all_terminated, t,
                                  TEST_WAIT_S(2));
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        steals[c] = sched_diag[c].steal_successes - steals[c];
        defers[c] = sched_diag[c].switch_defer - defers[c];
        oncpu[c] = pd_ri_steal_oncpu[c] - oncpu[c];
    }

    struct pdmf_worker s = { 0 };
    uint32_t ab[MAX_CPUS] = { 0 };
    uint32_t all[MAX_CPUS] = { 0 };
    uint32_t thief_reads = 0;
    for (int i = 0; i < PDM_WORKERS; i++) {
        const struct pdmf_worker *x = &pdmf_w[i];
        s.runs += x->runs;
        s.reads += x->reads;
        s.moved += x->moved;
        s.bad += x->bad;
        s.bad_fresh += x->bad_fresh;
        s.bad_moved += x->bad_moved;
        s.bad_same_cpu += x->bad_same_cpu;
        s.bad_indet += x->bad_indet;
        s.pd2_nonzero += x->pd2_nonzero;
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            all[c] += x->cpus[c];
            if (i != PDM_PINNED) {
                ab[c] += x->cpus[c];
            }
            if (steal && (c == 0 || c > pdmf_nhome)) {
                thief_reads += x->cpus[c];
            }
        }
    }
    uart_printf("  pdmf %s: shape=%s mode=%s runs=%u reads=%u moved=%u bad=%u "
                "fresh=%u bad_moved=%u same_cpu=%u indet=%u pd2=%u",
                cfg->name, cfg->shape == PDMF_UNPINNED ? "unpinned" : "masked",
                steal ? "steal" : "mover", s.runs, s.reads, s.moved, s.bad,
                s.bad_fresh, s.bad_moved, s.bad_same_cpu, s.bad_indet,
                s.pd2_nonzero);
    for (uint32_t p = 0; p < cfg->npts; p++) {
        uart_printf(" ri%u=%u/%u", cfg->pts[p].id,
                    race_inject_delays(cfg->pts[p].id),
                    race_inject_hits(cfg->pts[p].id));
    }
    uart_printf(" migrations=%u", migrations);
    pdmf_print_cpus("steals", steals);
    pdmf_print_cpus("defer", defers);
    pdmf_print_cpus("oncpu_steals", oncpu);
    if (steal) {
        uart_printf(" bg_steals=%u thief_reads=%u", bg_steals, thief_reads);
        pdmf_print_cpus("cpus", all);
    } else {
        pdmf_print_cpus("ab_cpus", ab);
    }
    for (int i = 0; i < PDM_WORKERS; i++) {
        if (pdmf_w[i].bad) {
            uart_printf(" %s:first(c=%u,now=%u)", names[i],
                        pdmf_w[i].bad_cpu, pdmf_w[i].bad_cpu_now);
        }
    }
    uart_printf("\n");

    if (w < 0) {
        for (int i = 0; i < PDM_WORKERS + PDMF_SPINNERS_MAX; i++) {
            if (t[i] && t[i]->state != TASK_TERMINATED) {
                scheduler_terminate_task(t[i]);
            }
        }
    }
    for (int i = 0; i < PDM_WORKERS + PDMF_SPINNERS_MAX; i++) {
        if (t[i]) {
            task_destroy(t[i]);
        }
    }

    TEST_ASSERT_TRUE(w >= 0);
    TEST_ASSERT_EQUAL_UINT32(0, s.bad_fresh);
    TEST_ASSERT_EQUAL_UINT32(0, s.bad_same_cpu);
    TEST_ASSERT_EQUAL_UINT32(0, s.pd2_nonzero);
    if (cfg->shape == PDMF_MASKED) {
        TEST_ASSERT_EQUAL_UINT32(0, s.bad);
    }
#if defined(CONFIG_PD_WITNESS)
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)(pd_witness_unexpected() - pdw0));
#endif
#if CONFIG_WORK_STEALING     /* config.h defines it as 0 when off */
    if (steal) {
        /* Coverage, not correctness: the run stole tasks (the workers are
         * the only unpinned tasks it creates; bg_steals shows the rest)
         * and the workers read on a thief CPU. */
        uint32_t nst = 0;
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            nst += steals[c];
        }
        TEST_ASSERT_TRUE(nst > 0);
        TEST_ASSERT_TRUE(thief_reads > 0);
    }
#else
    if (steal) {
        /* The reads were checked above, but nothing can be stolen, so the
         * steal points never fire: report an IGNORE, not a pass. */
        TEST_IGNORE_MESSAGE("no work stealing in this build");
    }
#endif
}

/* The old (unpinned) read, unforced: the natural rate under the same load. */
static void test_pdmf_unpinned_natural(void)
{
    static const struct pdmf_cfg c = { "unpinned_natural", PDMF_UNPINNED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 0, { { 0, 0 } } };
    pdmf_run(&c);
}

/* The old read with the gap held open across ticks (12 ms) and every
 * switch window held 4 ms: the #1284 reproduction. */
static void test_pdmf_unpinned_read_gap(void)
{
    static const struct pdmf_cfg c = {
        "unpinned_read_gap", PDMF_UNPINNED, PDMF_MOVER, PDMF_RUN_MS_DEFAULT, 0, 2,
        { { RI_S1_PDM_READ_GAP, 12000 }, { RI_S1_WINDOW, 4000 } } };
    pdmf_run(&c);
}

/* The same forcing on the committed (masked) read. */
static void test_pdmf_masked_read_gap(void)
{
    static const struct pdmf_cfg c = {
        "masked_read_gap", PDMF_MASKED, PDMF_MOVER, PDMF_RUN_MS_DEFAULT, 0, 2,
        { { RI_S1_PDM_READ_GAP, 12000 }, { RI_S1_WINDOW, 4000 } } };
    pdmf_run(&c);
}

/* Kernel windows, masked read (witness and the worker read both armed). */
static void test_pdmf_resume(void)
{
    static const struct pdmf_cfg c = { "resume", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 1, { { RI_S1_RESUME, 300 } } };
    pdmf_run(&c);
}

static void test_pdmf_clear(void)
{
    static const struct pdmf_cfg c = { "clear", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 1, { { RI_S1_CLEAR, 300 } } };
    pdmf_run(&c);
}

/* The switch window held open (2 ms) and thieves delayed between the
 * victim's flag check and its deque, under the mover design. That design
 * yields about one steal per run (the mover takes the requeued workers
 * first), so this test covers the held window with migrations, not steals
 * in the window; test_pdmf_steal_window does that. */
static void test_pdmf_window_steal(void)
{
    static const struct pdmf_cfg c = { "window_steal", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 2,
                                       { { RI_S1_WINDOW, 2000 },
                                         { RI_S1_STEAL_AFTER_PD, 300 } } };
    pdmf_run(&c);
}

/* resched_trampoline (SECONDARY_PREEMPT builds; elsewhere 0 hits). */
static void test_pdmf_tramp(void)
{
    static const struct pdmf_cfg c = { "tramp", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 2,
                                       { { RI_S1_TRAMP_BEFORE, 300 },
                                         { RI_S1_TRAMP_AFTER, 300 } } };
    pdmf_run(&c);
}

static void test_pdmf_first_run(void)
{
    static const struct pdmf_cfg c = { "first_run", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 1, { { RI_S1_FIRST_RUN, 300 } } };
    pdmf_run(&c);
}

static void test_pdmf_early_ret(void)
{
    static const struct pdmf_cfg c = { "early_ret", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 1, { { RI_S1_EARLY_RETURN, 300 } } };
    pdmf_run(&c);
}

/* Every kernel window at once, and the read gap, on the masked read. */
static void test_pdmf_all(void)
{
    static const struct pdmf_cfg c = { "all", PDMF_MASKED, PDMF_MOVER,
                                       PDMF_RUN_MS_DEFAULT, 0, 8,
                                       { { RI_S1_RESUME, 200 }, { RI_S1_CLEAR, 200 },
                                         { RI_S1_WINDOW, 1000 }, { RI_S1_TRAMP_BEFORE, 200 },
                                         { RI_S1_TRAMP_AFTER, 200 }, { RI_S1_FIRST_RUN, 200 },
                                         { RI_S1_EARLY_RETURN, 200 },
                                         { RI_S1_STEAL_AFTER_PD, 200 } } };
    pdmf_run(&c);
}

/* Steal design, unforced: workers stolen from loaded home CPUs by idle
 * thieves, masked reads on the thief. */
static void test_pdmf_steal(void)
{
    static const struct pdmf_cfg c = { "steal", PDMF_MASKED, PDMF_STEAL,
                                       PDMF_RUN_MS_STEAL, 2000, 0, { { 0, 0 } } };
    pdmf_run(&c);
}

/* Steal design with the steal forced into the victim's switch window: the
 * thief is delayed 3 ms after it reads the victim's flag as 0 (RI 209), so
 * the victim can requeue the worker (still published from its wake-up)
 * and enter its window meanwhile, or the worker can switch out and be
 * woken onto the victim while its previous CPU is still in that window;
 * the window is held 2 ms (RI 202) and the resume and clear 200 us (RI 200,
 * 201). The thief then takes the worker while the CPU that ran it is still
 * switching it out (on_cpu 1: oncpu_steals[] of the thief) and defers the
 * switch-in until that CPU releases it. */
static void test_pdmf_steal_window(void)
{
    static const struct pdmf_cfg c = { "steal_window", PDMF_MASKED, PDMF_STEAL,
                                       PDMF_RUN_MS_STEAL, 2000, 4,
                                       { { RI_S1_STEAL_AFTER_PD, 3000 },
                                         { RI_S1_WINDOW, 2000 },
                                         { RI_S1_RESUME, 200 },
                                         { RI_S1_CLEAR, 200 } } };
    pdmf_run(&c);
}

/* The same forcing as test_pdmf_steal_window with the old (unpinned) read
 * and its gap held 3 ms (RI 206) inside every read of the burst: a worker
 * preempted in the gap is requeued on the CPU it read and can be stolen
 * before its flag read, the #1284 shape through a real steal. Its moved
 * reads are printed, not asserted; fresh, same_cpu and pd2 must stay 0 and
 * the witness silent. */
static void test_pdmf_steal_unpinned(void)
{
    static const struct pdmf_cfg c = { "steal_unpinned", PDMF_UNPINNED, PDMF_STEAL,
                                       PDMF_RUN_MS_STEAL, 2000, 5,
                                       { { RI_S1_PDM_READ_GAP, 3000 },
                                         { RI_S1_STEAL_AFTER_PD, 3000 },
                                         { RI_S1_WINDOW, 2000 },
                                         { RI_S1_RESUME, 200 },
                                         { RI_S1_CLEAR, 200 } } };
    pdmf_run(&c);
}
#endif /* CONFIG_RACE_INJECT */

/* ============================================================================
 * R3 (#1234, #1238): a task made runnable on another CPU while the CPU it
 * last ran on is still switching out of it.
 *
 * Two phases, 300 ms each, the same checks:
 *  - "migrate": schedule() puts a running task back on its run queue as
 *    READY under rq_lock and drops the lock before switch_to() has saved
 *    the task's context. Workers (unpinned) loop on yield(); one mover per
 *    CPU (pinned) looks for a worker that is READY while its on_cpu is
 *    still set, migrates it to its own CPU with sched_migrate_task() and
 *    yields at once, so its CPU switches the worker in while the worker's
 *    previous CPU may still be inside its switch window.
 *  - "wake": workers block in task_sleep_ms(); one waker per CPU looks for
 *    a worker that is BLOCKED while its on_cpu is still set (it has set
 *    TASK_BLOCKED but not finished switching out), points its affinity at
 *    its own CPU, wakes it with task_sleep_wake() (which queues it there)
 *    and yields at once. Wake placement on another CPU is the same window
 *    reached through the wake path (task_wake_sleepers, ipc wake_one).
 * Reading on_cpu only aims the movers; nothing in the kernel changes.
 *
 * Checks, per worker:
 *  - generation: before each yield or sleep the worker stamps its private
 *    counter (kept in a callee-saved register) into swo_gen[i]; after it
 *    resumes it compares the two. A context restored from a save older
 *    than the last stamp resumes with an old counter (restored before its
 *    save completed);
 *  - two CPUs: the worker marks itself in swo_in[i] (cpu + 1) with an
 *    atomic exchange while it runs test code and clears it before it
 *    yields; a nonzero previous value means another CPU runs it too.
 * With SWITCH_CHECK=ON the kernel also checks every switch-in (saved
 * generation vs restored generation, and a per-slot owner), and those
 * counters must not move during the test.
 * ============================================================================ */

#define SWO_WORKERS_PER_CPU 2
#define SWO_MAX_CPUS        8
#define SWO_MAX_WORKERS     (SWO_WORKERS_PER_CPU * SWO_MAX_CPUS)
#define SWO_RUN_MS          300
#define SWO_MODE_MIGRATE    0
#define SWO_MODE_WAKE       1

static volatile uint32_t swo_mode;
static volatile uint32_t swo_stop;          /* workers */
static volatile uint32_t swo_stop_movers;
static volatile uint32_t swo_bad_gen;
static volatile uint32_t swo_bad_dual;
static volatile uint32_t swo_first_kind;     /* 1 gen, 2 two CPUs */
static volatile uint32_t swo_first_worker;
static volatile uint32_t swo_first_cpu;
static volatile uint64_t swo_first_have;
static volatile uint64_t swo_first_want;
static volatile uint64_t swo_gen[SWO_MAX_WORKERS];
static volatile uint32_t swo_in[SWO_MAX_WORKERS];
static volatile uint32_t swo_runs[SWO_MAX_WORKERS];
static volatile uint32_t swo_moves;
static volatile uint32_t swo_move_fail;
static struct task *volatile swo_task[SWO_MAX_WORKERS];
static volatile uint32_t swo_nworkers;

static void swo_note(uint32_t kind, uint32_t i, uint64_t have, uint64_t want)
{
    uint32_t zero = 0;
    if (__atomic_compare_exchange_n(&swo_first_kind, &zero, kind, false,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        swo_first_worker = i;
        swo_first_cpu = cpu_id();
        swo_first_have = have;
        swo_first_want = want;
    }
}

static void swo_worker(void *arg)
{
    uint32_t i = (uint32_t)(uintptr_t)arg;
    uint32_t mode = swo_mode;
    uint64_t local = 0;     /* lives across yield() in a callee-saved register */
    while (!__atomic_load_n(&swo_stop, __ATOMIC_ACQUIRE)) {
        uint32_t me = cpu_id() + 1;
        uint32_t other = __atomic_exchange_n(&swo_in[i], me, __ATOMIC_ACQ_REL);
        if (other != 0) {
            __atomic_fetch_add(&swo_bad_dual, 1, __ATOMIC_RELAXED);
            swo_note(2, i, other, me);
        }
        uint64_t stamped = __atomic_load_n(&swo_gen[i], __ATOMIC_ACQUIRE);
        if (stamped != local) {
            __atomic_fetch_add(&swo_bad_gen, 1, __ATOMIC_RELAXED);
            swo_note(1, i, local, stamped);
            local = stamped;   /* resynchronise so one event counts once */
        }
        local++;
        __atomic_store_n(&swo_gen[i], local, __ATOMIC_RELEASE);
        __atomic_fetch_add(&swo_runs[i], 1, __ATOMIC_RELAXED);
        uint32_t mine = me;
        (void)__atomic_compare_exchange_n(&swo_in[i], &mine, 0, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        if (mode == SWO_MODE_WAKE) {
            /* A waker pinned us to its CPU to wake us there; unpin
             * (running, so this only sets the field). */
            (void)sched_set_task_affinity(task_current(), CPU_AFFINITY_ANY);
            task_sleep_ms(60000);   /* woken by a waker or at the end */
        } else {
            yield();
        }
    }
}

static void swo_mover(void *arg)
{
    uint32_t me = (uint32_t)(uintptr_t)arg;
    uint32_t mode = swo_mode;
    uint32_t start = me;
    uint32_t idle_scans = 0;
    while (!__atomic_load_n(&swo_stop_movers, __ATOMIC_ACQUIRE)) {
        uint32_t n = swo_nworkers;
        bool moved = false;
        for (uint32_t k = 0; k < n && !moved; k++) {
            uint32_t i = (start + k) % n;
            struct task *t = swo_task[i];
            uint32_t want = mode == SWO_MODE_WAKE ? TASK_BLOCKED : TASK_READY;
            uint32_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
            if (mode == SWO_MODE_WAKE && st == TASK_BLOCKED &&
                !__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE)) {
                /* Fully switched out: wake it wherever placement puts
                 * it, only to keep the workers cycling (not counted). */
                task_sleep_wake(t);
                continue;
            }
            /* Aim at the window: on_cpu still set means the CPU that ran
             * the worker has not finished switching out of it, and (for
             * a requeued READY task) no CPU names it as current any more,
             * so its CPU is switching away from it rather than keeping
             * it. */
            uint32_t on = t->assigned_cpu;
            if (st != want || !__atomic_load_n(&t->on_cpu, __ATOMIC_RELAXED) ||
                on == me ||
                (mode == SWO_MODE_MIGRATE && on < cpu_count &&
                 task_current_on_cpu(on) == t)) {
                continue;
            }
            int rc;
            if (mode == SWO_MODE_WAKE) {
                rc = sched_set_task_affinity(t, me);
                if (rc == 0) {
                    task_sleep_wake(t);
                }
            } else {
                rc = sched_migrate_task(t, me);
            }
            if (rc == 0) {
                __atomic_fetch_add(&swo_moves, 1, __ATOMIC_RELAXED);
                moved = true;
            } else {
                __atomic_fetch_add(&swo_move_fail, 1, __ATOMIC_RELAXED);
            }
            start = i + 1;
        }
        /* Switch the moved worker in on this CPU at once (it is ahead of
         * this mover in the queue at equal priority). Without a move keep
         * scanning for a short while before yielding, so a window is seen
         * while it is open. */
        if (moved || ++idle_scans >= 64) {
            idle_scans = 0;
            yield();
        }
    }
}

static bool swo_all_terminated(void *ctx)
{
    struct task **t = ctx;
    for (uint32_t i = 0; t[i]; i++) {
        if (__atomic_load_n(&t[i]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
            return false;
        }
    }
    return true;
}

#if defined(CONFIG_SWO_DIAG)
/* Print the #1512 slot records [from, to): a task on the sleep queue at
 * exit or at slot reuse (task_slot_diag_*). Used by the R3 phases and the
 * forced slot-reuse test. */
static void slot_diag_print(uint32_t from, uint32_t to)
{
    struct task_slot_diag_record r;
    uint64_t per_us = timer_get_frequency() / 1000000;
    for (uint32_t n = from; n < to; n++) {
        if (task_slot_diag_get(n, &r)) {
            uart_printf("[S4-slot] %s: slot %u id=%u '%s' cpu %u t=%lu us: on the sleep queue\n",
                        r.kind == TASK_SLOT_DIAG_EXIT ? "task_exit" : "task_create (reuse)",
                        r.slot, r.id, r.name, r.cpu,
                        (unsigned long)(per_us ? r.when / per_us : 0));
        } else {
            uart_printf("[S4-slot] record %u overwritten\n", n);
        }
    }
}
#endif

/* One phase; returns false if its tasks did not all finish, or (SWO_DIAG)
 * if a task was on the sleep queue at exit or slot reuse during it. */
static bool swo_phase(uint32_t mode)
{
#if defined(CONFIG_SWO_DIAG)
    uint32_t slot_d0 = task_slot_diag_count();   /* #1512 */
#endif
    uint32_t ncpu = cpu_count < SWO_MAX_CPUS ? cpu_count : SWO_MAX_CPUS;
    uint32_t nw = ncpu * SWO_WORKERS_PER_CPU;
    struct task *all[SWO_MAX_WORKERS + SWO_MAX_CPUS + 1];
    uint32_t nall = 0;

    swo_mode = mode;
    swo_stop = 0;
    swo_stop_movers = 0;
    swo_bad_gen = swo_bad_dual = 0;
    swo_first_kind = 0;
    swo_moves = swo_move_fail = 0;
    swo_nworkers = 0;
    for (uint32_t i = 0; i < SWO_MAX_WORKERS; i++) {
        swo_gen[i] = 0;
        swo_in[i] = 0;
        swo_runs[i] = 0;
        swo_task[i] = NULL;
    }
#if defined(CONFIG_SWITCH_CHECK)
    struct switch_check_stats sc0, sc1;
    switch_check_snapshot(&sc0);
#endif

    /* Create every task before any runs, so a mover never sees a NULL. */
    for (uint32_t i = 0; i < nw; i++) {
        struct task *t = task_create("swo_w", swo_worker, (void *)(uintptr_t)i);
        if (!t) {
            uart_printf("  swo: task_create failed (worker %u)\n", i);
            return false;   /* tasks created so far never ran; leaked */
        }
        swo_task[i] = t;
        all[nall++] = t;
    }
    swo_nworkers = nw;
    for (uint32_t c = 0; c < ncpu; c++) {
        struct task *m = task_create("swo_m", swo_mover, (void *)(uintptr_t)c);
        if (!m) {
            uart_printf("  swo: task_create failed (mover %u)\n", c);
            return false;
        }
        m->cpu_affinity = c;
        all[nall++] = m;
    }
    all[nall] = NULL;
    for (uint32_t i = 0; i < nw; i++) {
        scheduler_add_task_to_cpu(swo_task[i], i % ncpu);
    }
    for (uint32_t k = nw; k < nall; k++) {
        scheduler_add_task_to_cpu(all[k], all[k]->cpu_affinity);
    }

    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (timer_get_count() - t0 < (f / 1000) * SWO_RUN_MS) {
        yield();
    }
    /* Movers first, so none touches a worker that has exited. */
    __atomic_store_n(&swo_stop_movers, 1, __ATOMIC_RELEASE);
    long long wm = test_wait_until("swo_movers", swo_all_terminated, &all[nw],
                                   TEST_WAIT_S(2));
    __atomic_store_n(&swo_stop, 1, __ATOMIC_RELEASE);
    /* Wake sleepers (wake phase) until every worker has exited. */
#if defined(CONFIG_SWO_DIAG)
    bool swo_slow_dumped = false;
#endif
    long long w = -1;
    uint64_t t1 = timer_get_count();
    while (timer_get_count() - t1 < 2 * f) {
        for (uint32_t i = 0; i < nw; i++) {
            if (__atomic_load_n(&swo_task[i]->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED) {
                task_sleep_wake(swo_task[i]);
            }
        }
        if (swo_all_terminated(all)) {
            w = (long long)((timer_get_count() - t1) / (f / 1000000));
            break;
        }
#if defined(CONFIG_SWO_DIAG)
        /* #1262: a finish still incomplete after 10 ms (it normally takes
         * under 1 ms) is dumped once, at the 10 ms mark, without failing
         * the test: a shorter form of the stall leaves the same kind of
         * state. */
        if (!swo_slow_dumped && timer_get_count() - t1 > (f / 1000) * 10) {
            struct task *slow[SWO_MAX_WORKERS + SWO_MAX_CPUS];
            uint32_t nslow = 0;
            for (uint32_t k = 0; k < nall; k++) {
                if (__atomic_load_n(&all[k]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
                    slow[nslow++] = all[k];
                }
            }
            swo_slow_dumped = true;
            sched_swo_diag_dump("slow-10ms", slow, nslow);
        }
#endif
        yield();
    }
#if defined(CONFIG_SWO_DIAG)
    if (swo_slow_dumped) {
        sched_swo_diag_dump("slow-done", NULL, 0);
    }
    if (swo_slow_dumped || wm > 15000 || w > 15000) {
        uart_printf("  swo-diag: slow finish, workers %ld us, movers %ld us%s\n",
                    (long)w, (long)wm,
                    swo_slow_dumped ? " (includes the dump's UART time)" : "");
    }
#endif
#if defined(CONFIG_SWO_DIAG)
    /* #1262: dump the tasks that did not finish and every CPU's scheduler
     * state, keep polling 1 s, then say whether they finished and dump
     * again (with the counter deltas over that second). */
    if (wm < 0 || w < 0) {
        struct task *stuck[SWO_MAX_WORKERS + SWO_MAX_CPUS];
        uint32_t ns = 0;
        for (uint32_t k = 0; k < nall; k++) {
            if (__atomic_load_n(&all[k]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
                stuck[ns++] = all[k];
            }
        }
        sched_swo_diag_dump("at-bound", stuck, ns);
        long long late = -1;
        uint64_t t2 = timer_get_count();
        while (timer_get_count() - t2 < f) {
            for (uint32_t i = 0; i < nw; i++) {
                if (__atomic_load_n(&swo_task[i]->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED) {
                    task_sleep_wake(swo_task[i]);
                }
            }
            if (swo_all_terminated(all)) {
                late = (long long)((timer_get_count() - t2) / (f / 1000000));
                break;
            }
            yield();
        }
        sched_swo_diag_dump("after-poll", stuck, ns);
        if (late >= 0) {
            uart_printf("  swo-diag: finished %ld us into the 1 s poll (wm=%ld)\n",
                        (long)late, (long)wm);
        } else {
            uart_printf("  swo-diag: NEVER finished in 1 s more (wm=%ld)\n",
                        (long)wm);
        }
    }
#endif
    if (wm < 0 || w < 0) {
        for (uint32_t k = 0; k < nall; k++) {
            struct task *t = all[k];
            uart_printf("  swo: left %s id=%u state=%u on_cpu=%u assigned=%u aff=%u\n",
                        t->name, t->id, (unsigned)t->state, t->on_cpu,
                        t->assigned_cpu, t->cpu_affinity);
        }
        w = -1;
    }

    uint32_t runs = 0;
    for (uint32_t i = 0; i < nw; i++) {
        runs += swo_runs[i];
    }
    const char *name = mode == SWO_MODE_WAKE ? "wake" : "migrate";
#if defined(CONFIG_SWO_DIAG)
    sched_swo_diag_prelude_report(name, 1000);
#endif
    uart_printf("  swo %s: cpus=%u workers=%u moves=%u move_fail=%u runs=%u "
                "bad_gen=%u two_cpus=%u%s",
                name, ncpu, nw, swo_moves, swo_move_fail, runs, swo_bad_gen,
                swo_bad_dual, w < 0 ? " NOT-FINISHED" : "");
    if (swo_first_kind) {
        uart_printf(" first=%s worker=%u cpu=%u have=%lu want=%lu",
                    swo_first_kind == 1 ? "gen" : "two_cpus", swo_first_worker,
                    swo_first_cpu, (unsigned long)swo_first_have,
                    (unsigned long)swo_first_want);
    }
    uart_printf("\n");
#if defined(CONFIG_SWITCH_CHECK)
    switch_check_snapshot(&sc1);
    uart_printf("  swo %s: switch_check switch_ins=%u bad_gen=%u bad_dual=%u "
                "first kind=%u task=%u cpu=%u owner=%u stale_cpu=%u\n", name,
                sc1.switch_ins - sc0.switch_ins, sc1.bad_gen - sc0.bad_gen,
                sc1.bad_dual - sc0.bad_dual, sc1.first_kind, sc1.first_task_id,
                sc1.first_cpu, sc1.first_owner, sc1.stale_cpu - sc0.stale_cpu);
#endif

    /* A task that did not exit is leaked, not destroyed: it may still be
     * on the sleep queue or a run queue. */
    for (uint32_t k = 0; k < nall; k++) {
        if (__atomic_load_n(&all[k]->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
            task_destroy(all[k]);
        }
    }

    bool ok = w >= 0 && swo_moves > 0 && swo_bad_gen == 0 && swo_bad_dual == 0;
#if defined(CONFIG_SWO_DIAG)
    /* #1512: no task of this phase may be on the sleep queue at its exit
     * or when its slot is reused. Printed so a natural NOT-FINISHED shows
     * whether a slot was left linked. */
    uint32_t slot_d1 = task_slot_diag_count();
    if (slot_d1 != slot_d0) {
        slot_diag_print(slot_d0, slot_d1);
        uart_printf("  swo: slot records=%u (task on the sleep queue at exit or reuse)\n",
                    slot_d1 - slot_d0);
        ok = false;
    }
#endif
#if defined(CONFIG_SWITCH_CHECK)
    ok = ok && sc1.bad_gen == sc0.bad_gen && sc1.bad_dual == sc0.bad_dual &&
         sc1.stale_cpu == sc0.stale_cpu;   /* #1242 */
#endif
    return ok;
}

/* R3, migrate path: READY tasks moved by sched_migrate_task. */
static void test_migrate_ready_during_switch_out(void)
{
    if (cpu_count < 2) {
        TEST_ASSERT(1);
        return;
    }
    TEST_ASSERT_TRUE_MESSAGE(swo_phase(SWO_MODE_MIGRATE), "swo migrate phase");
}

/* R3, wake path: tasks woken onto another CPU before they switched out.
 * A separate test so each path has its own rate. */
static void test_wake_during_switch_out(void)
{
    if (cpu_count < 2) {
        TEST_ASSERT(1);
        return;
    }
    TEST_ASSERT_TRUE_MESSAGE(swo_phase(SWO_MODE_WAKE), "swo wake phase");
}

/* ============================================================================
 * #1262 / #1505: task_current() read across a tick and a migration.
 *
 * task_current() reads the CPU number, then current_task[cpu]. A task that
 * calls it with IRQs enabled can take a tick between the two reads, be
 * requeued, be moved to another CPU (steal, rebalance, sched_migrate_task)
 * and resume there still holding the old CPU's number; the call then
 * returns whatever task the old CPU runs now (#1505, fixed by masking
 * IRQs around both reads). First step of #1262 (docs/scheduler.md):
 * in R3 wake the misreading callers are swo_worker's affinity reset and
 * sleep_ms_common()'s self. With the misread forced on the unfixed read,
 * sleep_ms_common() marks the returned task X TASK_BLOCKED and puts it on
 * the sleep queue with the worker's 60 s deadline while X runs: a pinned
 * mover or the runner then sleeps 60 s; a worker X is woken by a waker
 * while it still runs and then sleeps and is woken again on its own, and
 * one such misread of worker 178 was followed in the same iteration by
 * CPU 3's queue linked to itself through 178, CPU 3 spinning in its pick
 * with the run-queue lock held, and READY workers with on_cpu=0 unrun for
 * over 3 s on several CPUs: a multi-CPU wedge, not the #1262 form (one
 * idle, ticking CPU with ready > qlen). The #1262 form comes from a
 * misread mover that exits still on the sleep queue and whose slot the
 * next task_create() reuses (#1512): see
 * test_sleep_queue_slot_reuse_after_misread.
 *
 * tcm: a task T on CPU 0 calls task_current() once. In RACE_INJECT builds
 * point 500 (RI_S4_TASK_CURRENT_GAP) holds that one call 30 ms between the
 * two reads with T's IRQs enabled, so CPU 0's tick preempts T there; a
 * helper on CPU 1 moves the requeued T to CPU 1 with sched_migrate_task.
 * The call must still return T. Without RACE_INJECT the same test runs
 * at the natural rate (the window is a few instructions).
 * ============================================================================ */
static struct task *volatile tcm_T;
static volatile uint32_t tcm_phase;        /* 0 start, 1 in the call, 2 done */
static volatile uint32_t tcm_migrated;
static volatile uint32_t tcm_cpu_before, tcm_cpu_after;
static struct task *volatile tcm_got;

#if defined(CONFIG_RACE_INJECT)
/* Print the witness records of misreads [from, to): each is one
 * task_current() call that returned a task other than its caller (the
 * caller is the task a masked reread names). ret is the return address
 * into the caller of task_current() (aarch64-none-elf-addr2line -f -e
 * slmos.elf names it). */
static void ri_s4_print_witness(uint32_t from, uint32_t to)
{
    struct task_current_ri_record r;
    if (to - from > TASK_CURRENT_RI_LOG) {
        uart_printf("[S4-witness] %u misreads, the last %u kept\n", to - from,
                    TASK_CURRENT_RI_LOG);
        from = to - TASK_CURRENT_RI_LOG;
    }
    uint64_t per_us = timer_get_frequency() / 1000000;
    for (uint32_t n = from; n < to; n++) {
        if (task_current_ri_record_get(n, &r)) {
            uart_printf("[S4-witness] misread %u: caller id=%u '%s'%s got id=%u '%s'%s "
                        "read cpu %u, caller on cpu %u, ret=0x%lx t=%lu us\n",
                        n, r.caller_id, r.caller_name, r.caller_idle ? " (idle)" : "",
                        r.got_id, r.got_name, r.got_idle ? " (idle)" : "",
                        r.read_cpu, r.now_cpu, (unsigned long)r.ret,
                        (unsigned long)(per_us ? r.when / per_us : 0));
        } else {
            uart_printf("[S4-witness] misread %u: record overwritten\n", n);
        }
    }
}

static bool tcm_filter(const struct task *t)
{
    return arch_irqs_enabled() && t && t == tcm_T && __atomic_load_n(&tcm_phase, __ATOMIC_ACQUIRE) == 1;
}
#endif

static void tcm_body(void *arg)
{
    (void)arg;
    tcm_cpu_before = cpu_id();
    __atomic_store_n(&tcm_phase, 1, __ATOMIC_RELEASE);
    struct task *got = task_current();
    tcm_cpu_after = cpu_id();
    tcm_got = got;
    __atomic_store_n(&tcm_phase, 2, __ATOMIC_RELEASE);
}

static void tcm_helper(void *arg)
{
    (void)arg;
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (__atomic_load_n(&tcm_phase, __ATOMIC_ACQUIRE) != 2 &&
           timer_get_count() - t0 < 2 * f) {
        struct task *t = tcm_T;
        if (!tcm_migrated && __atomic_load_n(&tcm_phase, __ATOMIC_ACQUIRE) == 1 &&
#if defined(CONFIG_RACE_INJECT)
            race_inject_delays(RI_S4_TASK_CURRENT_GAP) > 0 &&
#endif
            __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_READY &&
            !__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) &&
            t->assigned_cpu == 0) {
            if (sched_migrate_task(t, 1) == 0) {
                __atomic_store_n(&tcm_migrated, 1, __ATOMIC_RELEASE);
            }
        }
        if (tcm_migrated) {
            yield();   /* let T run here */
        }
    }
}

/* Pinned to CPU 0 and queued behind T: once the tick preempts T, CPU 0
 * runs this spinner instead of switching straight back to T, so T stays
 * READY on CPU 0's queue long enough for the helper to move it. */
static void tcm_spinner(void *arg)
{
    (void)arg;
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (!__atomic_load_n(&tcm_migrated, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&tcm_phase, __ATOMIC_ACQUIRE) != 2 &&
           timer_get_count() - t0 < f) {
    }
}

static bool tcm_done(void *ctx)
{
    struct task **t = ctx;
    for (uint32_t i = 0; t[i]; i++) {
        if (__atomic_load_n(&t[i]->state, __ATOMIC_ACQUIRE) != TASK_TERMINATED) {
            return false;
        }
    }
    return true;
}

static void test_task_current_after_tick_and_migration(void)
{
    if (cpu_count < 2) {
        TEST_ASSERT(1);
        return;
    }
    tcm_phase = 0;
    tcm_migrated = 0;
    tcm_got = NULL;
    tcm_cpu_before = tcm_cpu_after = 0xFFFFFFFFu;
    struct task *t = task_create("tcm_T", tcm_body, NULL);
    struct task *h = task_create("tcm_h", tcm_helper, NULL);
    struct task *sp = task_create("tcm_s", tcm_spinner, NULL);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_NOT_NULL(h);
    TEST_ASSERT_NOT_NULL(sp);
    tcm_T = t;
    h->cpu_affinity = 1;
    sp->cpu_affinity = 0;
#if defined(CONFIG_RACE_INJECT)
    uint32_t wit0 = task_current_ri_misread_count();
    uint32_t gm0 = task_current_ri_gap_moved_count();
    race_inject_arm(RI_S4_TASK_CURRENT_GAP, 30000, 1, 0);
    task_current_ri_set_filter(tcm_filter);
#endif
    scheduler_add_task_to_cpu(h, 1);
    scheduler_add_task_to_cpu(t, 0);
    scheduler_add_task_to_cpu(sp, 0);
    struct task *all3[4] = { t, h, sp, NULL };
    long long w = test_wait_until("tcm", tcm_done, all3, TEST_WAIT_S(3));
#if defined(CONFIG_RACE_INJECT)
    task_current_ri_set_filter(NULL);
    race_inject_disarm(RI_S4_TASK_CURRENT_GAP);
    uint32_t delays = race_inject_delays(RI_S4_TASK_CURRENT_GAP);
    uint32_t misreads = task_current_ri_misread_count() - wit0;
    uint32_t gap_moved = task_current_ri_gap_moved_count() - gm0;
    ri_s4_print_witness(wit0, wit0 + misreads);
#else
    uint32_t delays = 0, misreads = 0, gap_moved = 0;
#endif
    struct task *got = tcm_got;
    uart_printf("  tcm: delays=%u migrated=%u moved_in_gap=%u misreads=%u cpu %u->%u "
                "got=%s%s\n", delays, tcm_migrated, gap_moved, misreads,
                tcm_cpu_before, tcm_cpu_after,
                got == t ? "self" : (got ? got->name : "NULL"),
                got == t ? "" : " WRONG-TASK");
    if (w >= 0) {
        task_destroy(t);
        task_destroy(h);
        task_destroy(sp);
    }
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "tcm tasks did not finish");
    TEST_ASSERT_TRUE_MESSAGE(got == t, "task_current() returned another task");
}

#if defined(CONFIG_RACE_INJECT)
/* R3 wake with point 500 armed for the workers: up to 40 of the workers'
 * preemptible task_current() calls (the affinity reset and
 * sleep_ms_common's self) are held 12 ms with IRQs enabled, on any CPU
 * (every CPU of the QEMU ARM64 test kernel takes ticks too: the round-1
 * witnesses show moves out of CPUs 1, 2 and 3), so a tick preempts the
 * worker there. A helper pinned to CPU 1 then moves the preempted worker
 * (one held on CPU 0, 2 or 3) to CPU 1, what a thief or the rebalancer
 * does at the natural rate, so it resumes on CPU 1 holding the old CPU's
 * number. Without the #1505 fix that read returns the old CPU's current
 * task; with it point 500 sits ahead of the masked loads and the read
 * returns the caller (moved_in_gap counts the moves, misreads must stay
 * 0). 40 delays, not more: with 200 on every CPU the workers ran about 30
 * times in the 300 ms phase and the wakers made no window move in 2 of 10
 * iterations, which fails swo_phase's moves > 0 check for no kernel fault. */
static struct task *volatile swo_ri_victim;
static volatile uint32_t swo_ri_stop;
static volatile uint32_t swo_ri_moves;

static bool swo_ri_filter(const struct task *t)
{
    /* Only callers that can be preempted there: a delay with the tick
     * masked (schedule()'s own reads) cannot open the window and would
     * only slow the CPU down. */
    if (!arch_irqs_enabled() || !t) {
        return false;
    }
    uint32_t n = swo_nworkers;
    for (uint32_t i = 0; i < n; i++) {
        if (swo_task[i] == t) {
            if (cpu_id() != 1) {   /* the helper moves victims to CPU 1 */
                __atomic_store_n(&swo_ri_victim, (struct task *)t, __ATOMIC_RELEASE);
            }
            return true;
        }
    }
    return false;
}

static void swo_ri_helper(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&swo_ri_stop, __ATOMIC_ACQUIRE)) {
        struct task *v = __atomic_load_n(&swo_ri_victim, __ATOMIC_ACQUIRE);
        if (v && __atomic_load_n(&v->state, __ATOMIC_ACQUIRE) == TASK_READY &&
            !__atomic_load_n(&v->on_cpu, __ATOMIC_ACQUIRE) &&
            v->assigned_cpu != 1 && v->cpu_affinity == CPU_AFFINITY_ANY) {
            if (sched_migrate_task(v, 1) == 0) {
                __atomic_fetch_add(&swo_ri_moves, 1, __ATOMIC_RELAXED);
            }
            struct task *exp = v;
            (void)__atomic_compare_exchange_n(&swo_ri_victim, &exp, NULL, false,
                                              __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
        yield();
    }
}

/* R3 wake, hooked, no delay: no filter is set and nothing is armed, so no
 * call is delayed, but every task_current() call runs the witness (a masked
 * reread after the load) and S2's unarmed point 320; the window between the
 * two reads is the plain one plus a NULL filter load and a race_inject_hit
 * that only counts. Every misread in the phase is printed. The rate of
 * plain test_wake_during_switch_out with RACE_INJECT=OFF is the unhooked
 * one. */
static void test_wake_during_switch_out_tc_witness(void)
{
    if (cpu_count < 2) {
        TEST_ASSERT(1);
        return;
    }
    uint32_t w0 = task_current_ri_misread_count();
    race_inject_disarm(RI_S4_TASK_CURRENT_GAP);
    task_current_ri_set_filter(NULL);
    bool ok = swo_phase(SWO_MODE_WAKE);
    uint32_t w1 = task_current_ri_misread_count();
    if (w1 != w0 || !ok) {
        ri_s4_print_witness(w0, w1);
        uart_printf("  swo tc-witness: misreads=%u (this iteration)\n", w1 - w0);
    }
    TEST_ASSERT_TRUE_MESSAGE(ok, "swo wake phase (hooked, no delay)");
}

static void test_wake_during_switch_out_tc_forced(void)
{
    if (cpu_count < 2) {
        TEST_ASSERT(1);
        return;
    }
    race_inject_arm(RI_S4_TASK_CURRENT_GAP, 12000, 40, RACE_INJECT_ANY_CPU);
    uint32_t wit0 = task_current_ri_misread_count();
    uint32_t gm0 = task_current_ri_gap_moved_count();
    swo_ri_victim = NULL;
    swo_ri_stop = 0;
    swo_ri_moves = 0;
    struct task *h = task_create("swo_ri_h", swo_ri_helper, NULL);
    TEST_ASSERT_NOT_NULL(h);
    h->cpu_affinity = 1;
    scheduler_add_task_to_cpu(h, 1);
    task_current_ri_set_filter(swo_ri_filter);
    bool ok = swo_phase(SWO_MODE_WAKE);
    task_current_ri_set_filter(NULL);
    race_inject_disarm(RI_S4_TASK_CURRENT_GAP);
    __atomic_store_n(&swo_ri_stop, 1, __ATOMIC_RELEASE);
    struct task *hl[2] = { h, NULL };
    if (test_wait_until("swo_ri_h", tcm_done, hl, TEST_WAIT_S(2)) >= 0) {
        task_destroy(h);
    }
    uint32_t wit1 = task_current_ri_misread_count();
    ri_s4_print_witness(wit0, wit1);
    uart_printf("  swo tc-forced: hits=%u delays=%u helper_moves=%u moved_in_gap=%u "
                "misreads=%u\n",
                race_inject_hits(RI_S4_TASK_CURRENT_GAP),
                race_inject_delays(RI_S4_TASK_CURRENT_GAP), swo_ri_moves,
                task_current_ri_gap_moved_count() - gm0, wit1 - wit0);
    {
        struct task *me = task_current();
        uart_printf("  swo tc-forced: runner id=%u '%s' state=%u prio=%u eff=%u "
                    "flags=0x%x wake_time=%lu deadline=%lu sleep_next=%p cpu=%u\n",
                    me->id, me->name, (unsigned)me->state, me->priority,
                    me->effective_priority, me->flags,
                    (unsigned long)me->wake_time_ns, (unsigned long)me->deadline_ns,
                    (void *)me->sleep_next, cpu_id());
#if defined(CONFIG_SWO_DIAG)
        if (!ok) {
            /* The runner, every CPU's current task and the workers that
             * did not exit, with their queue positions. */
            struct task *l[SWO_MAX_WORKERS + SWO_MAX_CPUS + 1];
            uint32_t nl = 0;
            l[nl++] = me;
            for (uint32_t c = 0; c < cpu_count && c < SWO_MAX_CPUS; c++) {
                struct task *cur = task_current_on_cpu(c);
                if (cur && cur != me) {
                    l[nl++] = cur;
                }
            }
            for (uint32_t i = 0; i < swo_nworkers; i++) {
                struct task *w = swo_task[i];
                if (w && w->state != TASK_TERMINATED && w->state != TASK_DESTROYED) {
                    l[nl++] = w;
                }
            }
            sched_swo_diag_dump("tc-forced-end", l, nl);
        }
#endif
    }
    TEST_ASSERT_TRUE_MESSAGE(ok, "swo wake phase (task_current forced)");
}

/* ============================================================================
 * #1262 / #1512: a mover misread by a worker's sleep, then its slot reused.
 *
 * Phase 1 (forced, RACE_INJECT): worker smr_W runs on CPU 2 and calls
 * task_sleep_ms(); point 500 holds sleep_ms_common()'s task_current() 30
 * ms with IRQs on, CPU 2's tick preempts W there, CPU 2 runs the mover
 * smr_M (pinned to CPU 2, queued behind W) and a helper on CPU 1 moves W
 * to CPU 1. On the unfixed read W then reads current_task[2] == M:
 * sleep_ms_common() marks M TASK_BLOCKED and links it on the sleep queue
 * with W's deadline while M runs. M sees itself BLOCKED and returns (as a
 * mover returns when the movers stop), so it exits still linked; the test
 * destroys it. Phase 2, the next "iteration": a higher-priority spinner
 * keeps CPU 2 busy; the next task_create() (smr_N) takes the freed slot
 * (lowest free) and N, then B and C (created before phase 1), are queued
 * on CPU 2 behind the spinner. Without #1512's unlink at exit, N's slot is
 * still linked on the sleep queue with wake_time_ns 0, so the next tick's
 * task_wake_sleepers() sets N READY and queues it a second time: the
 * append walks to the tail and sets N->next = NULL, which cuts B and C off
 * CPU 2's queue while ready_count still counts them. When the spinner
 * stops, CPU 2 runs N and goes idle; B and C stay READY with on_cpu=0 on
 * no queue, CPU 2 ready > qlen, which is the #1262 form. The test then
 * fails with the SWO_DIAG dump and the [S4-slot] records. With #1512 (or
 * the #1505 fix, under which W reads itself, really sleeps and is woken
 * by the test) every task finishes.
 * ============================================================================ */
#define SMR_CPU 2u
static struct task *volatile smr_W, *volatile smr_M;
static volatile uint32_t smr_phase;     /* 0 start, 1 W in the sleep call, 2 W back */
static volatile uint32_t smr_stop, smr_W_moved, smr_M_blocked;
static volatile uint32_t smr_spin_stop, smr_spin_running;

static void smr_noop(void *arg)
{
    (void)arg;
}

static void smr_spinner(void *arg)
{
    (void)arg;
    __atomic_store_n(&smr_spin_running, 1, __ATOMIC_RELEASE);
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (!__atomic_load_n(&smr_spin_stop, __ATOMIC_ACQUIRE) &&
           timer_get_count() - t0 < 2 * f) {
    }
}

static bool smr_filter(const struct task *t)
{
    return arch_irqs_enabled() && t && t == smr_W &&
           __atomic_load_n(&smr_phase, __ATOMIC_ACQUIRE) == 1;
}

static void smr_worker(void *arg)
{
    (void)arg;
    __atomic_store_n(&smr_phase, 1, __ATOMIC_RELEASE);
    task_sleep_ms(60000);
    __atomic_store_n(&smr_phase, 2, __ATOMIC_RELEASE);
}

static void smr_mover(void *arg)
{
    (void)arg;
    struct task *me = smr_M;
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (!__atomic_load_n(&smr_stop, __ATOMIC_ACQUIRE) &&
           timer_get_count() - t0 < 3 * f) {
        if (__atomic_load_n(&me->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED) {
            /* Marked asleep by another task's sleep while running: leave
             * now, still linked on the sleep queue. */
            __atomic_store_n(&smr_M_blocked, 1, __ATOMIC_RELEASE);
            return;
        }
    }
}

static void smr_helper(void *arg)
{
    (void)arg;
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (__atomic_load_n(&smr_phase, __ATOMIC_ACQUIRE) != 2 &&
           !__atomic_load_n(&smr_stop, __ATOMIC_ACQUIRE) &&
           timer_get_count() - t0 < 3 * f) {
        struct task *w = smr_W;
        if (!smr_W_moved && __atomic_load_n(&smr_phase, __ATOMIC_ACQUIRE) == 1 &&
            race_inject_delays(RI_S4_TASK_CURRENT_GAP) > 0 &&
            __atomic_load_n(&w->state, __ATOMIC_ACQUIRE) == TASK_READY &&
            !__atomic_load_n(&w->on_cpu, __ATOMIC_ACQUIRE) &&
            w->assigned_cpu == SMR_CPU) {
            /* W starts pinned to CPU 2 so no thief takes it before
             * its sleep call; it is unpinned only for this move. */
            w->cpu_affinity = CPU_AFFINITY_ANY;
            if (sched_migrate_task(w, 1) == 0) {
                __atomic_store_n(&smr_W_moved, 1, __ATOMIC_RELEASE);
            }
        }
        if (smr_W_moved) {
            yield();
        }
    }
}


static void test_sleep_queue_slot_reuse_after_misread(void)
{
    if (cpu_count <= SMR_CPU) {
        TEST_ASSERT(1);
        return;
    }
#if defined(CONFIG_SWO_DIAG)
    uint32_t d0 = task_slot_diag_count();
#endif
    uint32_t m0 = task_current_ri_misread_count();
    uint32_t g0 = task_current_ri_gap_moved_count();
    smr_phase = 0;
    smr_stop = 0;
    smr_W_moved = 0;
    smr_M_blocked = 0;
    smr_spin_stop = 0;
    smr_spin_running = 0;
    /* Phase-2 tasks other than N exist first, so the next task_create()
     * after M's destroy takes M's slot (the lowest free). */
    struct task *b = task_create("smr_B", smr_noop, NULL);
    struct task *c = task_create("smr_C", smr_noop, NULL);
    struct task *sp = task_create_with_priority("smr_S", smr_spinner, NULL,
                                                TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_NOT_NULL(sp);
    struct task *m = task_create("smr_M", smr_mover, NULL);
    struct task *w = task_create("smr_W", smr_worker, NULL);
    struct task *h = task_create("smr_h", smr_helper, NULL);
    TEST_ASSERT_NOT_NULL(m);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_NOT_NULL(h);
    smr_M = m;
    smr_W = w;
    m->cpu_affinity = SMR_CPU;
    w->cpu_affinity = SMR_CPU;
    h->cpu_affinity = 1;
    race_inject_arm(RI_S4_TASK_CURRENT_GAP, 30000, 1, SMR_CPU);
    task_current_ri_set_filter(smr_filter);
    scheduler_add_task_to_cpu(h, 1);
    scheduler_add_task_to_cpu(w, SMR_CPU);
    scheduler_add_task_to_cpu(m, SMR_CPU);

    /* Wait for the three; wake W if it really sleeps (fixed read). */
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    bool done = false;
    while (timer_get_count() - t0 < 4 * f) {
        /* W really asleep (fixed read, or no delay this time): wake it. */
        if (__atomic_load_n(&smr_phase, __ATOMIC_ACQUIRE) >= 1 &&
            __atomic_load_n(&w->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED &&
            !__atomic_load_n(&w->on_cpu, __ATOMIC_ACQUIRE)) {
            task_sleep_wake(w);
        }
        /* M marked asleep and switched out by a tick before its own
         * check saw it: it would sleep W's 60 s. Wake it; this run then
         * did not force the exit while linked (M_blocked=0 below). */
        if (__atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED &&
            !__atomic_load_n(&m->on_cpu, __ATOMIC_ACQUIRE)) {
            task_sleep_wake(m);
        }
        if (__atomic_load_n(&smr_phase, __ATOMIC_ACQUIRE) == 2) {
            __atomic_store_n(&smr_stop, 1, __ATOMIC_RELEASE);
        }
        struct task *l[4] = { m, w, h, NULL };
        if (tcm_done(l)) {
            done = true;
            break;
        }
        yield();
    }
    task_current_ri_set_filter(NULL);
    race_inject_disarm(RI_S4_TASK_CURRENT_GAP);
    __atomic_store_n(&smr_stop, 1, __ATOMIC_RELEASE);
    uint32_t misreads = task_current_ri_misread_count() - m0;
    ri_s4_print_witness(m0, m0 + misreads);
    uart_printf("  smr phase 1: delays=%u W_moved=%u moved_in_gap=%u misreads=%u "
                "M_blocked=%u done=%u\n", race_inject_delays(RI_S4_TASK_CURRENT_GAP),
                smr_W_moved, task_current_ri_gap_moved_count() - g0, misreads,
                smr_M_blocked, done);
    if (!done) {
#if defined(CONFIG_SWO_DIAG)
        /* Round-3 defect 5: record why phase 1 did not finish. */
        struct task *p1[3] = { m, w, h };
        sched_swo_diag_dump("smr-phase1", p1, 3);
        slot_diag_print(d0, task_slot_diag_count());
#endif
        /* Free what finished so a repeat run does not run out of slots. */
        struct task *all[6] = { m, w, h, b, c, sp };
        uint64_t t2 = timer_get_count();
        while (!tcm_done((struct task *[4]){ m, w, h, NULL }) &&
               timer_get_count() - t2 < 2 * f) {
            yield();
        }
        for (int k = 0; k < 6; k++) {
            if (k >= 3) {
                all[k]->state = TASK_TERMINATED;   /* never queued */
            }
            if (all[k]->state == TASK_TERMINATED) {
                task_destroy(all[k]);
            }
        }
        TEST_FAIL_MESSAGE("smr phase-1 tasks did not finish");
        return;
    }
    task_destroy(m);
    task_destroy(w);
    task_destroy(h);
#if defined(CONFIG_SWO_DIAG)
    bool m_linked = task_sleep_queue_contains(m);
    uart_printf("  smr: destroyed mover slot %u %s on the sleep queue\n",
                (uint32_t)(m - task_slot(0)), m_linked ? "STILL" : "not");
#endif

    /* Phase 2: CPU 2 busy with the spinner, then N (M's slot), B, C. */
    sp->cpu_affinity = SMR_CPU;
    scheduler_add_task_to_cpu(sp, SMR_CPU);
    uint64_t t1 = timer_get_count();
    while (!__atomic_load_n(&smr_spin_running, __ATOMIC_ACQUIRE) &&
           timer_get_count() - t1 < f) {
        yield();
    }
    struct task *n = task_create("smr_N", smr_noop, NULL);
    TEST_ASSERT_NOT_NULL(n);
    n->cpu_affinity = SMR_CPU;
    b->cpu_affinity = SMR_CPU;
    c->cpu_affinity = SMR_CPU;
    scheduler_add_task_to_cpu(n, SMR_CPU);
    scheduler_add_task_to_cpu(b, SMR_CPU);
    scheduler_add_task_to_cpu(c, SMR_CPU);
    uart_printf("  smr phase 2: N id=%u %s the mover's slot %u\n", n->id,
                n == m ? "took" : "did not take", (uint32_t)(m - task_slot(0)));
    /* Ticks on every CPU run task_wake_sleepers(); give them 50 ms. */
    t1 = timer_get_count();
    while (timer_get_count() - t1 < (f / 1000) * 50) {
        yield();
    }
    __atomic_store_n(&smr_spin_stop, 1, __ATOMIC_RELEASE);
    struct task *l2[5] = { sp, n, b, c, NULL };
    long long w2 = test_wait_until("smr phase 2", tcm_done, l2, TEST_WAIT_S(1));
    uart_printf("  smr phase 2: %s (N %u, B %u, C %u, S %u)\n",
                w2 >= 0 ? "all finished" : "NOT-FINISHED", (unsigned)n->state,
                (unsigned)b->state, (unsigned)c->state, (unsigned)sp->state);
#if defined(CONFIG_SWO_DIAG)
    if (w2 < 0) {
        struct task *dl[4] = { n, b, c, sp };
        sched_swo_diag_dump("smr-phase2", dl, 4);
    }
    uint32_t d1 = task_slot_diag_count();
    uint32_t reuse = 0;
    for (uint32_t k = d0; k < d1; k++) {
        struct task_slot_diag_record r;
        if (task_slot_diag_get(k, &r) && r.kind == TASK_SLOT_DIAG_CREATE) {
            reuse++;
        }
    }
    slot_diag_print(d0, d1);
    uart_printf("  smr: slot records=%u (reused while linked: %u)\n", d1 - d0, reuse);
#endif
    if (w2 >= 0) {
        task_destroy(sp);
        task_destroy(n);
        task_destroy(b);
        task_destroy(c);
    }
    /* Not finished: B and C are leaked (READY on no queue); the boot's
     * later tests run with CPU 2's ready_count off. */
#if defined(CONFIG_SWO_DIAG)
    /* An exit while linked (task_exit record) is the misread's doing and
     * is printed only; a reuse while linked is the #1512 defect. */
    TEST_ASSERT_TRUE_MESSAGE(reuse == 0, "a slot was reused while on the sleep queue");
#endif
    TEST_ASSERT_TRUE_MESSAGE(w2 >= 0, "phase-2 tasks stranded after the mover's slot was left linked");
}

/* #1512 (wake in flight): task_wake_sleepers() takes expired tasks off the
 * sleep queue under sleep_queue_lock and queues them with the lock
 * dropped. A task it took is invisible to task_exit()'s unlink. twf_T
 * (CPU 1) links itself on the queue while running with a deadline already
 * passed (what the #1505 misread did). Point 501 is armed on CPU 0 only, so
 * the waker it holds 50 ms is never twf_T's own CPU; twf_T exits once it is
 * off the queue. The held waker records its CPU and twf_T's state when the
 * delay ended (task_sleep_ri_held()): an iteration proves the window only
 * if that state is TERMINATED, i.e. twf_T exited while the waker held it.
 * Other iterations (CPU 1's own tick took twf_T first, undelayed) are
 * printed and not counted as proof. The waker must leave a task that is not
 * BLOCKED in the sleep wait alone: twf_T reads its own state as soon as it
 * is off the queue, and a running task that finds itself anything but
 * RUNNING was made READY by the waker, which then queues it a second time.
 * (Before S3's in_transit the terminated twf_T was queued: "task_exit:
 * schedule returned!". With it task_exit waits for that enqueue, so the
 * exit alone no longer shows the defect; the state check does.) */
static volatile uint32_t twf_left_queue;
static volatile uint32_t twf_state_off_queue;
static uint32_t twf_proven, twf_runs;

static void twf_body(void *arg)
{
    (void)arg;
    struct task *self = task_current();
    uint64_t f = timer_get_frequency();
    task_sleep_link_running_for_test(self, timer_get_count());
    uint64_t t0 = timer_get_count();
    while (task_sleep_queue_contains(self) && timer_get_count() - t0 < f) {
        __asm__ volatile("yield" ::: "memory");
    }
    __atomic_store_n(&twf_state_off_queue,
                     (uint32_t)__atomic_load_n(&self->state, __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&twf_left_queue, task_sleep_queue_contains(self) ? 0u : 1u,
                     __ATOMIC_RELEASE);
}

static void test_wake_in_flight_skips_exited_task(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs (twf_T on CPU 1, waker held on CPU 0)");
    }
    twf_left_queue = 0;
    twf_state_off_queue = (uint32_t)TASK_RUNNING;
    struct task *t = task_create("twf_T", twf_body, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = 1;
    task_sleep_ri_set_target(t);
    race_inject_arm(RI_S4_WAKE_IN_FLIGHT, 50000, 1, 0);
    scheduler_add_task_to_cpu(t, 1);
    struct task *one[2] = { t, NULL };
    long long w = test_wait_until("twf", tcm_done, one, TEST_WAIT_S(2));
    /* Let a held waker finish its pass (50 ms delay, then the loop). */
    uint64_t f = timer_get_frequency();
    uint64_t t0 = timer_get_count();
    while (timer_get_count() - t0 < f / 5) {
        yield();
    }
    uint32_t hcpu = 0, hstate = 0;
    bool held = task_sleep_ri_held(&hcpu, &hstate);
    task_sleep_ri_set_target(NULL);
    race_inject_disarm(RI_S4_WAKE_IN_FLIGHT);
    task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    bool linked = task_sleep_queue_contains(t);
    bool proven = held && hstate == (uint32_t)TASK_TERMINATED;
    twf_runs++;
    if (proven) {
        twf_proven++;
    }
    uart_printf("  twf: left_queue=%u held=%d waker_cpu=%u state_at_delay_end=%u "
                "exited_in_window=%d state=%d linked=%d (proven %u of %u)\n",
                twf_left_queue, (int)held, hcpu, hstate, (int)proven, (int)st,
                (int)linked, twf_proven, twf_runs);
    if (linked) {
        (void)task_sleep_unlink(t);
    }
    if (w >= 0 && st == TASK_TERMINATED) {
        task_destroy(t);
    }
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "twf_T did not exit");
    TEST_ASSERT_TRUE_MESSAGE(twf_left_queue == 1u, "twf_T never left the sleep queue");
    TEST_ASSERT_TRUE_MESSAGE(st == TASK_TERMINATED,
                             "a waker made a task that exited in flight READY (#1512)");
    TEST_ASSERT_TRUE_MESSAGE(twf_state_off_queue == (uint32_t)TASK_RUNNING,
                             "a waker made a running task READY (#1512)");
    /* Twenty runs with no iteration in which twf_T exited while the waker
     * was held means the test no longer reaches the window it checks. */
    TEST_ASSERT_FALSE_MESSAGE(twf_runs >= 20u && twf_proven == 0u,
                              "twf: 20 runs and none exited in the held window");
}
#endif

/* #1512 regression test, default suite (no RACE_INJECT): a task that exits
 * while linked on the sleep queue must leave it in task_exit(). tel_T
 * links itself on the queue while running (task_sleep_link_running_for_test,
 * what the #1505 misread did to a running mover) and returns, so the
 * trampoline calls task_exit(). Without task_exit()'s task_sleep_unlink()
 * the terminated task is still linked, and the next task_create() of its
 * slot would leave the new task on the queue (the #1262 chain,
 * test_sleep_queue_slot_reuse_after_misread). The 30 s deadline keeps
 * task_wake_sleepers() from taking it off first. The test unlinks a task
 * found linked before destroying it, so a failure leaves the queue clean. */
#if defined(ENABLE_BOOT_TESTS)
/* The helper exists only in boot-test and RACE_INJECT kernels; production
 * images also build this file, without it. */
static volatile uint32_t tel_linked;

static void tel_body(void *arg)
{
    (void)arg;
    struct task *self = task_current();
    uint64_t f = timer_get_frequency();
    task_sleep_link_running_for_test(self, timer_get_count() + 30u * f);
    __atomic_store_n(&tel_linked, 1u, __ATOMIC_RELEASE);
}

static void test_task_exit_leaves_sleep_queue(void)
{
    uint32_t cpu = (cpu_count > 1) ? 1u : 0u;
    tel_linked = 0;
    struct task *t = task_create("tel_T", tel_body, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(t, cpu);
    struct task *one[2] = { t, NULL };
    long long w = test_wait_until("tel", tcm_done, one, TEST_WAIT_S(2));
    bool linked = task_sleep_queue_contains(t);
    if (linked) {
        (void)task_sleep_unlink(t);
    }
    if (w >= 0) {
        task_destroy(t);
    }
    TEST_ASSERT_TRUE_MESSAGE(__atomic_load_n(&tel_linked, __ATOMIC_ACQUIRE) == 1u,
                             "tel_T did not link itself on the sleep queue");
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "tel_T did not exit");
    TEST_ASSERT_TRUE_MESSAGE(!linked,
                             "a task that exited while linked is still on the sleep queue (#1512)");
}

/* #1512 (terminate + destroy): a sleeper ended by scheduler_terminate_task()
 * and task_destroy() (the workloads reaper, test cleanup) never runs
 * task_exit(), so task_destroy() must take it off the sleep queue before
 * the slot is cleared. tds_S sleeps 10 s; the test terminates and destroys
 * it and fails if the freed slot is still linked. */
static void tds_body(void *arg)
{
    (void)arg;
    task_sleep_ms(10000);
}

static bool tds_asleep(void *ctx)
{
    struct task *t = ctx;
    return __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0 &&
           task_sleep_queue_contains(t);
}

static void test_destroyed_sleeper_leaves_sleep_queue(void)
{
    uint32_t cpu = (cpu_count > 1) ? 1u : 0u;
    struct task *t = task_create("tds_S", tds_body, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(t, cpu);
    long long w = test_wait_until("tds", tds_asleep, t, TEST_WAIT_S(2));
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "tds_S did not go to sleep");
    scheduler_terminate_task(t);
    task_destroy(t);
    bool linked = task_sleep_queue_contains(t);
    if (linked) {
        (void)task_sleep_unlink(t);
    }
    TEST_ASSERT_TRUE_MESSAGE(!linked,
                             "a sleeper terminated and destroyed is still on the sleep queue (#1512)");
}

/* #1512 (early wake of a terminated sleeper): task_sleep_wake() must not
 * make a task READY that scheduler_terminate_task() ended while it slept
 * (not yet destroyed). tsw_S sleeps 10 s; the test terminates it, calls
 * task_sleep_wake(), and checks that it is still TERMINATED, off the sleep
 * queue and on no run queue. Before the fix task_sleep_wake() set it READY
 * and queued it. No RACE_INJECT: deterministic. */
static bool tsw_on_any_rq(const struct task *t)
{
    /* Racy walk, bounded; nothing else in this test changes the queues
     * this task could be on. */
    for (uint32_t c = 0; c < cpu_count; c++) {
        const struct task *p = sched_cpu_rq(c)->head;
        for (uint32_t n = 0; p && n < MAX_TASKS; n++, p = p->next) {
            if (p == t) {
                return true;
            }
        }
    }
    return false;
}

static void test_sleep_wake_skips_terminated_sleeper(void)
{
    uint32_t cpu = (cpu_count > 1) ? 1u : 0u;
    struct task *t = task_create("tsw_S", tds_body, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(t, cpu);
    long long w = test_wait_until("tsw", tds_asleep, t, TEST_WAIT_S(2));
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "tsw_S did not go to sleep");
    scheduler_terminate_task(t);
    task_sleep_wake(t);
    task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    bool queued = tsw_on_any_rq(t);
    bool linked = task_sleep_queue_contains(t);
    if (st != TASK_TERMINATED) {
        /* Old behaviour: it was made READY and runs; its body returns and
         * it exits. Wait for that before destroying. */
        struct task *one[2] = { t, NULL };
        (void)test_wait_until("tsw-exit", tcm_done, one, TEST_WAIT_S(2));
    }
    if (linked) {
        (void)task_sleep_unlink(t);
    }
    if (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED) {
        task_destroy(t);
    }
    TEST_ASSERT_TRUE_MESSAGE(st == TASK_TERMINATED && !queued,
                             "task_sleep_wake() made a terminated sleeper READY (#1512)");
    TEST_ASSERT_TRUE_MESSAGE(!linked, "a woken terminated sleeper is still on the sleep queue");
}

/* #1512 with #1147 merged: scheduler_terminate_task() takes a sleeper off
 * the sleep queue itself, so the two tests above also pass without
 * task_destroy()'s unlink and without the waker's state check. A task
 * linked while it runs (the #1505 misread) is not asleep to terminate and
 * stays linked; these two tests cover that case. tlr_T (CPU 1) masks its
 * IRQs, links itself with a 30 s deadline and holds its CPU until the test
 * has terminated it, so it is RUNNING at the terminate and cannot be
 * switched out or reaped before the test has made its check. */
static volatile uint32_t tlr_linked;
static volatile uint32_t tlr_release;

static void tlr_body(void *arg)
{
    (void)arg;
    struct task *self = task_current();
    uint64_t f = timer_get_frequency();
    irq_flags_t fl = irq_save_tick();
    task_sleep_link_running_for_test(self, timer_get_count() + 30u * f);
    __atomic_store_n(&tlr_linked, 1u, __ATOMIC_RELEASE);
    uint64_t t0 = timer_get_count();
    while (!__atomic_load_n(&tlr_release, __ATOMIC_ACQUIRE) &&
           timer_get_count() - t0 < f) {
        __asm__ volatile("yield" ::: "memory");
    }
    irq_restore(fl);
    yield();            /* TERMINATED: does not return */
}

static bool tlr_is_linked(void *ctx)
{
    (void)ctx;
    return __atomic_load_n(&tlr_linked, __ATOMIC_ACQUIRE) != 0;
}

static bool tlr_off_cpu(void *ctx)
{
    struct task *t = ctx;
    return __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0;
}

/* Start tlr_T and terminate it while it runs linked. Returns NULL if it did
 * not get there (the caller fails). */
static struct task *tlr_start_and_terminate(void)
{
    tlr_linked = 0;
    tlr_release = 0;
    struct task *t = task_create("tlr_T", tlr_body, NULL);
    if (!t) {
        return NULL;
    }
    t->cpu_affinity = 1;
    scheduler_add_task_to_cpu(t, 1);
    if (test_wait_until("tlr", tlr_is_linked, NULL, TEST_WAIT_S(2)) < 0) {
        __atomic_store_n(&tlr_release, 1u, __ATOMIC_RELEASE);
        return NULL;
    }
    scheduler_terminate_task(t);
    return t;
}

static void test_destroyed_linked_task_leaves_sleep_queue(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs (tlr_T on CPU 1)");
    }
    struct task *t = tlr_start_and_terminate();
    TEST_ASSERT_TRUE_MESSAGE(t != NULL, "tlr_T did not link itself on the sleep queue");
    uint32_t gen = t->generation;
    bool linked_before = task_sleep_queue_contains(t);
    task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    __atomic_store_n(&tlr_release, 1u, __ATOMIC_RELEASE);
    long long w = test_wait_until("tlr-off", tlr_off_cpu, t, TEST_WAIT_S(2));
    /* CPU 1's zombie reaper may have destroyed it already; then the
     * generation moved on and this call does nothing. */
    (void)task_destroy_gen(t, gen);
    bool linked = task_sleep_queue_contains(t);
    if (linked) {
        (void)task_sleep_unlink(t);
    }
    TEST_ASSERT_TRUE_MESSAGE(st == TASK_TERMINATED && linked_before,
                             "tlr_T was not terminated while linked and running");
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "tlr_T did not leave its CPU");
    TEST_ASSERT_TRUE_MESSAGE(t->generation != gen, "tlr_T's slot was not destroyed");
    TEST_ASSERT_TRUE_MESSAGE(!linked,
                             "a task terminated while linked is still on the sleep queue (#1512)");
}

static void test_sleep_wake_skips_terminated_linked_task(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs (tlr_T on CPU 1)");
    }
    struct task *t = tlr_start_and_terminate();
    TEST_ASSERT_TRUE_MESSAGE(t != NULL, "tlr_T did not link itself on the sleep queue");
    uint32_t gen = t->generation;
    bool linked_before = task_sleep_queue_contains(t);
    task_state_t st0 = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    task_sleep_wake(t);
    task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    bool queued = tsw_on_any_rq(t);
    bool linked = task_sleep_queue_contains(t);
    __atomic_store_n(&tlr_release, 1u, __ATOMIC_RELEASE);
    long long w = test_wait_until("tlr-off", tlr_off_cpu, t, TEST_WAIT_S(2));
    if (st != TASK_TERMINATED) {
        /* Made READY: it runs again and exits through its trampoline. */
        struct task *one[2] = { t, NULL };
        (void)test_wait_until("tlr-exit", tcm_done, one, TEST_WAIT_S(2));
    }
    (void)task_destroy_gen(t, gen);
    TEST_ASSERT_TRUE_MESSAGE(st0 == TASK_TERMINATED && linked_before,
                             "tlr_T was not terminated while linked and running");
    TEST_ASSERT_TRUE_MESSAGE(st == TASK_TERMINATED && !queued,
                             "task_sleep_wake() made a terminated task READY (#1512)");
    TEST_ASSERT_TRUE_MESSAGE(!linked, "a woken terminated task is still on the sleep queue");
    TEST_ASSERT_TRUE_MESSAGE(w >= 0, "tlr_T did not leave its CPU");
}
#endif /* ENABLE_BOOT_TESTS */

#if defined(CONFIG_SWITCH_WINDOW_TEST)
/* ============================================================================
 * R1 (#1234): the run-4 critic's window experiment as a test
 * (critic-window-experiment.patch, gauntlet/lifecycle-4
 * run4-tools/critic-c1-runs/). Built only with SWITCH_WINDOW_TEST=ON.
 *
 * schedule() holds CPU 0's outgoing switch window (after rq_unlock, before
 * switch_to) open 25 ms for the task cw_T, with the caller's IRQ state, so
 * a hardware timer tick lands inside it (on the QEMU test kernel,
 * COOP_PREEMPT=ON and SECONDARY_PREEMPT=OFF, only CPU 0 takes hardware
 * timer IRQs). While CPU 0 is in the window, a helper on CPU 1 migrates
 * cw_T to CPU 3. Phase B pins sleepers to CPU 3, so the tick inside CPU
 * 0's window wakes them and takes CPU 3's rq_lock: a design that spins on
 * cw_T->on_cpu under CPU 3's rq_lock deadlocks there (run 4: 2 of 2 at
 * 6d4fe041). Without any switch-in wait, CPU 3 switches cw_T in from a
 * stale context and faults (run 4: 2 of 2 on main 6c1f4c9c). A fixed
 * kernel completes both phases.
 * ============================================================================ */
static volatile uint32_t cw_stop_all, cw_stop_t, cw_s_runs;
static volatile uint32_t cw_h_arm, cw_h_done, cw_h_it, cw_h_mig, cw_h_to;
static struct task *volatile cw_h_task;
static const char *volatile cw_h_name;

static void cw_yielder(void *arg)
{
    volatile uint32_t *stop = arg;
    while (!__atomic_load_n(stop, __ATOMIC_ACQUIRE)) {
        yield();
    }
}

static void cw_busy(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&cw_stop_all, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("yield" ::: "memory");   /* CPU hint, not schedule() */
    }
}

static void cw_sleeper(void *arg)
{
    uint32_t ms = (uint32_t)(uintptr_t)arg;
    while (!__atomic_load_n(&cw_stop_all, __ATOMIC_ACQUIRE)) {
        task_sleep_ms(ms);
        __atomic_fetch_add(&cw_s_runs, 1, __ATOMIC_RELAXED);
    }
}

/* Helper on CPU 1: never calls schedule() while armed, so CPU 1 takes no
 * cooperative tick. When CPU 0 is inside the window, moves T to cw_h_to. */
static void cw_helper(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&cw_stop_all, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&cw_h_arm, __ATOMIC_ACQUIRE)) {
            yield();
            continue;
        }
        if (__atomic_load_n(&switch_window_in, __ATOMIC_ACQUIRE) == 1) {
            switch_window_on = 0;
            /* Migrate first, print after: a UART line before the migrate
             * can outlast the 25 ms window in QEMU, after which T is
             * RUNNING again and the migrate is refused. */
            int mrc = sched_migrate_task(cw_h_task, cw_h_to);
            if (mrc == 0) {
                __atomic_fetch_add(&cw_h_mig, 1, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&switch_window_moved, 1, __ATOMIC_RELEASE);
            uart_printf("  switch_window %s it=%u: cpu0 in window, migrated T to cpu%u (rc=%d)\n",
                        cw_h_name, cw_h_it, cw_h_to, mrc);
            while (__atomic_load_n(&switch_window_in, __ATOMIC_ACQUIRE) == 1) {
                __asm__ volatile("yield" ::: "memory");
            }
            __atomic_store_n(&cw_h_arm, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&cw_h_done, 1, __ATOMIC_RELEASE);
        }
    }
}

static bool cw_terminated(void *ctx)
{
    struct task *t = ctx;
    return __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED;
}

static void cw_reap(const char *what, struct task *t)
{
    (void)test_wait_until(what, cw_terminated, t, TEST_WAIT_S(2));
    if (t->state != TASK_TERMINATED) {
        scheduler_terminate_task(t);
    }
    task_destroy(t);
}

#define CW_SLEEPERS 6
static bool cw_phase(const char *name, uint32_t sleeper_cpu, uint32_t migrate_to,
                     uint32_t busy_cpu, uint32_t iters)
{
    struct task *s[CW_SLEEPERS];
    cw_stop_all = 0;
    cw_s_runs = 0;
    cw_h_arm = 0;
    cw_h_mig = 0;
    cw_h_to = migrate_to;
    cw_h_name = name;
    struct task *h = task_create("cw_H", cw_helper, NULL);
    h->cpu_affinity = 1;
    scheduler_add_task_to_cpu(h, 1);
    struct task *b = task_create("cw_B", cw_busy, NULL);
    b->cpu_affinity = busy_cpu;
    scheduler_add_task_to_cpu(b, busy_cpu);
    for (uint32_t i = 0; i < CW_SLEEPERS; i++) {
        s[i] = task_create("cw_S", cw_sleeper, (void *)(uintptr_t)(1 + i));
        s[i]->cpu_affinity = sleeper_cpu;
        scheduler_add_task_to_cpu(s[i], sleeper_cpu);
    }
    uint32_t nowin = 0;
    uint64_t f = timer_get_frequency();
    for (uint32_t it = 0; it < iters; it++) {
        cw_stop_t = 0;
        struct task *t = task_create("cw_T", cw_yielder, (void *)&cw_stop_t);
        cw_h_task = t;
        cw_h_it = it;
        cw_h_done = 0;
        switch_window_task = t;
        switch_window_moved = 0;
        switch_window_ticks_seen = 0;
        switch_window_on = 1;
        __atomic_store_n(&cw_h_arm, 1, __ATOMIC_RELEASE);
        scheduler_add_task_to_cpu(t, 0);
        uint64_t t0 = timer_get_count();
        while (!__atomic_load_n(&cw_h_done, __ATOMIC_ACQUIRE)) {
            if (timer_get_count() - t0 > 3 * f) {
                nowin++;
                break;
            }
            yield();        /* lets T run on CPU 0; T's yield opens the window */
        }
        switch_window_on = 0;
        __atomic_store_n(&cw_h_arm, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&cw_stop_t, 1, __ATOMIC_RELEASE);
        cw_reap("cw_T", t);
    }
    __atomic_store_n(&cw_stop_all, 1, __ATOMIC_RELEASE);
    cw_reap("cw_H", h);
    cw_reap("cw_B", b);
    for (uint32_t i = 0; i < CW_SLEEPERS; i++) {
        cw_reap("cw_S", s[i]);
    }
    uart_printf("  switch_window %s: COMPLETED iterations=%u migrations=%u no_window=%u sleeper_runs=%u\n",
                name, iters, cw_h_mig, nowin, cw_s_runs);
    return cw_h_mig == iters && nowin == 0;
}

static void test_switch_window_held(void)
{
    if (cpu_count < 4) {
        TEST_ASSERT(1);
        return;
    }
    /* A (control): sleepers pinned to CPU 2, T migrated to CPU 3. */
    bool a = cw_phase("A-control(sleepers on cpu2, T to cpu3)", 2, 3, 1, 30);
    /* B: sleepers pinned to CPU 3, T migrated to CPU 3, CPU 2 kept busy
     * without schedule() so it takes no cooperative tick. */
    bool b = cw_phase("B(sleepers on cpu3, T to cpu3)", 3, 3, 2, 30);
    TEST_ASSERT_TRUE(a);
    TEST_ASSERT_TRUE(b);
}

/* No-deadlock bar (#1234): phase B of R1 with a tick forced into the
 * window. After the helper has moved cw_T to CPU 3, CPU 0 stays in its
 * window until 2 more hardware ticks have run on CPU 0; each tick wakes the
 * sleepers pinned to CPU 3 and takes CPU 3's rq_lock while CPU 3 is at its
 * switch-in of cw_T. Run 4's reverted design (spin on on_cpu under that
 * rq_lock) wedges CPU 0 in the tick; a correct design completes. */
static void test_switch_window_tick_forced(void)
{
    if (cpu_count < 4) {
        TEST_ASSERT(1);
        return;
    }
    switch_window_ticks_after_move = 2;
    bool b = cw_phase("B-forced(sleepers on cpu3, T to cpu3, 2 ticks after the move)",
                      3, 3, 2, 30);
    switch_window_ticks_after_move = 0;
    uart_printf("  switch_window B-forced: ticks seen after the last move=%d\n",
                switch_window_ticks_seen);
    TEST_ASSERT_TRUE(b);
    TEST_ASSERT_TRUE(switch_window_ticks_seen >= 2);
}
#endif /* CONFIG_SWITCH_WINDOW_TEST */

/*
 * Deterministic half of the #1213 fix: the zombie reaper's
 * task_destroy_gen() must leave a slot alone once its owner has destroyed
 * the recorded task and task_create has handed the slot to a new task,
 * even when the new task is itself TERMINATED. Also checks that
 * task_create replaces the previous occupant's TERMINATED inside its
 * task_lock section (a claimed slot never reads TERMINATED).
 */
static void slot_gen_noop(void *arg)
{
    (void)arg;
}

static void test_task_destroy_gen_skips_reused_slot(void)
{
    struct task *a = task_create("gen_a", slot_gen_noop, NULL);
    TEST_ASSERT_NOT_NULL(a);
    if (!a) {
        return;
    }
    TEST_ASSERT_EQUAL_UINT32(0, a->on_cpu);
    uint32_t gen_a = a->generation;
    uint32_t id_a = a->id;

    /* Never added to a run queue: terminate and destroy as an owner. */
    a->state = TASK_TERMINATED;
    task_destroy(a);
    TEST_ASSERT_EQUAL_UINT32(0, a->id);
    TEST_ASSERT_EQUAL_UINT32(gen_a + 1, a->generation);

    /* The next create takes the first free slot, normally the same one.
     * Another CPU's zombie reap can free a lower slot in between; then
     * the reuse half is not exercised this time (logged). */
    struct task *b = task_create("gen_b", slot_gen_noop, NULL);
    TEST_ASSERT_NOT_NULL(b);
    if (!b) {
        return;
    }
    if (b != a) {
        uart_printf("  gen test: slot not reused (a=%p b=%p); reuse half skipped\n",
                    (void *)a, (void *)b);
        b->state = TASK_TERMINATED;
        task_destroy(b);
        return;
    }
    TEST_ASSERT_TRUE(b->id != id_a);
    TEST_ASSERT_EQUAL_INT(TASK_READY, b->state);
    void *b_stack = b->stack_base;
    uint64_t b_sp = b->context.sp;
    TEST_ASSERT_NOT_NULL(b_stack);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)(uintptr_t)b->stack_top, b_sp);

    /* A reaper holding the old generation must not touch b, READY or
     * TERMINATED. */
    TEST_ASSERT_EQUAL_INT(0, task_destroy_gen(b, gen_a));
    b->state = TASK_TERMINATED;
    TEST_ASSERT_EQUAL_INT(0, task_destroy_gen(b, gen_a));
    TEST_ASSERT_TRUE(b->id != 0);
    TEST_ASSERT_TRUE(b->stack_base == b_stack);
    TEST_ASSERT_EQUAL_UINT64(b_sp, b->context.sp);

    /* With b's own generation the reaper reclaims it. */
    TEST_ASSERT_EQUAL_INT(1, task_destroy_gen(b, b->generation));
    TEST_ASSERT_EQUAL_UINT32(0, b->id);
}

/* ============================================================================
 * Latency and benchmark tests
 * ============================================================================ */

/*
 * Latency measurement tracking.
 * We measure wake-to-run latency for tasks on isolated vs non-isolated cores.
 */
#define LATENCY_SAMPLES 10
static volatile uint64_t latency_start_ns;
static volatile uint64_t latency_samples[LATENCY_SAMPLES];
static volatile int latency_sample_index = 0;

/* Task that measures wake-to-run latency */
static void latency_task_entry(void *arg)
{
    (void)arg;

    /* Record latency immediately on entry */
    uint64_t now = slm_get_time_ns();

    irq_flags_t flags = spin_lock_irqsave(&test_lock);
    if (latency_sample_index < LATENCY_SAMPLES) {
        latency_samples[latency_sample_index++] = now - latency_start_ns;
    }
    spin_unlock_irqrestore(&test_lock, flags);

    task_exit();
}

/*
 * Test: Pinned inference task shows consistent latency on isolated core
 *
 * Compares latency variance between:
 * 1. Task on isolated core (should have low variance)
 * 2. Task on non-isolated core (may have more variance due to interference)
 *
 * This is a functional test, not a hard pass/fail - it logs the results
 * for analysis.
 */
static void test_isolated_core_latency(void)
{
    /* Cross-CPU dispatch now works with SEVL+WFE idle loop */
    /* This test dispatches short-lived tasks to secondary CPUs.
     * Previously disabled due to a task_exit/schedule race (now fixed:
     * IRQ mask in task_exit prevents timer from interrupting between
     * state=TERMINATED and scheduler_remove_task). */
    if (cpu_count < 2) {
        TEST_ASSERT(1);
        return;
    }

    uint64_t isolated_sum = 0;
    uint64_t isolated_max = 0;
    uint64_t isolated_min = UINT64_MAX;
    int isolated_count = 0;

    uint64_t normal_sum = 0;
    uint64_t normal_max = 0;
    uint64_t normal_min = UINT64_MAX;
    int normal_count = 0;
    int wait_timeouts = 0;

    /*
     * Phase 1: Measure latency on isolated core
     */
    sched_isolate_core(1);

    for (int i = 0; i < LATENCY_SAMPLES; i++) {
        latency_sample_index = 0;

        struct task *t = task_create_with_priority("lat_iso",
            latency_task_entry, NULL, TASK_PRIORITY_HIGH);
        TEST_ASSERT_NOT_NULL(t);
        t->cpu_affinity = 1;  /* Pin to isolated core */

        /* Record start time and add task */
        latency_start_ns = slm_get_time_ns();
        scheduler_add_task(t);

        /* Wall-clock wait (#1215 helper), 1 s. Before #1213 was fixed
         * this was a 100-iteration count: long enough waits let the
         * tasks run, and CPU 1 then took the slot-reuse fault (#1213);
         * on Pi 5 the count expired before the task ran in almost every
         * iteration. Timeouts are counted and asserted after cleanup. */
        SLOT_TRACE(ST_TEST, t, 0x101, i, 0);       /* created + added */
        long long wait_rc = test_wait_task_terminated("iso_latency_isolated", t,
                                                      TEST_WAIT_S(1));
        if (wait_rc < 0) {
            wait_timeouts++;
        }
        SLOT_TRACE(ST_TEST, t, 0x201, i, wait_rc); /* wait returned */

        /* Record sample */
        if (latency_sample_index > 0) {
            uint64_t sample = latency_samples[0];
            isolated_sum += sample;
            isolated_count++;
            if (sample > isolated_max) isolated_max = sample;
            if (sample < isolated_min) isolated_min = sample;
        }

        /* On Pi 5 the isolated-core task can time out waiting to run.
         * task_destroy
         * silently refuses to reclaim non-TERMINATED tasks, so without
         * forced termination these leak into CPU 1's run queue and
         * then block later tests (notably test_multicore_basic) whose
         * tasks queue up behind them. scheduler_terminate_task sets
         * state=TERMINATED and dequeues atomically — safe to call on
         * a READY task that never ran. */
        if (t->state != TASK_TERMINATED) {
            scheduler_terminate_task(t);
        }
        SLOT_TRACE(ST_TEST, t, 0x301, i, 0);         /* about to destroy */
        task_destroy(t);
    }

    sched_unisolate_core(1);

    /*
     * Phase 2: Measure latency on non-isolated core
     */
    for (int i = 0; i < LATENCY_SAMPLES; i++) {
        latency_sample_index = 0;

        struct task *t = task_create_with_priority("lat_norm",
            latency_task_entry, NULL, TASK_PRIORITY_HIGH);
        TEST_ASSERT_NOT_NULL(t);
        t->cpu_affinity = 1;  /* Same core, but not isolated */

        latency_start_ns = slm_get_time_ns();
        scheduler_add_task(t);

        /* Wall-clock wait (#1215 helper), 1 s. Before #1213 was fixed
         * this was a 100-iteration count: long enough waits let the
         * tasks run, and CPU 1 then took the slot-reuse fault (#1213);
         * on Pi 5 the count expired before the task ran in almost every
         * iteration. Timeouts are counted and asserted after cleanup. */
        SLOT_TRACE(ST_TEST, t, 0x102, i, 0);       /* created + added */
        long long wait_rc = test_wait_task_terminated("iso_latency_normal", t,
                                                      TEST_WAIT_S(1));
        if (wait_rc < 0) {
            wait_timeouts++;
        }
        SLOT_TRACE(ST_TEST, t, 0x202, i, wait_rc); /* wait returned */

        if (latency_sample_index > 0) {
            uint64_t sample = latency_samples[0];
            normal_sum += sample;
            normal_count++;
            if (sample > normal_max) normal_max = sample;
            if (sample < normal_min) normal_min = sample;
        }

        /* Force-terminate a stuck task so task_destroy can reclaim it.
         * See comment on the isolated-phase timeout above. */
        if (t->state != TASK_TERMINATED) {
            scheduler_terminate_task(t);
        }
        SLOT_TRACE(ST_TEST, t, 0x302, i, 0);         /* about to destroy */
        task_destroy(t);
    }

    /*
     * Calculate and log results
     */
    uart_printf("  Samples collected: isolated=%d/%d, normal=%d/%d\n",
                isolated_count, LATENCY_SAMPLES, normal_count, LATENCY_SAMPLES);
    /* Every task must finish within its 1 s bound (#1213). */
    TEST_ASSERT_EQUAL_INT(0, wait_timeouts);

    if (isolated_count > 0 && normal_count > 0) {
        uint64_t isolated_avg = isolated_sum / (uint64_t)isolated_count;
        uint64_t isolated_range = isolated_max - isolated_min;
        uint64_t normal_avg = normal_sum / (uint64_t)normal_count;
        uint64_t normal_range = normal_max - normal_min;

        uart_printf("  Latency (isolated): avg=%lu ns, range=%lu ns (min=%lu, max=%lu)\n",
                    (unsigned long)isolated_avg, (unsigned long)isolated_range,
                    (unsigned long)isolated_min, (unsigned long)isolated_max);
        uart_printf("  Latency (normal):   avg=%lu ns, range=%lu ns (min=%lu, max=%lu)\n",
                    (unsigned long)normal_avg, (unsigned long)normal_range,
                    (unsigned long)normal_min, (unsigned long)normal_max);

        TEST_ASSERT(isolated_avg > 0);
        TEST_ASSERT(normal_avg > 0);

        /* Log whether isolation improved consistency (smaller range = better) */
        if (isolated_range < normal_range) {
            uart_puts("  Result: Isolated core shows more consistent latency\n");
        } else {
            uart_puts("  Result: Similar latency variance (expected on QEMU)\n");
        }
    } else {
        uart_puts("  Skipped: cross-CPU tasks did not complete within timeout\n");
        TEST_ASSERT(1);  /* Pass — timing-dependent, not a logic failure */
    }
}

/*
 * Benchmark: Measure context switch overhead
 *
 * Creates two tasks that yield back and forth, measuring the time
 * for N context switches.
 */
#define BENCH_CONTEXT_SWITCHES 100
static volatile int bench_switch_count = 0;
static volatile uint64_t bench_start_time = 0;
static volatile uint64_t bench_end_time = 0;
/* Increments made on a CPU other than 0 (#1233): must stay 0. */
static volatile int bench_off_cpu0 = 0;

/* Task A and B ping-pong yielding */
static void bench_switch_task(void *arg)
{
    int task_id = (int)(uintptr_t)arg;  /* 0 or 1 */

    while (bench_switch_count < BENCH_CONTEXT_SWITCHES) {
        TEST_RACE_WINDOW_LOOP();
        /* Re-check under the lock. Both tasks are pinned to CPU 0 (#1233),
         * so they no longer run at once on two CPUs, but a tick can still
         * preempt one between the unlocked loop test and this lock and let
         * the other increment: without the re-check both would increment
         * at 99 (count 101, run 4 C2). */
        irq_flags_t flags = spin_lock_irqsave(&test_lock);
        if (cpu_id() != 0) {
            bench_off_cpu0++;
        }
        if (bench_switch_count < BENCH_CONTEXT_SWITCHES) {
            bench_switch_count++;
            if (bench_switch_count >= BENCH_CONTEXT_SWITCHES) {
                bench_end_time = slm_get_time_ns();
            }
        }
        spin_unlock_irqrestore(&test_lock, flags);

        /* Yield to other task */
        if (bench_switch_count < BENCH_CONTEXT_SWITCHES) {
            yield();
        }
    }

    (void)task_id;
    task_exit();
}

static void test_benchmark_context_switch(void)
{
    /* Reset benchmark state */
    bench_switch_count = 0;
    bench_start_time = 0;
    bench_end_time = 0;
    bench_off_cpu0 = 0;
#if defined(CONFIG_RACE_INJECT)
    /* #1233 reproduction: 200 us between each loop test and the lock. */
    race_inject_arm(RI_S6_BENCH_LOOP, 200u, 1000u, RACE_INJECT_ANY_CPU);
#endif

    /* Create two tasks at same priority (will round-robin) */
    struct task *a = task_create_with_priority("bench_a",
        bench_switch_task, (void *)0, TASK_PRIORITY_HIGH);
    struct task *b = task_create_with_priority("bench_b",
        bench_switch_task, (void *)1, TASK_PRIORITY_HIGH);

    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);

    /* Record start time and begin */
    bench_start_time = slm_get_time_ns();

    /* Both tasks on CPU 0 (same as test task), pinned there (#1233): the
     * benchmark measures switches between two tasks on one CPU. Unpinned,
     * scheduler_add_task_to_cpu() also publishes each to CPU 0's steal
     * deque under WORK_STEALING, an idle CPU could take one, and the two
     * would then run at once on two CPUs instead of switching. */
    task_set_affinity(a, 0);
    task_set_affinity(b, 0);
    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(a, 0);
    scheduler_add_task_to_cpu(b, 0);
    irq_restore(flags);

    /* Wait for benchmark to complete.
     * Wall-clock bound, 1 s: the old count of yields with a short delay
     * lasted milliseconds, and a yield can run other tasks for milliseconds
     * (C1 run 2), so 1 s is the floor for a wait not measured on its own. */
    {
        struct task *const ts[] = { a, b };
        (void)sched_wait_all_terminated("bench_context", ts, 2, 10000, TEST_WAIT_S(1));
    }

    /* Calculate results */
    uint64_t total_time = bench_end_time - bench_start_time;
    uint64_t per_switch = total_time / BENCH_CONTEXT_SWITCHES;

    uart_printf("  Context switch benchmark: %d switches in %lu ns\n",
                BENCH_CONTEXT_SWITCHES, (unsigned long)total_time);
    uart_printf("  Average: %lu ns per switch (%lu µs)\n",
                (unsigned long)per_switch, (unsigned long)(per_switch / 1000));

#if defined(CONFIG_RACE_INJECT)
    race_inject_disarm(RI_S6_BENCH_LOOP);
#endif

    /* Test passes if benchmark completed */
    TEST_ASSERT_EQUAL_INT(BENCH_CONTEXT_SWITCHES, bench_switch_count);
    /* ... with every increment made on CPU 0 (#1233). */
    TEST_ASSERT_EQUAL_INT(0, bench_off_cpu0);
    TEST_ASSERT(per_switch > 0);

    /* Log assessment */
    if (per_switch < 10000) {
        uart_puts("  Assessment: Excellent (< 10 µs)\n");
    } else if (per_switch < 50000) {
        uart_puts("  Assessment: Good (< 50 µs)\n");
    } else if (per_switch < 100000) {
        uart_puts("  Assessment: Acceptable (< 100 µs)\n");
    } else {
        uart_puts("  Assessment: Needs optimization (> 100 µs)\n");
    }

    task_destroy(a);
    task_destroy(b);
}

/*
 * Benchmark: Measure scheduling overhead (pick_next_task + queue operations)
 *
 * Measures time to add/remove tasks from the run queue.
 * Note: Keep small to avoid exhausting task slots (MAX_TASKS=32).
 */
#define BENCH_QUEUE_OPS 8

static void test_benchmark_queue_operations(void)
{
    struct task *tasks[BENCH_QUEUE_OPS];
    uint64_t add_total = 0;
    uint64_t remove_total = 0;

    /* Pre-create all tasks */
    for (int i = 0; i < BENCH_QUEUE_OPS; i++) {
        tasks[i] = task_create_with_priority("bench_q", nop_entry, NULL,
            (i % 8));  /* Various priorities */
        unrun_note(tasks[i]);
        TEST_ASSERT_NOT_NULL(tasks[i]);
    }

    /* #1233 class: the tasks are queued unpinned on CPU 0. With only the
     * caller's IRQs masked another CPU could steal one, and one in a
     * thief's hands (off CPU 0's queue, not yet on the thief's) is missed
     * by scheduler_remove_task() and then destroyed while the thief queues
     * it (#1495). Both timed phases run inside one CPU fence, so the
     * measured add and remove are the same unpinned operations as before,
     * with no other CPU touching the queues. */
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("bench_q", SCHED_FENCE_TIMEOUT_US,
                                       &flags);
    if (fenced) {
        /* Benchmark: Add tasks to queue */
        uint64_t start = slm_get_time_ns();

        for (int i = 0; i < BENCH_QUEUE_OPS; i++) {
            scheduler_add_task_to_cpu(tasks[i], 0);
        }

        uint64_t end = slm_get_time_ns();
        add_total = end - start;
        TEST_RACE_WINDOW(RI_S6_QUEUE_BENCH);

        /* Benchmark: Remove tasks from queue */
        start = slm_get_time_ns();

        for (int i = 0; i < BENCH_QUEUE_OPS; i++) {
            scheduler_remove_task(tasks[i]);
        }

        end = slm_get_time_ns();
        remove_total = end - start;
        fenced = test_cpu_fence_end(flags);
    }

    /* Clean up */
    bool unrun = true;
    for (int i = 0; i < BENCH_QUEUE_OPS; i++) {
        unrun &= reap_unrun(tasks[i], 0u);
    }
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);

    /* Report results */
    uint64_t add_per_op = add_total / BENCH_QUEUE_OPS;
    uint64_t remove_per_op = remove_total / BENCH_QUEUE_OPS;

    uart_printf("  Queue operation benchmark (%d ops):\n", BENCH_QUEUE_OPS);
    uart_printf("    Add:    %lu ns total, %lu ns per op\n",
                (unsigned long)add_total, (unsigned long)add_per_op);
    uart_printf("    Remove: %lu ns total, %lu ns per op\n",
                (unsigned long)remove_total, (unsigned long)remove_per_op);

    /* Test passes if operations completed */
    TEST_ASSERT(add_per_op > 0);
    TEST_ASSERT(remove_per_op > 0);
}

/* ============================================================================
 * Timer Basic Tests (TEST-L6)
 * ============================================================================ */

/*
 * Test: timer_get_count() returns a non-zero value after boot.
 */
static void test_timer_counter_readable(void)
{
    uint64_t count = timer_get_count();
    /* Counter should be non-zero after boot */
    TEST_ASSERT_TRUE(count > 0);
}

/*
 * Test: Two consecutive reads show the counter advancing (or not going backwards).
 */
static void test_timer_counter_advances(void)
{
    uint64_t a = timer_get_count();
    /* Small delay */
    for (volatile int i = 0; i < 10000; i++) {
        /* spin */
    }
    uint64_t b = timer_get_count();
    /* Counter should advance (or at minimum not go backwards) */
    TEST_ASSERT_TRUE(b >= a);
}

/*
 * Test: timer_get_frequency() returns a reasonable value.
 */
static void test_timer_frequency_reasonable(void)
{
    uint64_t freq = timer_get_frequency();
    /* Timer frequency should be between 1 MHz and 100 GHz */
    TEST_ASSERT_TRUE(freq >= 1000000);
    TEST_ASSERT_TRUE(freq <= 100000000000ULL);
}

/*
 * Regression test: Timer uses physical timer IRQ 30 (PPI 14).
 * Previously used virtual timer IRQ 27 (PPI 11). Linux kernel and
 * Circle both use the physical timer at EL1.
 */
static void test_timer_irq_is_physical(void)
{
    /* TIMER_IRQ is defined in platform.h as 30 for all platforms */
    TEST_ASSERT_EQUAL_INT(30, TIMER_IRQ);
}

/*
 * #647 superseded #137's collision-pinning test — the
 * resched_trampoline's MPIDR fold has been replaced with a
 * cpu_logical_map[] lookup that is correct on dual-cluster Jetson.
 * Coverage moved to test_mpidr_lookup.c.
 */

#if !defined(PLATFORM_X86_64)
#include "gic.h"

/*
 * Unit tests for the GIC handler registration table (#204 follow-up).
 *
 * The table is shared state — the virtio-net driver has already
 * registered a handler during platform init. These tests use IRQ
 * numbers outside the normal SPI range that drivers would pick
 * (0x300+) so they can't collide with any real registration.
 */

static void test_gic_noop_handler(void) { /* never invoked */ }
static void test_gic_noop_handler_2(void) { /* never invoked */ }

/*
 * Test: register + lookup round-trips the exact handler pointer.
 *
 * TEST_ASSERT_EQUAL_PTR is avoided throughout because Unity casts
 * through (void *), and C23 -Wpedantic (used in this codebase) treats
 * function-pointer-to-object-pointer conversion as an error. Compare
 * the function pointers directly with TEST_ASSERT_TRUE instead.
 */
static void test_gic_register_lookup_roundtrip(void)
{
    const uint32_t irq = 0x300;
    TEST_ASSERT_EQUAL_INT(0, gic_register_handler(irq, test_gic_noop_handler));
    TEST_ASSERT_TRUE(gic_lookup_handler(irq) == test_gic_noop_handler);

    /* Clean up so later tests in this suite start from a known state. */
    TEST_ASSERT_EQUAL_INT(0, gic_unregister_handler(irq));
}

/*
 * Test: lookup for an unregistered IRQ returns NULL.
 */
static void test_gic_lookup_miss_returns_null(void)
{
    TEST_ASSERT_TRUE(gic_lookup_handler(0x3FE) == NULL);
}

/*
 * Test: registering with a NULL handler is rejected.
 * The table treats NULL entries as free slots, so accepting NULL
 * would corrupt the free-slot invariant.
 */
static void test_gic_register_null_rejected(void)
{
    TEST_ASSERT_EQUAL_INT(-1, gic_register_handler(0x301, NULL));
    TEST_ASSERT_TRUE(gic_lookup_handler(0x301) == NULL);
}

/*
 * Test: unregister then re-register reuses the same slot cleanly.
 * Guards against a "slot not freed" leak on teardown that would
 * eventually exhaust the 16-entry table.
 */
static void test_gic_unregister_frees_slot(void)
{
    const uint32_t irq = 0x302;
    TEST_ASSERT_EQUAL_INT(0, gic_register_handler(irq, test_gic_noop_handler));
    TEST_ASSERT_EQUAL_INT(0, gic_unregister_handler(irq));
    TEST_ASSERT_TRUE(gic_lookup_handler(irq) == NULL);

    /* Second registration with a different handler should succeed —
     * proves the first registration's slot was actually freed. */
    TEST_ASSERT_EQUAL_INT(0, gic_register_handler(irq, test_gic_noop_handler_2));
    TEST_ASSERT_TRUE(gic_lookup_handler(irq) == test_gic_noop_handler_2);

    TEST_ASSERT_EQUAL_INT(0, gic_unregister_handler(irq));
}

/*
 * Test: unregister on a never-registered IRQ returns -1 without
 * disturbing the table.
 */
static void test_gic_unregister_miss(void)
{
    TEST_ASSERT_EQUAL_INT(-1, gic_unregister_handler(0x3FD));
}
#endif /* !PLATFORM_X86_64 */

/*
 * #171: slm_time_ticks_to_ns must not overflow for realistic uptimes
 * on any supported timer frequency. The naive `ticks * 1e9 / freq`
 * wraps on x86-64 TSC (~3.4 GHz) after roughly 5.4 seconds.
 */
static void test_slm_time_ticks_to_ns_no_overflow(void)
{
    extern uint64_t slm_time_ticks_to_ns(uint64_t ticks, uint64_t freq);

    /* Sanity: zero ticks is zero nanoseconds, any freq. */
    TEST_ASSERT_EQUAL_UINT64(0, slm_time_ticks_to_ns(0, 62500000ULL));
    TEST_ASSERT_EQUAL_UINT64(0, slm_time_ticks_to_ns(0, 3400000000ULL));
    /* Zero freq → zero (defensive — slm_get_time_ns short-circuits). */
    TEST_ASSERT_EQUAL_UINT64(0, slm_time_ticks_to_ns(1000, 0));

    /* QEMU virt: 62.5 MHz, fast path (1e9 / 62.5e6 = 16 ns/tick). */
    TEST_ASSERT_EQUAL_UINT64(16ULL, slm_time_ticks_to_ns(1, 62500000ULL));
    TEST_ASSERT_EQUAL_UINT64(1000000000ULL,
        slm_time_ticks_to_ns(62500000ULL, 62500000ULL));

    /* x86-64 TSC ~3.4 GHz, general path with remainder.
     * 10 seconds of uptime = 3.4e10 ticks; naive multiply would
     * have overflowed u64 past 5.4 s. Post-fix the value must
     * match 10e9 ns within the per-second rounding slop of the
     * frac-tick division (< freq ns per integer second). */
    uint64_t tsc_freq = 3400000000ULL;
    uint64_t ns_10s = slm_time_ticks_to_ns(10ULL * tsc_freq, tsc_freq);
    TEST_ASSERT_TRUE(ns_10s >= 9999999900ULL && ns_10s <= 10000000100ULL);

    /* 60 seconds at the same TSC — well past the 5.4 s overflow
     * boundary reported in #171. Monotonicity and magnitude must
     * both hold. */
    uint64_t ns_60s = slm_time_ticks_to_ns(60ULL * tsc_freq, tsc_freq);
    TEST_ASSERT_TRUE(ns_60s > ns_10s);
    TEST_ASSERT_TRUE(ns_60s >= 59999999400ULL && ns_60s <= 60000000600ULL);

    /* Monotonicity across a tick boundary at high uptime. */
    uint64_t big = 100ULL * tsc_freq + 12345ULL;
    TEST_ASSERT_TRUE(
        slm_time_ticks_to_ns(big + 1, tsc_freq) >=
        slm_time_ticks_to_ns(big, tsc_freq));
}

/* ============================================================================
 * Spinlock Hardware Mode Tests (post-MMU)
 *
 * These tests run after vmm_init() has enabled the MMU and set
 * spinlock_hw_enabled=1. They verify hardware spinlocks (ldaxr/stxr)
 * work correctly, unlike the smp.c tests which run pre-MMU in
 * barrier-only mode.
 * ============================================================================ */

#if !defined(SPINLOCK_SKIP_LOCKING)
extern volatile int spinlock_hw_enabled;
#endif

/*
 * Test: spinlock_hw_enabled is 1 after boot (VMM has initialized).
 */
static void test_spinlock_hw_enabled_after_boot(void)
{
#if !defined(SPINLOCK_SKIP_LOCKING)
    TEST_ASSERT_EQUAL_INT(1, spinlock_hw_enabled);
#else
    TEST_IGNORE_MESSAGE("SPINLOCK_SKIP_LOCKING active, no runtime flag");
#endif
}

/*
 * Test: Hardware spin_lock actually sets lock value to 1.
 * This test runs post-MMU so it exercises real ldaxr/stxr.
 */
static void test_spinlock_hw_acquire_release(void)
{
    spinlock_t lock = SPINLOCK_INIT;

    TEST_ASSERT_EQUAL_INT(0, lock.lock);

    spin_lock(&lock);
#if !defined(SPINLOCK_SKIP_LOCKING)
    /* With hardware spinlocks, lock.lock should be 1 */
    TEST_ASSERT_EQUAL_INT(1, lock.lock);
#endif

    spin_unlock(&lock);
    TEST_ASSERT_EQUAL_INT(0, lock.lock);
}

/*
 * Test: Hardware spin_trylock returns 0 when lock is held.
 */
static void test_spinlock_hw_trylock_contention(void)
{
    spinlock_t lock = SPINLOCK_INIT;

    spin_lock(&lock);

    /* trylock should fail since lock is held */
    int result = spin_trylock(&lock);
#if !defined(SPINLOCK_SKIP_LOCKING)
    TEST_ASSERT_EQUAL_INT(0, result);
#else
    (void)result;
    TEST_IGNORE_MESSAGE("SPINLOCK_SKIP_LOCKING: trylock always succeeds");
#endif

    spin_unlock(&lock);
}

/*
 * Test: IRQ-safe spinlock works in hardware mode.
 */
static void test_spinlock_hw_irqsafe(void)
{
    spinlock_t lock = SPINLOCK_INIT;

    irq_flags_t flags = spin_lock_irqsave(&lock);

#if !defined(SPINLOCK_SKIP_LOCKING)
    /* Lock should be held */
    TEST_ASSERT_EQUAL_INT(1, lock.lock);
#endif

    spin_unlock_irqrestore(&lock, flags);
    TEST_ASSERT_EQUAL_INT(0, lock.lock);
}

/* ============================================================================
 * SMP: MPIDR Encoding and Secondary MMU Tests
 * ============================================================================ */

/*
 * Test: cpu_logical_map has correct MPIDR encoding for this platform.
 */
static void test_cpu_logical_map_encoding(void)
{
    extern uint64_t cpu_logical_map[];
    extern uint32_t cpu_count;

    /* CPU 0 should match the boot CPU's actual MPIDR */
    uint64_t boot_mpidr = cpu_get_mpidr() & MPIDR_AFF_MASK;
    TEST_ASSERT_EQUAL_HEX64(boot_mpidr, cpu_logical_map[0]);

    /* Verify map has at least 1 entry */
    TEST_ASSERT_TRUE(cpu_count >= 1);

#if defined(PLATFORM_RASPI5)
    /* Pi 5: Aff1 encoding — each CPU ID shifted left by 8 */
    if (cpu_count >= 2) {
        TEST_ASSERT_EQUAL_HEX64(0x100, cpu_logical_map[1]);
    }
    if (cpu_count >= 3) {
        TEST_ASSERT_EQUAL_HEX64(0x200, cpu_logical_map[2]);
    }
    if (cpu_count >= 4) {
        TEST_ASSERT_EQUAL_HEX64(0x300, cpu_logical_map[3]);
    }
#elif defined(PLATFORM_QEMU_VIRT)
    /* QEMU: Aff0 encoding — sequential */
    if (cpu_count >= 2) {
        TEST_ASSERT_EQUAL_HEX64(1, cpu_logical_map[1]);
    }
    if (cpu_count >= 3) {
        TEST_ASSERT_EQUAL_HEX64(2, cpu_logical_map[2]);
    }
#endif
}

/*
 * Test: cpu_record_current_el / cpu_get_current_el round-trip + bounds.
 * Smoke-tests the per-CPU EL diagnostic API (#683 PR-3) — by the time
 * the test suite runs, smp_init has already recorded CPU 0's EL into
 * the per-CPU NC slot, so cpu_get_current_el(0) must return a real
 * CurrentEL value (one of 4/8/0xC depending on platform), never the
 * sentinel.
 */
static void test_cpu_current_el_recorded(void)
{
#if defined(PLATFORM_X86_64)
    /* x86 has no exception-level concept; the API in
     * kernel/arch/x86_64/platform_x86.c is a no-op stub that always
     * returns CPU_EL_NOT_RECORDED. The "slot populated" assertion
     * below would fail there, so skip on x86. */
    TEST_IGNORE_MESSAGE("CurrentEL is ARM-only; x86 stub returns sentinel");
#else
    /* CPU 0 must have its EL recorded by smp_init — non-sentinel. */
    uint64_t cpu0_el = cpu_get_current_el(0);
    TEST_ASSERT_TRUE(cpu0_el != CPU_EL_NOT_RECORDED);

    /* Decode bits [3:2] — must be a valid EL number 0..3 (0xC = EL2,
     * 4 = EL1, etc). Anything outside this range means we read garbage. */
    unsigned el = (unsigned)((cpu0_el >> 2) & 0x3);
    TEST_ASSERT_TRUE(el <= 3);

    /* Out-of-range CPU id returns the sentinel — exercises the bounds
     * check in cpu_get_current_el. Using MAX_CPUS deliberately. */
    TEST_ASSERT_EQUAL_HEX64(CPU_EL_NOT_RECORDED, cpu_get_current_el(MAX_CPUS));
    TEST_ASSERT_EQUAL_HEX64(CPU_EL_NOT_RECORDED, cpu_get_current_el(0xFFFFFFFF));

    /* Re-record CPU 0 — should be idempotent (same CurrentEL). */
    uint64_t before = cpu_get_current_el(0);
    cpu_record_current_el(0);
    TEST_ASSERT_EQUAL_HEX64(before, cpu_get_current_el(0));

    /* cpu_record_current_el(MAX_CPUS) is a no-op — must not corrupt
     * adjacent slots or panic. */
    cpu_record_current_el(MAX_CPUS);
    cpu_record_current_el(0xFFFFFFFF);
    TEST_ASSERT_EQUAL_HEX64(before, cpu_get_current_el(0));
#endif
}

/*
 * Test: secondary_mmu_ttbr is set after VMM init (used by secondary CPUs).
 */
static void test_secondary_mmu_ttbr_set(void)
{
#if !defined(SPINLOCK_SKIP_LOCKING)
    extern volatile uint64_t secondary_mmu_ttbr;
    extern volatile uint64_t secondary_mmu_mair;
    extern volatile uint64_t secondary_mmu_tcr;

    /* These should be non-zero after vmm_init */
    TEST_ASSERT_TRUE(secondary_mmu_ttbr != 0);
    TEST_ASSERT_TRUE(secondary_mmu_mair != 0);
    TEST_ASSERT_TRUE(secondary_mmu_tcr != 0);
#if !defined(PLATFORM_X86_64)
    /* ...and equal to what CPU 0 runs with, so a secondary that reads
     * them from DRAM (smp_boot.S, MMU off; smp_init cleans them to the
     * PoC first, #1193 audit D1) builds the same translation regime. */
    {
        uint64_t ttbr1, mair, tcr;
        __asm__ volatile("mrs %0, ttbr1_el1" : "=r"(ttbr1));
        __asm__ volatile("mrs %0, mair_el1" : "=r"(mair));
        __asm__ volatile("mrs %0, tcr_el1" : "=r"(tcr));
        TEST_ASSERT_EQUAL_HEX64(ttbr1, secondary_mmu_ttbr);
        TEST_ASSERT_EQUAL_HEX64(mair, secondary_mmu_mair);
        TEST_ASSERT_EQUAL_HEX64(tcr, secondary_mmu_tcr);
    }
#endif
#else
    TEST_IGNORE_MESSAGE("SPINLOCK_SKIP_LOCKING: secondary MMU vars not defined");
#endif
}

/* ============================================================================
 * SMP: Multi-Core Online Verification
 * ============================================================================ */

/*
 * Test: All configured CPUs are online after boot.
 * After smp_init() completes, cpus_online should equal cpu_count.
 */
static void test_all_cpus_online(void)
{
    extern volatile uint32_t cpus_online;
    extern uint32_t cpu_count;
    smp_mb();
    smp_mb();
    TEST_ASSERT_EQUAL_INT(cpu_count, cpus_online);
}

/*
 * Test: Each CPU's per_cpu online flag is set.
 * Verifies that every entry in cpu_data[] up to cpu_count has online==true.
 */
static void test_cpu_data_online_flags(void)
{
    extern struct per_cpu cpu_data[];
    extern uint32_t cpu_count;
    for (uint32_t i = 0; i < cpu_count; i++) {
        smp_mb();
        TEST_ASSERT_TRUE(cpu_data[i].online);
    }
}

/*
 * Test: CPU 0 is the boot CPU.
 * The test suite runs on the primary core, which should be logical CPU 0.
 */
static void test_boot_cpu_is_cpu0(void)
{
    TEST_ASSERT_EQUAL_INT(0, cpu_id());
}

/*
 * Test: cpus_online counter matches per-CPU online flags.
 * Verifies consistency between the global counter and per-CPU structs.
 * (Once also a check for a DC CIVAC writeback of a stale cpu_data[]
 * line; the cache maintenance is gone with #1193.)
 */
static void test_cpus_online_matches_flags(void)
{
    extern struct per_cpu cpu_data[];
    extern volatile uint32_t cpus_online;
    extern uint32_t cpu_count;

    smp_mb();
    uint32_t counter = cpus_online;
    uint32_t flags_count = 0;

    for (uint32_t i = 0; i < cpu_count; i++) {
        smp_mb();
        if (cpu_data[i].online) {
            flags_count++;
        }
    }

    TEST_ASSERT_EQUAL_UINT32(counter, flags_count);
}

/*
 * Test: Per-CPU struct fields are consistent after boot.
 * Verifies that cpu_data[i] has correct cpu_id and valid mpidr after
 * secondary boot, with neighbouring per_cpu structs sharing cachelines.
 */
static void test_cpu_data_fields_consistent(void)
{
    extern struct per_cpu cpu_data[];
    extern uint32_t cpu_count;
    extern uint64_t cpu_logical_map[];

    for (uint32_t i = 0; i < cpu_count; i++) {
        smp_mb();

        TEST_ASSERT_EQUAL_UINT32(i, cpu_data[i].cpu_id);
        TEST_ASSERT_EQUAL_HEX64(cpu_logical_map[i], cpu_data[i].mpidr);
        TEST_ASSERT_TRUE(cpu_data[i].online);
        TEST_ASSERT_TRUE(cpu_data[i].stack_top != NULL);
    }
}

/* ============================================================================
 * SPSC Ring Buffer: Tests the algorithm used by UART IRQ RX path
 * ============================================================================ */

/* Local ring buffer matching uart_rp1.c implementation */
#define TEST_RB_SIZE 16  /* Small power-of-2 for testing wraps */

static volatile uint8_t  test_rb_buf[TEST_RB_SIZE];
static volatile uint32_t test_rb_head;
static volatile uint32_t test_rb_tail;

static void test_rb_reset(void) {
    test_rb_head = 0;
    test_rb_tail = 0;
}

/* Producer (mimics ISR): returns 1 if inserted, 0 if full */
static int test_rb_put(uint8_t ch) {
    uint32_t next = (test_rb_head + 1) & (TEST_RB_SIZE - 1);
    if (next == test_rb_tail) return 0;  /* Full */
    test_rb_buf[test_rb_head] = ch;
    test_rb_head = next;
    return 1;
}

/* Consumer (mimics uart_getc): returns char or -1 if empty */
static int test_rb_get(void) {
    if (test_rb_head == test_rb_tail) return -1;  /* Empty */
    uint8_t ch = test_rb_buf[test_rb_tail];
    test_rb_tail = (test_rb_tail + 1) & (TEST_RB_SIZE - 1);
    return ch;
}

/*
 * Test: Empty ring buffer returns no data.
 */
static void test_ringbuf_empty(void)
{
    test_rb_reset();
    TEST_ASSERT_EQUAL_INT(-1, test_rb_get());
    TEST_ASSERT_EQUAL_UINT32(0, test_rb_head);
    TEST_ASSERT_EQUAL_UINT32(0, test_rb_tail);
}

/*
 * Test: Basic put/get maintains FIFO order.
 */
static void test_ringbuf_fifo_order(void)
{
    test_rb_reset();
    TEST_ASSERT_EQUAL_INT(1, test_rb_put('A'));
    TEST_ASSERT_EQUAL_INT(1, test_rb_put('B'));
    TEST_ASSERT_EQUAL_INT(1, test_rb_put('C'));

    TEST_ASSERT_EQUAL_INT('A', test_rb_get());
    TEST_ASSERT_EQUAL_INT('B', test_rb_get());
    TEST_ASSERT_EQUAL_INT('C', test_rb_get());
    TEST_ASSERT_EQUAL_INT(-1, test_rb_get());  /* Empty */
}

/*
 * Test: Buffer full rejects new data (capacity = size - 1).
 */
static void test_ringbuf_full(void)
{
    test_rb_reset();

    /* Fill to capacity (size - 1 entries usable) */
    for (int i = 0; i < TEST_RB_SIZE - 1; i++) {
        TEST_ASSERT_EQUAL_INT(1, test_rb_put((uint8_t)i));
    }

    /* One more should fail */
    TEST_ASSERT_EQUAL_INT(0, test_rb_put(0xFF));

    /* Drain and verify order */
    for (int i = 0; i < TEST_RB_SIZE - 1; i++) {
        TEST_ASSERT_EQUAL_INT(i, test_rb_get());
    }
    TEST_ASSERT_EQUAL_INT(-1, test_rb_get());
}

/*
 * Test: Wrap-around works correctly when head/tail cross buffer boundary.
 */
static void test_ringbuf_wrap(void)
{
    test_rb_reset();

    /* Fill and drain several times to force wrap-around */
    for (int round = 0; round < 5; round++) {
        for (int i = 0; i < TEST_RB_SIZE - 1; i++) {
            TEST_ASSERT_EQUAL_INT(1, test_rb_put((uint8_t)(round * 10 + i)));
        }
        for (int i = 0; i < TEST_RB_SIZE - 1; i++) {
            TEST_ASSERT_EQUAL_INT(round * 10 + i, test_rb_get());
        }
        TEST_ASSERT_EQUAL_INT(-1, test_rb_get());
    }
}

/*
 * Test: Interleaved put/get (streaming pattern).
 */
static void test_ringbuf_interleaved(void)
{
    test_rb_reset();

    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_EQUAL_INT(1, test_rb_put((uint8_t)(i & 0xFF)));
        int ch = test_rb_get();
        TEST_ASSERT_EQUAL_INT(i & 0xFF, ch);
    }
    TEST_ASSERT_EQUAL_INT(-1, test_rb_get());
}

/* ============================================================================
 * Sleep: Timer-driven sleep tests
 * ============================================================================ */

enum sleep_verdict { SLEEP_IN_TIME, SLEEP_TOO_SHORT, SLEEP_TOO_LONG };

#if defined(PLATFORM_QEMU_VIRT)
#define SLEEP_ATTEMPTS 30
#else
#define SLEEP_ATTEMPTS 1
#endif

/*
 * Run @sleep and check that it takes min_ms to max_ms.
 *
 * On QEMU the counter runs on while a busy host keeps a vCPU off the CPU,
 * and that vCPU takes no ticks (#1754). So a late sleep is measured again:
 * one that is really too long is late every time. If the host stops all of
 * QEMU over and over, no attempt can be in time. That is the case when no
 * CPU took as many ticks as fit in max_ms, so that none could have woken the
 * sleeper; five such attempts, and more than half of all, are accepted. Lost
 * ticks would hide a tick programmed too far ahead, so that is checked too.
 */
static enum sleep_verdict time_sleep(void (*sleep)(void), uint32_t min_ms,
                                     uint32_t max_ms)
{
    int stopped = 0;            /* attempts in which no CPU ticked on */
    for (int attempt = 1; attempt <= SLEEP_ATTEMPTS; attempt++) {
        uint32_t tick0[MAX_CPUS];
        uint64_t before = slm_get_time_ns();
        for (uint32_t c = 0; c < cpu_count; c++) {
            tick0[c] = sched_diag[c].tick;
        }
        sleep();
        uint32_t ticks = 0;                 /* the most any CPU took */
        for (uint32_t c = 0; c < cpu_count; c++) {
            uint32_t n = sched_diag[c].tick - tick0[c];
            ticks = n > ticks ? n : ticks;
        }
        uint64_t elapsed_ms = (slm_get_time_ns() - before) / 1000000;

        if (elapsed_ms < min_ms) {
            return SLEEP_TOO_SHORT;
        }
        bool tick_is_far = false;
#if defined(PLATFORM_QEMU_VIRT)
        int64_t to_next;
        __asm__ volatile("mrs %0, cntp_tval_el0" : "=r"(to_next));
        tick_is_far = (int32_t)to_next > (int64_t)(timer_get_frequency() / TIMER_HZ);
        stopped += ticks < max_ms * TIMER_HZ / 1000u ? 1 : 0;
#endif
        if (!tick_is_far && (elapsed_ms <= max_ms ||
                             (stopped >= 5 && 2 * stopped > attempt))) {
            return SLEEP_IN_TIME;
        }
        uart_printf("[sleep] %lu ms, limit %u ms; no CPU took more than %u ticks%s\n",
                    (unsigned long)elapsed_ms, max_ms, ticks,
                    tick_is_far ? "; the next tick is too far ahead" : "");
        if (tick_is_far) {
            return SLEEP_TOO_LONG;
        }
    }
    return SLEEP_TOO_LONG;
}

/*
 * Test: sleep_ms(0) returns immediately without blocking.
 *
 * The shortest of 20 calls counts: a busy host can stop the vCPU inside
 * one call, not inside each of them.
 */
static void test_sleep_zero_returns_immediately(void)
{
    uint64_t shortest_us = UINT64_MAX;
    for (int i = 0; i < 20; i++) {
        uint64_t before = slm_get_time_ns();
        sleep_ms(0);
        uint64_t us = (slm_get_time_ns() - before) / 1000;
        shortest_us = us < shortest_us ? us : shortest_us;
    }

    /* Should complete in well under 1ms */
    TEST_ASSERT_MESSAGE(shortest_us < 1000, "sleep_ms(0) took > 1ms");
}

/*
 * Test: sleep_ms blocks for approximately the requested duration.
 * Timer tick is 10ms, so sleep_ms(50) should sleep ~50ms (5 ticks).
 */
static void sleep_50_ms(void) { sleep_ms(50); }

static void test_sleep_ms_duration(void)
{
    /* At least 40ms (allowing for tick alignment), and no more than 80ms
     * (50ms + 2 extra ticks tolerance) */
    enum sleep_verdict v = time_sleep(sleep_50_ms, 40, 80);
    TEST_ASSERT_MESSAGE(v != SLEEP_TOO_SHORT, "sleep_ms(50) woke too early");
    TEST_ASSERT_MESSAGE(v != SLEEP_TOO_LONG, "sleep_ms(50) woke too late");
}

/*
 * Test: sleep_ms with a short duration (1 tick or less).
 * sleep_ms(5) should wake on the next tick (~10ms).
 */
static void sleep_5_ms(void) { sleep_ms(5); }

static void test_sleep_ms_short(void)
{
    /* Should wake within ~20ms (at most 2 ticks) */
    TEST_ASSERT_MESSAGE(time_sleep(sleep_5_ms, 0, 30) == SLEEP_IN_TIME,
                        "sleep_ms(5) took > 30ms");
}

/*
 * Test: sleep_us works for microsecond-level durations.
 * Since timer tick is 10ms, sub-tick sleeps wake on next tick.
 */
static void sleep_1000_us(void) { sleep_us(1000); }    /* 1ms = sub-tick */

static void test_sleep_us_wakes_on_tick(void)
{
    /* Should wake within ~20ms (next tick or two) */
    TEST_ASSERT_MESSAGE(time_sleep(sleep_1000_us, 0, 30) == SLEEP_IN_TIME,
                        "sleep_us(1000) took > 30ms");
}

/*
 * Test: Multiple sequential sleeps accumulate correctly.
 */
static void sleep_30_ms_twice(void)
{
    sleep_ms(30);
    sleep_ms(30);
}

static void test_sleep_sequential(void)
{
    /* Two 30ms sleeps should total ~60ms, allow 40-100ms range */
    enum sleep_verdict v = time_sleep(sleep_30_ms_twice, 40, 100);
    TEST_ASSERT_MESSAGE(v != SLEEP_TOO_SHORT, "Sequential sleeps too short");
    TEST_ASSERT_MESSAGE(v != SLEEP_TOO_LONG, "Sequential sleeps too long");
}

/*
 * Test: Task state is TASK_RUNNING after waking from sleep.
 * Verifies that the sleep/wake cycle restores the task properly.
 */
static void test_sleep_task_state_restored(void)
{
    struct task *current = task_current();
    TEST_ASSERT_NOT_NULL(current);

    /* Before sleep, should be RUNNING */
    TEST_ASSERT_EQUAL(TASK_RUNNING, current->state);

    sleep_ms(10);

    /* After wake, should be RUNNING again */
    TEST_ASSERT_EQUAL(TASK_RUNNING, current->state);

    /* wake_time should be cleared */
    TEST_ASSERT_EQUAL_UINT64(0, current->wake_time_ns);
}

/* ============================================================================
 * Cross-CPU Dispatch Infrastructure Tests
 * ============================================================================ */

/*
 * Test: cpu_id() returns the correct logical ID for the boot CPU.
 * On Pi 5, this validates the hardcoded MPIDR table (Aff1 encoding).
 * On QEMU, this validates the dynamic cpu_logical_map lookup.
 */
static void test_cpu_id_returns_correct_value(void)
{
    /* Boot CPU should always be 0 */
    TEST_ASSERT_EQUAL_UINT32(0, cpu_id());

    /* cpu_logical_id with boot CPU's MPIDR should return 0 */
    uint64_t mpidr = cpu_get_mpidr();
    int logical = cpu_logical_id(mpidr);
    TEST_ASSERT_EQUAL_INT(0, logical);

#if defined(PLATFORM_RASPI5)
    /* Pi 5 hardcoded table: verify all 4 entries */
    TEST_ASSERT_EQUAL_INT(0, cpu_logical_id(0x000));
    TEST_ASSERT_EQUAL_INT(1, cpu_logical_id(0x100));
    TEST_ASSERT_EQUAL_INT(2, cpu_logical_id(0x200));
    TEST_ASSERT_EQUAL_INT(3, cpu_logical_id(0x300));
    /* Invalid MPIDR should return -1 */
    TEST_ASSERT_EQUAL_INT(-1, cpu_logical_id(0x400));
    TEST_ASSERT_EQUAL_INT(-1, cpu_logical_id(0x001));
#endif
}

/*
 * Test: find_target_cpu() distributes tasks across CPUs.
 * The round-robin should NOT always return 0 when all queues are empty.
 *
 * Hits are counted for every CPU (MAX_CPUS), not only CPUs 0 to 3: on
 * Jetson's six CPUs a pick of CPU 4 or 5 was dropped (#1272). Nothing is
 * asserted while IRQs are masked or a task is queued (#512); the checks
 * run after every task is removed and IRQs are restored.
 */
static void test_round_robin_distributes_tasks(void)
{
    extern uint32_t cpu_count;
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Single CPU — round-robin not applicable");
    }

    /* Create and dispatch 4 tasks via scheduler_add_task (uses find_target_cpu).
     * #1233: the reads are taken inside a CPU fence. Masking IRQs on the
     * caller alone does not stop another CPU from stealing a task before
     * assigned_cpu is read, and a steal can satisfy `cpus_used >= 2` on
     * its own. Tasks are created before the fence (task_create may not
     * run inside it). */
    uint32_t cpu_hits[MAX_CPUS] = {0};
    struct task *tasks[4] = {NULL, NULL, NULL, NULL};
    uint32_t queued_on[4] = {UNRUN_ANY_CPU, UNRUN_ANY_CPU, UNRUN_ANY_CPU,
                             UNRUN_ANY_CPU};
    int created = 0;
    for (int i = 0; i < 4; i++) {
        struct task *t = task_create("rr_test", nop_entry, NULL);
        unrun_note(t);
        if (t == NULL) {
            break;
        }
        tasks[created++] = t;
    }
    irq_flags_t rr_flags;
    bool fenced = created == 4 &&
        test_cpu_fence_begin("rr_test", SCHED_FENCE_TIMEOUT_US, &rr_flags);
    if (fenced) {
        for (int i = 0; i < created; i++) {
            scheduler_add_task(tasks[i]);
            queued_on[i] = tasks[i]->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_ROUND_ROBIN);
            uint32_t assigned = tasks[i]->assigned_cpu;
            if (assigned < MAX_CPUS) cpu_hits[assigned]++;
            scheduler_remove_task(tasks[i]);
        }
        fenced = test_cpu_fence_end(rr_flags);
    }
    bool unrun = true;
    for (int i = 0; i < created; i++) {
        unrun &= reap_unrun(tasks[i], queued_on[i]);
    }

    TEST_ASSERT_MESSAGE(created == 4, "task_create failed");
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    /* At least 2 different CPUs should have been selected */
    int cpus_used = 0;
    for (int i = 0; i < MAX_CPUS; i++) {
        if (cpu_hits[i] > 0) cpus_used++;
    }
    TEST_ASSERT_MESSAGE(cpus_used >= 2,
        "Round-robin should distribute across multiple CPUs");
}

/*
 * Test: scheduler_start() takes a cpu parameter (API change validation).
 * This is a compile-time test — if the signature is wrong, this won't compile.
 * At runtime, verify the function declaration matches expectations.
 */
static void test_scheduler_start_accepts_cpu_param(void)
{
    /* Verify the function pointer matches the expected signature.
     * This is effectively a compile-time check — if scheduler_start
     * still took void, this would fail to compile. */
    void (*fn)(uint32_t) = scheduler_start;
    TEST_ASSERT_NOT_NULL(fn);
    (void)fn;  /* Suppress unused warning */
}

/*
 * Test: Deadline boost raises effective priority.
 * Creates a task with a tight deadline, verifies priority is boosted.
 */
static void test_deadline_boost_raises_priority(void)
{
    struct task *t = task_create("dl_test", nop_entry, NULL);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    /* Default priority, no deadline — effective should match base */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_DEFAULT, t->effective_priority);

    /* Set a tight absolute deadline (now + 10ms) */
    task_set_deadline(t, slm_get_time_ns() + 10 * 1000000ULL);

    /* Pin to CPU 0 to avoid cross-CPU dispatch race (test may remove
     * task while secondary CPU is trying to run it) */
    task_set_affinity(t, 0);

    /* Add to scheduler to trigger deadline boost */
    irq_flags_t flags = irq_save();
    scheduler_add_task(t);

    /* Effective priority should be boosted above base (higher number = higher priority) */
    TEST_ASSERT_TRUE(t->effective_priority > t->priority);

    scheduler_remove_task(t);
    irq_restore(flags);
    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
}

#ifdef CONFIG_AI_SCHEDULER
#include "../sched/ai/ai_types.h"   /* AI_PRIO_LOWER / KEEP / RAISE */
#include "sched_trace_ai.h"

extern uint32_t sched_ai_test_assign_with_action(struct task *task,
                                                 uint8_t core,
                                                 uint8_t priority_adj,
                                                 uint8_t preempt);

/*
 * Test (#1069): priority_adj steps between the kernel's priority levels
 * the way the training simulator does (0 lower, 1 keep, 2 raise).
 */
static void test_ai_priority_step_levels(void)
{
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH,
        sched_ai_step_priority(TASK_PRIORITY_NORMAL, AI_PRIO_RAISE));
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW,
        sched_ai_step_priority(TASK_PRIORITY_NORMAL, AI_PRIO_LOWER));
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL,
        sched_ai_step_priority(TASK_PRIORITY_NORMAL, AI_PRIO_KEEP));
    /* Clamped at both ends. */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL,
        sched_ai_step_priority(TASK_PRIORITY_CRITICAL, AI_PRIO_RAISE));
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_IDLE,
        sched_ai_step_priority(TASK_PRIORITY_IDLE, AI_PRIO_LOWER));
    /* Off-level values snap to the level below first, as in the sim. */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL,
        sched_ai_step_priority(3, AI_PRIO_RAISE));
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_IDLE,
        sched_ai_step_priority(1, AI_PRIO_LOWER));
    /* Out-of-range adj is a keep. */
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL,
        sched_ai_step_priority(TASK_PRIORITY_NORMAL, 7));
}

/*
 * Test (#1069): an AI decision's priority survives enqueue. Before the
 * fix, ai_assign_cpu_common wrote effective_priority and
 * add_to_cpu_queue_locked's update_deadline_boost rewrote it to the
 * base priority before it ordered anything. Goes through the real
 * assign path with a forced action.
 */
static void test_ai_priority_action_survives_enqueue(void)
{
    struct task *t = task_create("ai_prio", nop_entry, NULL);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, t->priority);
    task_set_affinity(t, 0);
    TEST_ASSERT_TRUE(sched_ai_priority_actions_enabled());

    static const struct { uint8_t adj; uint8_t want; } cases[] = {
        { AI_PRIO_RAISE, TASK_PRIORITY_HIGH },
        { AI_PRIO_KEEP,  TASK_PRIORITY_NORMAL },
        { AI_PRIO_LOWER, TASK_PRIORITY_LOW },
    };

    irq_flags_t flags = irq_save();
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        t->ai_priority = TASK_AI_PRIORITY_NONE;
        t->effective_priority = t->priority;
        TEST_ASSERT_EQUAL_UINT32(0, sched_ai_test_assign_with_action(
            t, 0, cases[i].adj, 0));
        TEST_ASSERT_EQUAL_UINT8(cases[i].want, t->ai_priority);
        scheduler_add_task_to_cpu(t, 0);
        TEST_ASSERT_EQUAL_UINT8(cases[i].want, t->effective_priority);
        scheduler_remove_task(t);
    }

    /* Preempt alone changes nothing (#1077). */
    t->ai_priority = TASK_AI_PRIORITY_NONE;
    t->effective_priority = t->priority;
    (void)sched_ai_test_assign_with_action(t, 0, AI_PRIO_KEEP, 1);
    scheduler_add_task_to_cpu(t, 0);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, t->effective_priority);
    scheduler_remove_task(t);

    /* Placement-only mode: the decision sets no level. */
    sched_ai_set_priority_actions(false);
    t->ai_priority = TASK_AI_PRIORITY_NONE;
    (void)sched_ai_test_assign_with_action(t, 0, AI_PRIO_RAISE, 0);
    TEST_ASSERT_EQUAL_UINT8(TASK_AI_PRIORITY_NONE, t->ai_priority);
    scheduler_add_task_to_cpu(t, 0);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, t->effective_priority);
    scheduler_remove_task(t);
    sched_ai_set_priority_actions(true);

    /* An explicit priority overrides the last AI decision. */
    (void)sched_ai_test_assign_with_action(t, 0, AI_PRIO_RAISE, 0);
    task_set_priority(t, TASK_PRIORITY_LOW);
    TEST_ASSERT_EQUAL_UINT8(TASK_AI_PRIORITY_NONE, t->ai_priority);
    scheduler_add_task_to_cpu(t, 0);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW, t->effective_priority);
    scheduler_remove_task(t);
    irq_restore(flags);

    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
}

/*
 * Test (#1069): a deadline boost never lowers an AI-raised priority.
 */
static void test_ai_priority_deadline_boost_never_lowers(void)
{
    struct task *t = task_create("ai_prio_dl", nop_entry, NULL);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, 0);
    /* 20 ms left: the HIGH band (between critical_ns and high_ns). */
    task_set_deadline(t, slm_get_time_ns() + 20ULL * 1000000ULL);

    irq_flags_t flags = irq_save();
    t->ai_priority = TASK_PRIORITY_CRITICAL;
    scheduler_add_task_to_cpu(t, 0);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL, t->effective_priority);
    scheduler_remove_task(t);
    irq_restore(flags);

    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
}

/*
 * Test (#1103): an AI decision taken while a task inherits a priority sets no
 * level. Stepping from the borrowed effective priority would leave it behind
 * as the AI's choice after the mutex is released.
 */
static void test_ai_priority_action_skipped_while_inheriting(void)
{
    struct task *t = task_create("ai_prio_pi", nop_entry, NULL);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, 0);
    TEST_ASSERT_TRUE(sched_ai_priority_actions_enabled());

    irq_flags_t flags = irq_save();
    t->pi_priority = TASK_PRIORITY_HIGH;
    t->effective_priority = TASK_PRIORITY_HIGH;
    (void)sched_ai_test_assign_with_action(t, 0, AI_PRIO_RAISE, 0);
    uint8_t ai_borrowed = t->ai_priority;

    t->pi_priority = 0;
    sched_refresh_effective_priority(t);
    uint8_t refreshed = t->effective_priority;

    /* A floor below the task's own priority borrows nothing. */
    t->pi_priority = TASK_PRIORITY_LOW;
    (void)sched_ai_test_assign_with_action(t, 0, AI_PRIO_RAISE, 0);
    uint8_t ai_low_floor = t->ai_priority;
    t->pi_priority = 0;
    t->ai_priority = TASK_AI_PRIORITY_NONE;

    /* Traces log the task's own priority for a decision on a borrowed one. */
    t->pi_priority = TASK_PRIORITY_HIGH;
    t->effective_priority = TASK_PRIORITY_HIGH;
    int32_t trace_borrowed = sched_trace_ai_action_priority(t);
    t->effective_priority = TASK_PRIORITY_CRITICAL; /* deadline boost above it */
    int32_t trace_boosted = sched_trace_ai_action_priority(t);
    t->pi_priority = TASK_PRIORITY_LOW;
    t->effective_priority = TASK_PRIORITY_NORMAL;
    int32_t trace_low_floor = sched_trace_ai_action_priority(t);
    t->pi_priority = 0;
    t->ai_priority = TASK_PRIORITY_CRITICAL;
    int32_t trace_ai_level = sched_trace_ai_action_priority(t);
    t->ai_priority = TASK_AI_PRIORITY_NONE;
    irq_restore(flags);

    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);

    TEST_ASSERT_EQUAL_UINT8(TASK_AI_PRIORITY_NONE, ai_borrowed);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_NORMAL, refreshed);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, ai_low_floor);
    TEST_ASSERT_EQUAL_INT(TASK_PRIORITY_NORMAL, trace_borrowed);
    TEST_ASSERT_EQUAL_INT(TASK_PRIORITY_CRITICAL, trace_boosted);
    TEST_ASSERT_EQUAL_INT(TASK_PRIORITY_NORMAL, trace_low_floor);
    TEST_ASSERT_EQUAL_INT(TASK_PRIORITY_CRITICAL, trace_ai_level);
}
#endif /* CONFIG_AI_SCHEDULER */

/*
 * Test (#1103): an inherited priority is a floor on every recompute, and only
 * a floor: a deadline boost above it still wins.
 */
static void test_inherited_priority_is_floor_on_recompute(void)
{
    struct task *t = task_create_with_priority("pi_floor", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, 0);

    irq_flags_t flags = irq_save();

    /* No deadline: the base would be LOW. */
    t->pi_priority = TASK_PRIORITY_HIGH;
    scheduler_add_task_to_cpu(t, 0);
    uint8_t no_deadline = t->effective_priority;
    scheduler_remove_task(t);

    /* Far deadline, no boost: same floor through the deadline path. */
    task_set_deadline(t, slm_get_time_ns() + 10ULL * 1000000000ULL);
    scheduler_add_task_to_cpu(t, 0);
    uint8_t far_deadline = t->effective_priority;
    scheduler_remove_task(t);

    /* Missed deadline: CRITICAL beats the inherited HIGH. */
    task_set_deadline(t, 1);
    scheduler_add_task_to_cpu(t, 0);
    uint8_t missed_deadline = t->effective_priority;
    scheduler_remove_task(t);

    /* Inheritance over: back to the base. */
    task_set_deadline(t, 0);
    t->pi_priority = 0;
    sched_refresh_effective_priority(t);
    uint8_t after_inheritance = t->effective_priority;

    irq_restore(flags);
    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);

    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, no_deadline);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, far_deadline);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL, missed_deadline);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW, after_inheritance);
}

/*
 * Test (#1103): a change that doesn't affect the queue order keeps the task's
 * place: a floor at or below its priority must not send it behind its peers.
 */
static void test_reposition_keeps_place_when_order_holds(void)
{
    struct task *a = task_create_with_priority("pi_keep_a", nop_entry, NULL, TASK_PRIORITY_HIGH);
    unrun_note(a);
    struct task *b = task_create_with_priority("pi_keep_b", nop_entry, NULL, TASK_PRIORITY_HIGH);
    unrun_note(b);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    task_set_affinity(a, 0);
    task_set_affinity(b, 0);

    irq_flags_t flags = irq_save();
    scheduler_add_task_to_cpu(a, 0);
    scheduler_add_task_to_cpu(b, 0);

    a->pi_priority = TASK_PRIORITY_LOW;
    sched_reposition_task(a);
    struct task *after_low_floor = a->next;

    a->pi_priority = TASK_PRIORITY_HIGH;
    sched_reposition_task(a);
    struct task *after_equal_floor = a->next;

    /* A real change still moves it: b now outranks a. */
    a->pi_priority = 0;
    b->pi_priority = TASK_PRIORITY_CRITICAL;
    sched_reposition_task(b);
    struct task *after_real_change = b->next;

    scheduler_remove_task(a);
    scheduler_remove_task(b);
    b->pi_priority = 0;
    irq_restore(flags);
    bool unrun = reap_unrun(a, 0u);
    unrun &= reap_unrun(b, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);

    TEST_ASSERT_EQUAL_PTR(b, after_low_floor);
    TEST_ASSERT_EQUAL_PTR(b, after_equal_floor);
    TEST_ASSERT_EQUAL_PTR(a, after_real_change);
}

/*
 * Test (#1103): sched_reposition_task leaves a task that isn't queued out of
 * the run queue, and moves one that is.
 */
static void test_reposition_only_moves_queued_task(void)
{
    struct task *t = task_create_with_priority("pi_repos", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, 0);

    irq_flags_t flags = irq_save();
    t->assigned_cpu = 0;
    uint32_t ready_before = sched_cpu_rq(0)->ready_count;

    sched_reposition_task(t);
    uint32_t ready_unqueued = sched_cpu_rq(0)->ready_count;

    scheduler_add_task_to_cpu(t, 0);
    uint32_t ready_queued = sched_cpu_rq(0)->ready_count;

    t->pi_priority = TASK_PRIORITY_CRITICAL;
    sched_reposition_task(t);
    uint32_t ready_moved = sched_cpu_rq(0)->ready_count;
    struct task *head_moved = sched_cpu_rq(0)->head;
    uint8_t priority_moved = t->effective_priority;

    scheduler_remove_task(t);
    t->pi_priority = 0;
    irq_restore(flags);
    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);

    TEST_ASSERT_EQUAL_UINT32(ready_before, ready_unqueued);
    TEST_ASSERT_EQUAL_UINT32(ready_before + 1, ready_queued);
    TEST_ASSERT_EQUAL_UINT32(ready_before + 1, ready_moved);
    TEST_ASSERT_EQUAL_PTR(t, head_moved);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL, priority_moved);
}

/*
 * Test (#1103): a reposition from CPU 0 moves a holder queued on CPU 1. A
 * CRITICAL task keeps CPU 1 busy so the queue stays put while it's inspected.
 * The flags cross CPUs.
 */
static volatile uint32_t repos_flags_storage[5];

static void repos_spinner_entry(void *arg)
{
    volatile uint32_t *flags = arg;

    flags[0] = 1;
    while (!flags[1]) {
    }
    flags[2] = 1;
}

static void repos_done_entry(void *arg)
{
    *(volatile uint32_t *)arg = 1;
}

/* A task that finished is reaped by the scheduler, so only one whose done flag
 * is still clear is torn down here, as rq_cleanup does. */
static void repos_reap(struct task *t, volatile uint32_t *done, bool queued)
{
    if (!t) {
        return;
    }
    for (uint32_t ms = 0; queued && !*done && ms < 1000; ms++) {
        task_sleep_ms(1);
    }
    if (!*done) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
}

/* A tick on CPU 1 can briefly put the spinner at the head of its queue. */
static void repos_read_queue(uint32_t cpu, const struct task *spin,
                             struct task **head, uint32_t *ready)
{
    struct cpu_runqueue *rq = sched_cpu_rq(cpu);

    for (int i = 0; i < 100000; i++) {
        *head = rq->head;
        *ready = rq->ready_count;
        if (*head != spin && *head == rq->head) {
            return;
        }
    }
}

static void test_reposition_moves_task_queued_on_other_cpu(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Need 2+ CPUs");
    }
    volatile uint32_t *f = repos_flags_storage;
    /* 0: spinner running, 1: release it, 2-4: spinner, peer, holder done. */
    for (int i = 0; i < 5; i++) {
        f[i] = 0;
    }

    struct task *spin = task_create_with_priority("pi_spin", repos_spinner_entry, (void *)f,
                                                  TASK_PRIORITY_CRITICAL);
    TEST_ASSERT_NOT_NULL(spin);
    task_set_affinity(spin, 1);
    scheduler_add_task_to_cpu(spin, 1);
    /* Wall-clock bound: the old 200,000 yields lasted 460 ms on Pi 5 with
     * the NC axis (2.3 us per yield, C1 run 2); 1 s, rounded up. */
    bool spinning = test_wait_u32_nonzero("repos_spinner", &f[0],
                                          TEST_WAIT_S(1)) >= 0;

    struct task *peer = task_create_with_priority("pi_peer", repos_done_entry, (void *)&f[3],
                                                  TASK_PRIORITY_NORMAL);
    struct task *holder = task_create_with_priority("pi_hold", repos_done_entry, (void *)&f[4],
                                                    TASK_PRIORITY_LOW);
    bool created = peer && holder;
    struct task *head_before = NULL;
    struct task *head_after = NULL;
    uint32_t ready_before = 0;
    uint32_t ready_after = 0;
    uint8_t priority_after = 0;

    if (created) {
        task_set_affinity(peer, 1);
        task_set_affinity(holder, 1);
        scheduler_add_task_to_cpu(peer, 1);
        scheduler_add_task_to_cpu(holder, 1);
        repos_read_queue(1, spin, &head_before, &ready_before);

        holder->pi_priority = TASK_PRIORITY_HIGH;
        sched_reposition_task(holder);

        repos_read_queue(1, spin, &head_after, &ready_after);
        priority_after = holder->effective_priority;
    }

    /* Let CPU 1 go before any assert can leave this function. */
    f[1] = 1;
    repos_reap(spin, &f[2], true);
    repos_reap(peer, &f[3], created);
    repos_reap(holder, &f[4], created);

    TEST_ASSERT_TRUE(created);
    TEST_ASSERT_TRUE(spinning);
    TEST_ASSERT_EQUAL_PTR(peer, head_before);
    TEST_ASSERT_EQUAL_PTR(holder, head_after);
    TEST_ASSERT_EQUAL_UINT32(ready_before, ready_after);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, priority_after);
}

#if defined(CONFIG_RACE_INJECT)
/*
 * #1396: sched_test_release() of a task its target CPU picked between the
 * test's add and remove. An idle target is woken at once by SGI_RESCHED;
 * the 30 us point between the add and the remove lets it pick the task
 * first. The old fake free (`t->id = 0`) handed the running task's slot and
 * stack to the next task_create, and the target stopped on the switch_to
 * SP check. No CPU fence here on purpose: the race is what is tested. The
 * AI test helpers (ai_test_helpers.c) still queue tasks this way.
 */
static void test_release_of_picked_task(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    int picked = 0, live = 0, created = 0;
    race_inject_arm(RI_S0_ADD_REMOVE, 30u, 8u, RACE_INJECT_ANY_CPU);
    for (int i = 0; i < 8; i++) {
        irq_flags_t flags = irq_save();
        struct task *t = task_create("rel_pick", nop_entry, NULL);
        if (t == NULL) {
            irq_restore(flags);
            break;
        }
        created++;
        struct sched_test_held held = sched_test_hold(t);
        scheduler_add_task(t);
        RACE_INJECT_POINT(RI_S0_ADD_REMOVE);
        scheduler_remove_task(t);
        picked += (t->state != TASK_READY) ? 1 : 0;
        live += (__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
        irq_restore(flags);
        /* Released at once, with IRQs on: the target may still be running
         * the task, and the next task_create() would take a slot freed too
         * early (the proof that sched_test_release() waits). */
        sched_test_release(held);
    }
    race_inject_disarm(RI_S0_ADD_REMOVE);
    uart_printf("  picked-release picked=%d live=%d of %d\n", picked, live, created);
    TEST_ASSERT_EQUAL_INT(8, created);
}
#endif

/*
 * Test: Isolated cores excluded from round-robin dispatch.
 * Isolates a core, dispatches multiple tasks, verifies none land on it.
 */
static void test_isolation_excludes_from_dispatch(void)
{
    extern uint32_t cpu_count;
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("Need 3+ CPUs for isolation dispatch test");
    }

    sched_isolate_core(2);

    /* #1233: placements read inside a CPU fence (a steal off CPU 2 by
     * CPU 1 or 3 would hide a wrong placement), tasks created before it,
     * asserts after it (the old TEST_ASSERT_NOT_NULL sat inside the
     * IRQs-masked loop), never-run tasks reaped rather than `id = 0`. */
    int landed_on_2 = 0;
    int created = 0;
    struct task *ts[8] = {NULL};
    uint32_t queued_on[8];
    for (int i = 0; i < 8; i++) {
        queued_on[i] = UNRUN_ANY_CPU;
    }
    for (int i = 0; i < 8; i++) {
        ts[i] = task_create("iso_d", nop_entry, NULL);
        unrun_note(ts[i]);
        if (ts[i] == NULL) {
            break;
        }
        created++;
    }
    irq_flags_t iso_flags;
    bool fenced = created == 8 &&
        test_cpu_fence_begin("iso_d", SCHED_FENCE_TIMEOUT_US, &iso_flags);
    if (fenced) {
        for (int i = 0; i < 8; i++) {
            scheduler_add_task(ts[i]);
            queued_on[i] = ts[i]->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_ISO_DISPATCH);
            if (ts[i]->assigned_cpu == 2) landed_on_2++;
            scheduler_remove_task(ts[i]);
        }
        fenced = test_cpu_fence_end(iso_flags);
    }
    bool unrun = true;
    for (int i = 0; i < created; i++) {
        unrun &= reap_unrun(ts[i], queued_on[i]);
    }

    sched_unisolate_core(2);

    TEST_ASSERT_MESSAGE(created == 8, "task_create failed");
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_MESSAGE(landed_on_2 == 0,
        "No tasks should land on isolated CPU 2");
}

/* ============================================================================
 * Pluggable Scheduler Policy Tests
 * ============================================================================ */

/*
 * Test: Default policy is "heuristic" after scheduler_init().
 */
static void test_policy_default_is_heuristic(void)
{
    const char *name = sched_get_policy();
    TEST_ASSERT_NOT_NULL(name);
    TEST_ASSERT_EQUAL_STRING("heuristic", name);
}

/*
 * Test: Heuristic policy is registered and findable.
 */
static void test_policy_find_heuristic(void)
{
    const struct sched_policy_ops *p = sched_find_policy("heuristic");
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_STRING("heuristic", p->name);
    TEST_ASSERT_NOT_NULL(p->assign_cpu);
}

/*
 * Test: sched_find_policy returns NULL for unknown names.
 */
static void test_policy_find_unknown_returns_null(void)
{
    const struct sched_policy_ops *p = sched_find_policy("nonexistent");
    TEST_ASSERT_NULL(p);

    p = sched_find_policy(NULL);
    TEST_ASSERT_NULL(p);
}

/*
 * Test: sched_policy_count returns at least 1 (the heuristic policy).
 */
static void test_policy_count_at_least_one(void)
{
    int count = sched_policy_count();
    TEST_ASSERT_TRUE(count >= 1);
}

/*
 * Test: sched_policy_get returns policies within range, NULL outside.
 */
static void test_policy_get_bounds(void)
{
    int count = sched_policy_count();

    /* Valid indices should return non-NULL */
    for (int i = 0; i < count; i++) {
        const struct sched_policy_ops *p = sched_policy_get(i);
        TEST_ASSERT_NOT_NULL(p);
        TEST_ASSERT_NOT_NULL(p->name);
    }

    /* Out-of-bounds should return NULL */
    TEST_ASSERT_NULL(sched_policy_get(-1));
    TEST_ASSERT_NULL(sched_policy_get(count));
    TEST_ASSERT_NULL(sched_policy_get(SCHED_POLICY_MAX + 1));
}

/*
 * Test: sched_set_policy rejects NULL.
 */
static void test_policy_set_null_rejected(void)
{
    int ret = sched_set_policy(NULL);
    TEST_ASSERT_EQUAL_INT(-1, ret);
    /* Active policy should still be heuristic */
    TEST_ASSERT_EQUAL_STRING("heuristic", sched_get_policy());
}

/* Stub policy for testing: always assigns to CPU 0 */
static uint32_t stub_assign_cpu(struct task *task)
{
    (void)task;
    return 0;
}

static int stub_init_called;
static int stub_shutdown_called;

static int stub_init(void)
{
    stub_init_called++;
    return 0;
}

static void stub_shutdown(void)
{
    stub_shutdown_called++;
}

static const struct sched_policy_ops stub_policy = {
    .name       = "test_stub",
    .init       = stub_init,
    .shutdown   = stub_shutdown,
    .assign_cpu = stub_assign_cpu,
    .tick       = NULL,
};

/*
 * Test: Register a custom policy and find it by name.
 */
static void test_policy_register_and_find(void)
{
    int count_before = sched_policy_count();
    int ret = sched_register_policy(&stub_policy);
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_INT(count_before + 1, sched_policy_count());

    const struct sched_policy_ops *p = sched_find_policy("test_stub");
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_PTR(&stub_policy, p);
}

/*
 * Test: Switch to custom policy, verify init/shutdown callbacks called,
 * then switch back to heuristic.
 */
static void test_policy_switch_calls_init_shutdown(void)
{
    /* Ensure stub is registered (may already be from prior test) */
    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }

    stub_init_called = 0;
    stub_shutdown_called = 0;

    /* Switch to stub */
    int ret = sched_set_policy(&stub_policy);
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_STRING("test_stub", sched_get_policy());
    TEST_ASSERT_EQUAL_INT(1, stub_init_called);

    /* Switch back to heuristic */
    const struct sched_policy_ops *heuristic = sched_find_policy("heuristic");
    TEST_ASSERT_NOT_NULL(heuristic);
    ret = sched_set_policy(heuristic);
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_STRING("heuristic", sched_get_policy());
    TEST_ASSERT_EQUAL_INT(1, stub_shutdown_called);
}

/*
 * The placement tests below add an unpinned task and read where the
 * scheduler put it. Under WORK_STEALING scheduler_add_task() also
 * publishes the task to its CPU's steal deque, and an idle CPU may take it
 * before the read (run 4 C2: assigned_cpu 1 in 2 of 54 runs, #1233). They
 * take the reading inside a CPU fence (test_wait.h): no other CPU can
 * steal there, so the reading is exactly the placement and the asserts
 * are exact. (They replace a check that accepted any CPU but 0 whenever
 * some steal anywhere had been counted meanwhile.)
 */

/*
 * Test: Custom policy's assign_cpu callback is actually used.
 */
static void test_policy_custom_assign_cpu_called(void)
{
    /* Ensure stub is registered */
    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }

    /* Switch to stub policy (always returns CPU 0) */
    stub_init_called = 0;
    sched_set_policy(&stub_policy);

    struct task *ts[4];
    uint32_t placed[4];
    uint32_t queued_on[4];
    int created = 0;
    for (int i = 0; i < 4; i++) {
        ts[i] = task_create("pol_test", nop_entry, NULL);
        unrun_note(ts[i]);
        placed[i] = UINT32_MAX;
        queued_on[i] = UNRUN_ANY_CPU;
        if (ts[i]) {
            created++;
        }
    }

    irq_flags_t flags;
    bool fenced = (created == 4) &&
        test_cpu_fence_begin("pol_test", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        for (int i = 0; i < 4; i++) {
            scheduler_add_task(ts[i]);
            queued_on[i] = ts[i]->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_POLICY_ASSIGN);
            placed[i] = ts[i]->assigned_cpu;
            scheduler_remove_task(ts[i]);
        }
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = true;
    for (int i = 0; i < 4; i++) {
        if (ts[i]) {
            unrun &= reap_unrun(ts[i], queued_on[i]);
        }
    }

    /* Switch back to heuristic */
    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_EQUAL_INT(4, created);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    for (int i = 0; i < 4; i++) {
        /* stub_assign_cpu always returns 0 */
        TEST_ASSERT_EQUAL_UINT32(0, placed[i]);
    }
}

/* Tracking policy: records which CPU was assigned per call */
static uint32_t tracking_assignments[16];
static int tracking_count;

static uint32_t tracking_assign_cpu(struct task *task)
{
    (void)task;
    /* Simple round-robin across all CPUs */
    extern uint32_t cpu_count;
    uint32_t cpu = tracking_count % cpu_count;
    if (tracking_count < 16) {
        tracking_assignments[tracking_count] = cpu;
    }
    tracking_count++;
    return cpu;
}

static const struct sched_policy_ops tracking_policy = {
    .name       = "test_track",
    .init       = NULL,
    .shutdown   = NULL,
    .assign_cpu = tracking_assign_cpu,
    .tick       = NULL,
};

/*
 * Test: Tasks with explicit affinity bypass the policy callback entirely.
 */
static void test_policy_bypassed_for_explicit_affinity(void)
{
    if (!sched_find_policy("test_track")) {
        sched_register_policy(&tracking_policy);
    }

    tracking_count = 0;
    sched_set_policy(&tracking_policy);

    /* #1233: both halves run inside a CPU fence and assert after it (the
     * old asserts sat inside the IRQs-masked region). The aff_any task
     * is unpinned, so with only the caller's IRQs masked another CPU
     * could steal and run it between the add and the remove; the remove
     * and the old `id = 0` reclaim then acted on a task queued or running
     * elsewhere (#1213 class). The pinned half needs no fence but shares
     * it. Tasks are created before the fence. */
    struct task *pin = task_create("aff_pin", nop_entry, NULL);
    unrun_note(pin);
    struct task *any = task_create("aff_any", nop_entry, NULL);
    unrun_note(any);
    if (pin) {
        task_set_affinity(pin, 0);
    }
    int pin_before = 0, pin_after = 0, any_before = 0, any_after = 0;
    uint32_t pin_placed = UINT32_MAX;
    uint32_t pin_queued = UNRUN_ANY_CPU, any_queued = UNRUN_ANY_CPU;
    bool unrun = true;
    irq_flags_t flags;
    bool fenced = pin != NULL && any != NULL &&
        test_cpu_fence_begin("aff_bypass", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        /* Task with explicit affinity — should NOT call policy */
        pin_before = tracking_count;
        scheduler_add_task(pin);
        pin_queued = pin->assigned_cpu;
        pin_after = tracking_count;
        pin_placed = pin->assigned_cpu;
        scheduler_remove_task(pin);

        /* Task with CPU_AFFINITY_ANY — SHOULD call policy */
        any_before = tracking_count;
        scheduler_add_task(any);
        any_queued = any->assigned_cpu;
        TEST_RACE_WINDOW(RI_S6_POLICY_BYPASS);
        any_after = tracking_count;
        scheduler_remove_task(any);
        fenced = test_cpu_fence_end(flags);
    }
    if (pin) {
        unrun &= reap_unrun(pin, pin_queued);
    }
    if (any) {
        unrun &= reap_unrun(any, any_queued);
    }

    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_NOT_NULL(pin);
    TEST_ASSERT_NOT_NULL(any);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_EQUAL_INT(pin_before, pin_after);
    TEST_ASSERT_EQUAL_UINT32(0, pin_placed);
    TEST_ASSERT_EQUAL_INT(any_before + 1, any_after);
}

/*
 * Test: S5 proactive load-balance override.
 *
 * Under a stub policy that always returns CPU 0, adding N unpinned
 * tasks in a row should cause some to land elsewhere than CPU 0 —
 * the override fires once CPU 0's `ready_count` is high enough vs.
 * the system average. If cpu_count < 2 the override is a no-op.
 *
 * Uses deltas from baseline rather than absolute counts so prior
 * tests' residual state on CPU 0's queue doesn't matter.
 */
static void test_proactive_load_balance_redirect(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("S5 override requires cpu_count >= 2");
        return;
    }

    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }
    sched_set_policy(&stub_policy);

    /* Add 6 tasks in one irq-save region so no scheduler tick fires
     * mid-test. Stub policy returns CPU 0 for every call; we want to
     * see at least one redirect to a non-zero CPU.
     *
     * Results are recorded, the tasks removed, IRQs and the policy
     * restored, and only then asserted. Asserting inside the region
     * left the six tasks queued on CPU 0 (and IRQs masked) when it
     * failed, which then failed the next balance tests too (#1044). */
    /* The placements run inside a CPU fence (#1233; see
     * test_policy_custom_assign_cpu_called): a task stolen off CPU 0
     * would count as a redirect, and the two asserts below could then
     * pass with the override inert. */
    const int N = 6;
    struct task *tasks[6];
    uint32_t queued_on[6];
    int created = 0;
    for (int i = 0; i < N; i++) {
        queued_on[i] = UNRUN_ANY_CPU;
        tasks[i] = task_create("s5_bal", nop_entry, NULL);
        unrun_note(tasks[i]);
        if (tasks[i]) {
            created++;
        }
    }

    int on_cpu0 = 0;
    int off_cpu0 = 0;
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("s5_bal", SCHED_FENCE_TIMEOUT_US,
                                       &flags);
    if (fenced) {
        for (int i = 0; i < N; i++) {
            if (tasks[i]) {
                scheduler_add_task(tasks[i]);
                queued_on[i] = tasks[i]->assigned_cpu;
                TEST_RACE_WINDOW(RI_S6_REDIRECT);
            }
        }
        for (int i = 0; i < N; i++) {
            if (!tasks[i]) {
                continue;
            }
            if (tasks[i]->assigned_cpu == 0) {
                on_cpu0++;
            } else {
                off_cpu0++;
            }
            scheduler_remove_task(tasks[i]);
        }
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = true;
    for (int i = 0; i < N; i++) {
        if (tasks[i]) {
            unrun &= reap_unrun(tasks[i], queued_on[i]);
        }
    }
    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_EQUAL_INT(N, created);
    TEST_ASSERT_MESSAGE(off_cpu0 >= 1,
        "S5 override never redirected away from overloaded CPU 0");
    TEST_ASSERT_MESSAGE(on_cpu0 < N,
        "all tasks landed on CPU 0 — override is inert");
}

/*
 * Test: S5 override never redirects to an isolated CPU.
 *
 * With CPUs 2+ isolated, stub policy returning CPU 0, adding many
 * unpinned tasks: the override must keep them on non-isolated CPUs
 * (0 and 1), never push to an isolated CPU. Regression for the
 * isolation gate in `least_loaded_cpu` + the `!isolated` check in
 * `scheduler_add_task`.
 */
static void test_proactive_load_balance_respects_isolation(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("Isolation test requires cpu_count >= 3");
        return;
    }

    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }
    sched_set_policy(&stub_policy);

    /* Isolate CPUs 2 and above. CPU 0 and CPU 1 remain the only
     * legitimate redirect destinations. */
    for (uint32_t c = 2; c < cpu_count; c++) {
        sched_isolate_core(c);
    }

    /* #1233: the placements are read inside a CPU fence (CPU 1 is not
     * isolated and could steal a task off CPU 0, and a steal rewrites
     * assigned_cpu), tasks are created before it, and the asserts come
     * after it (an assert inside used to return with IRQs masked and the
     * tasks queued). As before, all N tasks stay queued while the later
     * ones are added, so the override sees CPU 0 loaded. The old test
     * read every placement after the last add; this one reads each right
     * after its own add, which is the S5 decision the check is about. */
    const int N = 6;
    struct task *tasks[6] = {NULL};
    uint32_t placed[6];
    uint32_t queued_on[6];
    int created = 0;
    for (int i = 0; i < N; i++) {
        placed[i] = UINT32_MAX;
        queued_on[i] = UNRUN_ANY_CPU;
        tasks[i] = task_create("s5_iso", nop_entry, NULL);
        unrun_note(tasks[i]);
        if (tasks[i] == NULL) {
            break;
        }
        created++;
    }
    irq_flags_t flags;
    bool fenced = created == N &&
        test_cpu_fence_begin("s5_iso", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        for (int i = 0; i < N; i++) {
            scheduler_add_task(tasks[i]);
            queued_on[i] = tasks[i]->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_S5_ISOLATION);
            placed[i] = tasks[i]->assigned_cpu;
        }
        for (int i = 0; i < N; i++) {
            scheduler_remove_task(tasks[i]);
        }
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = true;
    for (int i = 0; i < created; i++) {
        unrun &= reap_unrun(tasks[i], queued_on[i]);
    }

    for (uint32_t c = 2; c < cpu_count; c++) {
        sched_unisolate_core(c);
    }
    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_MESSAGE(created == N, "task_create failed");
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_MESSAGE(placed[i] < 2,
            "S5 redirected onto an isolated CPU");
    }
}

/*
 * Test: S5 override stays inert under light load.
 *
 * A single task added to an empty system must land on exactly the
 * CPU the policy chose — the `target_ready >= 2` gate exists
 * precisely so warmth heuristics win the low-load regime. Uses the
 * same stub policy (always returns CPU 0).
 */
static void test_proactive_load_balance_inert_when_light(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Requires cpu_count >= 2");
        return;
    }

    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }
    sched_set_policy(&stub_policy);

    /* One task; target_ready will be 0 or 1, gate `>= 2` blocks the
     * override. Result must be CPU 0 regardless of what other CPUs
     * have queued. Read inside a CPU fence (see above
     * test_policy_custom_assign_cpu_called). */
    struct task *t = task_create("s5_light", nop_entry, NULL);
    unrun_note(t);
    uint32_t placed = UINT32_MAX;
    uint32_t queued_on = UNRUN_ANY_CPU;
    bool unrun = true;
    irq_flags_t flags;
    bool fenced = t != NULL &&
        test_cpu_fence_begin("s5_light", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        scheduler_add_task(t);
        queued_on = t->assigned_cpu;
        TEST_RACE_WINDOW(RI_S6_INERT_LIGHT);
        placed = t->assigned_cpu;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    if (t) {
        unrun = reap_unrun(t, queued_on);
    }

    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_EQUAL_UINT32(0, placed);
}

#ifdef CONFIG_AI_SCHEDULER
static uint32_t test_sched_fnv1a32(const uint8_t *data, size_t len)
{
    uint32_t hash = 0x811C9DC5u;
    for (size_t i = 0; i < len; i++) {
        hash ^= data[i];
        hash *= 0x01000193u;
    }
    return hash;
}

static size_t build_sched_test_blob(uint16_t kind_id, const uint8_t *payload,
                                    size_t payload_len, uint8_t *out,
                                    size_t out_cap)
{
    uint32_t checksum = test_sched_fnv1a32(payload, payload_len);
    size_t total = 24u + payload_len;
    if (out_cap < total) return 0;

    out[0] = 'S'; out[1] = 'E'; out[2] = 'M'; out[3] = 'B';
    out[4] = 1; out[5] = 0;
    out[6] = (uint8_t)(kind_id & 0xFF);
    out[7] = (uint8_t)(kind_id >> 8);
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    out[12] = (uint8_t)(payload_len & 0xFF);
    out[13] = (uint8_t)((payload_len >> 8) & 0xFF);
    out[14] = (uint8_t)((payload_len >> 16) & 0xFF);
    out[15] = (uint8_t)((payload_len >> 24) & 0xFF);
    out[16] = (uint8_t)(checksum & 0xFF);
    out[17] = (uint8_t)((checksum >> 8) & 0xFF);
    out[18] = (uint8_t)((checksum >> 16) & 0xFF);
    out[19] = (uint8_t)((checksum >> 24) & 0xFF);
    out[20] = 0; out[21] = 0; out[22] = 0; out[23] = 0;
    memcpy(out + 24, payload, payload_len);
    return total;
}

static size_t build_sched_config_payload(uint32_t enabled,
                                         uint32_t min_target_ready,
                                         uint32_t min_active_cpus,
                                         uint32_t imbalance_num,
                                         uint32_t imbalance_den,
                                         uint8_t *out, size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 32u) return 0;
    memset(out, 0, 32u);
    out[0] = 'S'; out[1] = 'C'; out[2] = 'F'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_CFG_U32(bits)                                                  \
    do {                                                                    \
        uint32_t bits_ = (bits);                                            \
        out[cursor + 0] = (uint8_t)(bits_ & 0xFF);                          \
        out[cursor + 1] = (uint8_t)((bits_ >> 8) & 0xFF);                   \
        out[cursor + 2] = (uint8_t)((bits_ >> 16) & 0xFF);                  \
        out[cursor + 3] = (uint8_t)((bits_ >> 24) & 0xFF);                  \
        cursor += 4;                                                        \
    } while (0)
    WRITE_CFG_U32(enabled);
    WRITE_CFG_U32(min_target_ready);
    WRITE_CFG_U32(min_active_cpus);
    WRITE_CFG_U32(imbalance_num);
    WRITE_CFG_U32(imbalance_den);
#undef WRITE_CFG_U32
    return cursor;
}

static size_t build_sched_thresholds_payload(uint64_t critical_ns,
                                             uint64_t high_ns,
                                             uint64_t boost_ns,
                                             uint8_t *out,
                                             size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 36u) return 0;
    memset(out, 0, 36u);
    out[0] = 'S'; out[1] = 'T'; out[2] = 'H'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_THRESH_U64(bits)                                               \
    do {                                                                     \
        uint64_t bits_ = (bits);                                             \
        out[cursor + 0] = (uint8_t)(bits_ & 0xFF);                           \
        out[cursor + 1] = (uint8_t)((bits_ >> 8) & 0xFF);                    \
        out[cursor + 2] = (uint8_t)((bits_ >> 16) & 0xFF);                   \
        out[cursor + 3] = (uint8_t)((bits_ >> 24) & 0xFF);                   \
        out[cursor + 4] = (uint8_t)((bits_ >> 32) & 0xFF);                   \
        out[cursor + 5] = (uint8_t)((bits_ >> 40) & 0xFF);                   \
        out[cursor + 6] = (uint8_t)((bits_ >> 48) & 0xFF);                   \
        out[cursor + 7] = (uint8_t)((bits_ >> 56) & 0xFF);                   \
        cursor += 8;                                                         \
    } while (0)
    WRITE_THRESH_U64(critical_ns);
    WRITE_THRESH_U64(high_ns);
    WRITE_THRESH_U64(boost_ns);
#undef WRITE_THRESH_U64
    return cursor;
}

static size_t build_sched_rebalance_payload(uint32_t enabled,
                                            uint32_t interval_ticks,
                                            uint32_t imbalance_min,
                                            uint8_t *out,
                                            size_t out_cap)
{
    size_t cursor = 0;
    if (out_cap < 24u) return 0;
    memset(out, 0, 24u);
    out[0] = 'S'; out[1] = 'R'; out[2] = 'B'; out[3] = '1';
    out[4] = 1; out[5] = 0;
    out[6] = 1; out[7] = 0;
    out[8] = 1; out[9] = 0;
    out[10] = 0; out[11] = 0;
    cursor = 12;
#define WRITE_REBAL_U32(bits)                                                \
    do {                                                                     \
        uint32_t bits_ = (bits);                                             \
        out[cursor + 0] = (uint8_t)(bits_ & 0xFF);                           \
        out[cursor + 1] = (uint8_t)((bits_ >> 8) & 0xFF);                    \
        out[cursor + 2] = (uint8_t)((bits_ >> 16) & 0xFF);                   \
        out[cursor + 3] = (uint8_t)((bits_ >> 24) & 0xFF);                   \
        cursor += 4;                                                         \
    } while (0)
    WRITE_REBAL_U32(enabled);
    WRITE_REBAL_U32(interval_ticks);
    WRITE_REBAL_U32(imbalance_min);
#undef WRITE_REBAL_U32
    return cursor;
}

static void test_proactive_load_balance_runtime_config_disable(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Requires cpu_count >= 2");
        return;
    }

    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }
    sched_set_policy(&stub_policy);

    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = build_sched_config_payload(0u, 2u, 2u, 3u, 2u,
                                                    payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                            payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_CONFIG));

    /* Placements read inside a CPU fence (#1233; see
     * test_policy_custom_assign_cpu_called), asserted after it. */
    const int N = 6;
    struct task *tasks[6];
    uint32_t placed[6];
    uint32_t queued_on[6];
    int created = 0;
    for (int i = 0; i < N; i++) {
        tasks[i] = task_create("s5_cfg_off", nop_entry, NULL);
        unrun_note(tasks[i]);
        placed[i] = UINT32_MAX;
        queued_on[i] = UNRUN_ANY_CPU;
        if (tasks[i]) {
            created++;
        }
    }
    irq_flags_t flags;
    bool fenced = created == N &&
        test_cpu_fence_begin("s5_cfg_off", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        for (int i = 0; i < N; i++) {
            scheduler_add_task(tasks[i]);
            queued_on[i] = tasks[i]->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_CFG_DISABLE);
            placed[i] = tasks[i]->assigned_cpu;
        }
        for (int i = 0; i < N; i++) {
            scheduler_remove_task(tasks[i]);
        }
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = true;
    for (int i = 0; i < N; i++) {
        if (tasks[i]) {
            unrun &= reap_unrun(tasks[i], queued_on[i]);
        }
    }

    int clear_rc = sched_model_clear(SCHED_MODEL_KIND_CONFIG);
    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_EQUAL_INT(N, created);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_UINT32(0, placed[i]);
    }
    TEST_ASSERT_EQUAL_INT(0, clear_rc);
}

static void test_proactive_load_balance_runtime_config_aggressive(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Requires cpu_count >= 2");
        return;
    }

    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }
    sched_set_policy(&stub_policy);

    /* CPU 0 may not be empty here: the shell task (started by kernel_main
     * in test builds too, IDLE priority, pinned to CPU 0) is READY in its
     * queue whenever it polls for input: all the time where the console
     * only yields, now and then where it sleeps between polls
     * (input_wait.h). Set the trigger one above
     * whatever backlog CPU 0 already has, so the first task stays on
     * CPU 0 and only the second (which pushes CPU 0 past the threshold)
     * is redirected. A fixed min_target_ready=1 assumed an empty CPU 0
     * and redirected the first task too (#1044).
     *
     * The backlog is read and the config staged inside the same
     * IRQ-masked region as the placements, so CPU 0's queue can't change
     * in between. Results are recorded and everything is cleaned up
     * before any assertion, so a failure can't leave tasks queued, IRQs
     * masked, or this config active for later tests. */
    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = 0;
    size_t blob_len = 0;
    int clear_rc = -1, stage_rc = -1, activate_rc = -1;
    uint32_t a_cpu = UINT32_MAX, b_cpu = UINT32_MAX;
    uint32_t a_queued = UNRUN_ANY_CPU, b_queued = UNRUN_ANY_CPU;
    bool unrun = true;
    struct task *a = NULL;
    struct task *b = NULL;

    /* The IRQ-masked region is a CPU fence (#1233; see
     * test_policy_custom_assign_cpu_called): a steal of `a` would fail
     * the first assert below, a steal of `b` would pass the second with
     * no redirect. The tasks are created before it. */
    a = task_create("s5_cfg_on_a", nop_entry, NULL);
    unrun_note(a);
    b = task_create("s5_cfg_on_b", nop_entry, NULL);
    unrun_note(b);
    irq_flags_t flags;
    bool fenced = a && b &&
        test_cpu_fence_begin("s5_cfg_on", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        uint32_t cpu0_backlog = sched_cpu_rq(0)->ready_count;
        payload_len = build_sched_config_payload(1u, cpu0_backlog + 1u, 2u, 1u, 1u,
                                                 payload, sizeof(payload));
        blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                         payload_len, blob, sizeof(blob));
        if (payload_len > 0 && blob_len > 0) {
            clear_rc = sched_model_clear(SCHED_MODEL_KIND_CONFIG);
            stage_rc = sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len);
            activate_rc = sched_model_activate(SCHED_MODEL_KIND_CONFIG);
        }
        if (activate_rc == 0) {
            scheduler_add_task(a);
            a_queued = a->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_CFG_AGGRESSIVE);
            scheduler_add_task(b);
            b_queued = b->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_CFG_AGGRESSIVE);
            a_cpu = a->assigned_cpu;
            b_cpu = b->assigned_cpu;
            scheduler_remove_task(a);
            scheduler_remove_task(b);
        }
        fenced = test_cpu_fence_end(flags);
    }
    if (a) unrun &= reap_unrun(a, a_queued);
    if (b) unrun &= reap_unrun(b, b_queued);
    int final_clear_rc = sched_model_clear(SCHED_MODEL_KIND_CONFIG);
    sched_set_policy(sched_find_policy("heuristic"));

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, clear_rc);
    TEST_ASSERT_EQUAL_INT(0, stage_rc);
    TEST_ASSERT_EQUAL_INT(0, activate_rc);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL_UINT32(0, a_cpu);
    TEST_ASSERT_NOT_EQUAL(0u, b_cpu);
    TEST_ASSERT_EQUAL_INT(0, final_clear_rc);
}

static void test_sched_runtime_config_activation_sets_active_blob(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    struct sched_model_status status;
    size_t payload_len = build_sched_config_payload(1u, 1u, 2u, 1u, 1u,
                                                    payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_CONFIG, &status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, status.state);
    TEST_ASSERT_EQUAL_UINT32(1u, status.has_active);
    TEST_ASSERT_EQUAL_UINT32(0u, status.has_staged);
    TEST_ASSERT_EQUAL_UINT32(0u, status.has_rollback);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)payload_len, status.active.payload_len);

    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_CONFIG));
}

static void test_sched_runtime_config_rejects_nonzero_reserved_fields(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = build_sched_config_payload(1u, 1u, 2u, 1u, 1u,
                                                    payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);

    blob[10] = 1u;
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));

    blob[10] = 0u;
    payload[10] = 1u;
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
}

static void test_sched_runtime_config_rejects_invalid_versions_and_values(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = build_sched_config_payload(1u, 1u, 2u, 1u, 1u,
                                                    payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);

    payload[6] = 2u;
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));

    payload_len = build_sched_config_payload(2u, 1u, 2u, 1u, 1u,
                                             payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));

    payload_len = build_sched_config_payload(1u, 1u, 0u, 1u, 1u,
                                             payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));

    payload_len = build_sched_config_payload(1u, 1u, 2u, 0u, 1u,
                                             payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));

    payload_len = build_sched_config_payload(1u, 1u, 2u, 1u, 0u,
                                             payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob, blob_len));
}

static void test_sched_runtime_rollback_rejects_busy_active_slot(void)
{
    uint8_t payload_a[64];
    uint8_t payload_b[64];
    uint8_t blob_a[128];
    uint8_t blob_b[128];
    struct sched_model_status status;
    const struct sched_runtime_balance_config *cfg = NULL;
    sched_runtime_token_t token = 0;
    size_t payload_len_a = build_sched_config_payload(0u, 2u, 2u, 3u, 2u,
                                                      payload_a, sizeof(payload_a));
    size_t payload_len_b = build_sched_config_payload(1u, 1u, 2u, 1u, 1u,
                                                      payload_b, sizeof(payload_b));
    size_t blob_len_a = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload_a,
                                              payload_len_a, blob_a, sizeof(blob_a));
    size_t blob_len_b = build_sched_test_blob(SCHED_MODEL_KIND_CONFIG, payload_b,
                                              payload_len_b, blob_b, sizeof(blob_b));

    TEST_ASSERT_TRUE(payload_len_a > 0);
    TEST_ASSERT_TRUE(payload_len_b > 0);
    TEST_ASSERT_TRUE(blob_len_a > 0);
    TEST_ASSERT_TRUE(blob_len_b > 0);

    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob_a, blob_len_a));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_CONFIG, blob_b, blob_len_b));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_CONFIG));

    TEST_ASSERT_EQUAL_INT(1, sched_runtime_balance_config_acquire(&cfg, &token));
    TEST_ASSERT_NOT_NULL(cfg);
    TEST_ASSERT_EQUAL_UINT32(1u, cfg->enabled);
    TEST_ASSERT_NOT_EQUAL(0u, token);

    TEST_ASSERT_EQUAL_INT(-1, sched_model_rollback(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_CONFIG, &status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, status.state);
    TEST_ASSERT_EQUAL_UINT32(1u, status.has_active);
    TEST_ASSERT_EQUAL_UINT32(1u, status.has_rollback);

    sched_runtime_balance_config_release(token);
    TEST_ASSERT_EQUAL_INT(0, sched_model_rollback(SCHED_MODEL_KIND_CONFIG));
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_CONFIG, &status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ROLLED_BACK, status.state);
    TEST_ASSERT_EQUAL_UINT32(1u, status.has_active);

    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_CONFIG));
}

static void test_sched_runtime_thresholds_activation_sets_active_blob(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    struct sched_model_status status;
    struct sched_runtime_deadline_thresholds cfg;
    size_t payload_len = build_sched_thresholds_payload(5u * 1000000u,
                                                        25u * 1000000u,
                                                        150u * 1000000u,
                                                        payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_THRESHOLDS));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_THRESHOLDS));
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_THRESHOLDS, &status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, status.state);
    TEST_ASSERT_EQUAL_UINT32(1u, status.has_active);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)payload_len, status.active.payload_len);
    TEST_ASSERT_EQUAL_INT(0, sched_runtime_deadline_thresholds_snapshot(&cfg));
    TEST_ASSERT_EQUAL_UINT64(5u * 1000000u, cfg.critical_ns);
    TEST_ASSERT_EQUAL_UINT64(25u * 1000000u, cfg.high_ns);
    TEST_ASSERT_EQUAL_UINT64(150u * 1000000u, cfg.boost_ns);

    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_THRESHOLDS));
}

static void test_sched_runtime_thresholds_reject_invalid_versions_and_ranges(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = build_sched_thresholds_payload(5u * 1000000u,
                                                        25u * 1000000u,
                                                        150u * 1000000u,
                                                        payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);

    payload[8] = 2u;
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));

    payload_len = build_sched_thresholds_payload(0u,
                                                 25u * 1000000u,
                                                 150u * 1000000u,
                                                 payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));

    payload_len = build_sched_thresholds_payload(25u * 1000000u,
                                                 25u * 1000000u,
                                                 150u * 1000000u,
                                                 payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));

    payload_len = build_sched_thresholds_payload(10u * 1000000u,
                                                 50u * 1000000u,
                                                 20u * 1000000u,
                                                 payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
}

static void test_sched_runtime_thresholds_override_deadline_boost(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = build_sched_thresholds_payload(20u * 1000000u,
                                                        80u * 1000000u,
                                                        150u * 1000000u,
                                                        payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_THRESHOLDS, payload,
                                            payload_len, blob, sizeof(blob));
    struct task *t_critical;
    struct task *t_high;
    struct task *t_boost;
    uint64_t now = slm_get_time_ns();
    irq_flags_t flags;

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_THRESHOLDS));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_THRESHOLDS, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_THRESHOLDS));

    t_critical = task_create_with_priority("thr_crit", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t_critical);
    t_high = task_create_with_priority("thr_high", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t_high);
    t_boost = task_create_with_priority("thr_boost", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(t_boost);
    TEST_ASSERT_NOT_NULL(t_critical);
    TEST_ASSERT_NOT_NULL(t_high);
    TEST_ASSERT_NOT_NULL(t_boost);

    /* #1233 class: three unpinned tasks queued on CPU 0 and reclaimed as
     * never-run; a stolen one in a thief's hands is missed by
     * scheduler_remove_task() and then destroyed while the thief queues it
     * (#1495). The deadlines, adds, reads and removes run inside a CPU
     * fence; the deadlines are set from a fresh clock read inside it, so
     * the fence's start-up time cannot shift a task across a threshold. */
    uint8_t eff_critical = 0, eff_high = 0, eff_boost = 0;
    bool fenced = test_cpu_fence_begin("thr", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        now = slm_get_time_ns();
        task_set_deadline(t_critical, now + (15u * 1000000u));
        task_set_deadline(t_high, now + (60u * 1000000u));
        task_set_deadline(t_boost, now + (120u * 1000000u));

        scheduler_add_task_to_cpu(t_critical, 0);
        scheduler_add_task_to_cpu(t_high, 0);
        scheduler_add_task_to_cpu(t_boost, 0);
        TEST_RACE_WINDOW(RI_S6_THRESHOLDS);

        eff_critical = t_critical->effective_priority;
        eff_high = t_high->effective_priority;
        eff_boost = t_boost->effective_priority;

        scheduler_remove_task(t_critical);
        scheduler_remove_task(t_high);
        scheduler_remove_task(t_boost);
        fenced = test_cpu_fence_end(flags);
    }

    bool unrun = reap_unrun(t_critical, 0u);
    unrun &= reap_unrun(t_high, 0u);
    unrun &= reap_unrun(t_boost, 0u);
    int clear_rc = sched_model_clear(SCHED_MODEL_KIND_THRESHOLDS);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_CRITICAL, eff_critical);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_HIGH, eff_high);
    TEST_ASSERT_EQUAL_UINT8(TASK_PRIORITY_LOW + 1, eff_boost);
    TEST_ASSERT_EQUAL_INT(0, clear_rc);
}

static void test_sched_runtime_rebalance_activation_sets_active_blob(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    struct sched_model_status status;
    struct sched_runtime_rebalance_config cfg;
    size_t payload_len = build_sched_rebalance_payload(1u, 7u, 3u,
                                                       payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_REBALANCE));
    TEST_ASSERT_EQUAL_INT(0, sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(0, sched_model_activate(SCHED_MODEL_KIND_REBALANCE));
    TEST_ASSERT_EQUAL_INT(0, sched_model_status(SCHED_MODEL_KIND_REBALANCE, &status));
    TEST_ASSERT_EQUAL_UINT16(SCHED_MODEL_ACTIVE, status.state);
    TEST_ASSERT_EQUAL_UINT32(1u, status.has_active);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)payload_len, status.active.payload_len);
    TEST_ASSERT_EQUAL_INT(0, sched_runtime_rebalance_config_snapshot(&cfg));
    TEST_ASSERT_EQUAL_UINT32(1u, cfg.enabled);
    TEST_ASSERT_EQUAL_UINT32(7u, cfg.interval_ticks);
    TEST_ASSERT_EQUAL_UINT32(3u, cfg.imbalance_min);

    TEST_ASSERT_EQUAL_INT(0, sched_model_clear(SCHED_MODEL_KIND_REBALANCE));
}

static void test_sched_runtime_rebalance_rejects_invalid_versions_and_values(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    size_t payload_len = build_sched_rebalance_payload(1u, 7u, 3u,
                                                       payload, sizeof(payload));
    size_t blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                            payload_len, blob, sizeof(blob));

    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);

    payload[6] = 2u;
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));

    payload_len = build_sched_rebalance_payload(2u, 7u, 3u,
                                                payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));

    payload_len = build_sched_rebalance_payload(1u, 0u, 3u,
                                                payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));

    payload_len = build_sched_rebalance_payload(1u, 7u, 0u,
                                                payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                     payload_len, blob, sizeof(blob));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_EQUAL_INT(-1, sched_model_validate_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));
    TEST_ASSERT_EQUAL_INT(-1, sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len));
}

static void test_sched_runtime_rebalance_controls_tick_migration(void)
{
    uint8_t payload[64];
    uint8_t blob[128];
    uint8_t blob_on[128];
    struct task *a;
    struct task *b;
    irq_flags_t flags;
    size_t payload_len;
    size_t blob_len;
    size_t payload_on_len;
    size_t blob_on_len;

    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Requires cpu_count >= 2");
        return;
    }

    /* Below this task, so a tick on CPU 0 can't run them before the
     * rebalance does (#1162). Rebalancing looks at queue lengths only. */
    a = task_create_with_priority("rebalance_a", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(a);
    b = task_create_with_priority("rebalance_b", nop_entry, NULL, TASK_PRIORITY_LOW);
    unrun_note(b);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);

    payload_len = build_sched_rebalance_payload(0u, 1u, 1u,
                                                payload, sizeof(payload));
    blob_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                     payload_len, blob, sizeof(blob));
    payload_on_len = build_sched_rebalance_payload(1u, 1u, 1u,
                                                   payload, sizeof(payload));
    blob_on_len = build_sched_test_blob(SCHED_MODEL_KIND_REBALANCE, payload,
                                        payload_on_len, blob_on, sizeof(blob_on));
    TEST_ASSERT_TRUE(payload_len > 0);
    TEST_ASSERT_TRUE(blob_len > 0);
    TEST_ASSERT_TRUE(payload_on_len > 0);
    TEST_ASSERT_TRUE(blob_on_len > 0);

    /* The whole sequence runs inside a CPU fence (#1233; see
     * test_policy_custom_assign_cpu_called) and is asserted after it.
     * Both tasks are unpinned so the rebalancer may move them; so may an
     * idle CPU's steal, which would fail the "disabled: nothing moves"
     * reads, or pass the "enabled: one moved" read with no rebalance. In
     * the fence only sched_rebalance_tick() can move them. */
    int rc[5] = { -1, -1, -1, -1, -1 };
    uint32_t a0 = UINT32_MAX, b0 = UINT32_MAX;
    uint32_t a1 = UINT32_MAX, b1 = UINT32_MAX;
    uint32_t a2 = UINT32_MAX, b2 = UINT32_MAX;
    bool fenced = test_cpu_fence_begin("rebalance", SCHED_FENCE_TIMEOUT_US,
                                       &flags);
    if (fenced) {
        scheduler_add_task_to_cpu(a, 0);
        scheduler_add_task_to_cpu(b, 0);
        TEST_RACE_WINDOW(RI_S6_REBALANCE);
        a0 = a->assigned_cpu;
        b0 = b->assigned_cpu;

        rc[0] = sched_model_clear(SCHED_MODEL_KIND_REBALANCE);
        rc[1] = sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob, blob_len);
        rc[2] = sched_model_activate(SCHED_MODEL_KIND_REBALANCE);
        sched_rebalance_tick(0);
        TEST_RACE_WINDOW(RI_S6_REBALANCE);
        a1 = a->assigned_cpu;
        b1 = b->assigned_cpu;

        rc[3] = sched_model_stage_blob(SCHED_MODEL_KIND_REBALANCE, blob_on, blob_on_len);
        rc[4] = sched_model_activate(SCHED_MODEL_KIND_REBALANCE);
        sched_rebalance_tick(0);
        a2 = a->assigned_cpu;
        b2 = b->assigned_cpu;

        scheduler_remove_task(a);
        scheduler_remove_task(b);
        fenced = test_cpu_fence_end(flags);
    }
    /* The rebalancer moves them on purpose, so "not moved" is checked
     * against the CPU each was on when it was removed (a2, b2). */
    bool unrun = reap_unrun(a, fenced ? a2 : UNRUN_ANY_CPU);
    unrun &= reap_unrun(b, fenced ? b2 : UNRUN_ANY_CPU);
    int clear_rc = sched_model_clear(SCHED_MODEL_KIND_REBALANCE);

    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_EQUAL_UINT32(0u, a0);
    TEST_ASSERT_EQUAL_UINT32(0u, b0);
    TEST_ASSERT_EQUAL_INT(0, rc[0]);
    TEST_ASSERT_EQUAL_INT(0, rc[1]);
    TEST_ASSERT_EQUAL_INT(0, rc[2]);
    TEST_ASSERT_EQUAL_UINT32(0u, a1);
    TEST_ASSERT_EQUAL_UINT32(0u, b1);
    TEST_ASSERT_EQUAL_INT(0, rc[3]);
    TEST_ASSERT_EQUAL_INT(0, rc[4]);
    TEST_ASSERT_TRUE(a2 != 0u || b2 != 0u);
    TEST_ASSERT_EQUAL_INT(0, clear_rc);
}
#endif

/* Failing init policy: init() returns -1 */
static int fail_init(void)
{
    return -1;
}

static const struct sched_policy_ops fail_policy = {
    .name       = "test_fail",
    .init       = fail_init,
    .shutdown   = NULL,
    .assign_cpu = stub_assign_cpu,
    .tick       = NULL,
};

/*
 * Test: sched_set_policy rejects a policy whose init() fails,
 * and the previous policy remains active.
 */
static void test_policy_init_failure_keeps_old(void)
{
    if (!sched_find_policy("test_fail")) {
        sched_register_policy(&fail_policy);
    }

    /* Start with heuristic */
    sched_set_policy(sched_find_policy("heuristic"));
    TEST_ASSERT_EQUAL_STRING("heuristic", sched_get_policy());

    /* Try switching to fail_policy — should fail */
    int ret = sched_set_policy(&fail_policy);
    TEST_ASSERT_EQUAL_INT(-1, ret);

    /* Heuristic should still be active */
    TEST_ASSERT_EQUAL_STRING("heuristic", sched_get_policy());
}

/* Tick-counting policy: tracks tick() calls */
static volatile uint32_t tick_calls[8];

static void tick_counter(uint32_t cpu)
{
    if (cpu < 8) tick_calls[cpu]++;
}

static const struct sched_policy_ops tick_policy = {
    .name       = "test_tick",
    .init       = NULL,
    .shutdown   = NULL,
    .assign_cpu = stub_assign_cpu,
    .tick       = tick_counter,
};

/*
 * Test: Policy tick() callback is invoked by scheduler_tick().
 */
static void test_policy_tick_callback_invoked(void)
{
    if (!sched_find_policy("test_tick")) {
        sched_register_policy(&tick_policy);
    }

    for (int i = 0; i < 8; i++) tick_calls[i] = 0;

    sched_set_policy(&tick_policy);

    /* scheduler_tick() is called by the timer ISR. Call it directly
     * a few times to test the tick callback. We need preempt_disabled
     * to be set so schedule() is skipped (we just want the tick call). */
    uint32_t cpu = cpu_id();
    preempt_disabled[cpu].v = 1;

    scheduler_tick();
    scheduler_tick();
    scheduler_tick();

    preempt_disabled[cpu].v = 0;

    TEST_ASSERT_TRUE(tick_calls[cpu] >= 3);

    sched_set_policy(sched_find_policy("heuristic"));
}

/*
 * Test: sched_register_policy rejects NULL and policies without assign_cpu.
 */
static void test_policy_register_rejects_invalid(void)
{
    int ret = sched_register_policy(NULL);
    TEST_ASSERT_EQUAL_INT(-1, ret);

    static const struct sched_policy_ops no_assign = {
        .name       = "bad",
        .init       = NULL,
        .shutdown   = NULL,
        .assign_cpu = NULL,
        .tick       = NULL,
    };
    ret = sched_register_policy(&no_assign);
    TEST_ASSERT_EQUAL_INT(-1, ret);
}

/*
 * Test: Heuristic policy still distributes tasks across CPUs
 * (behavioral equivalence with the old inline code).
 */
static void test_policy_heuristic_distributes_tasks(void)
{
    extern uint32_t cpu_count;
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("Single CPU — distribution not applicable");
    }

    /* Ensure heuristic is active */
    sched_set_policy(sched_find_policy("heuristic"));

    /* Previously: add-then-remove per iteration. That pattern makes
     * every task see all-empty queues and the heuristic always
     * picked CPU 0 — "distribution" collapsed to a single CPU every
     * time. The heuristic's job is to spread work across LOADED
     * queues, so keep all 8 tasks live in the queues while we
     * record placements and clean up at the end.
     *
     * We record assigned_cpu into cpu_hits[] *inside* the add-loop,
     * right after scheduler_add_task returns. #1233: that read is the
     * policy's decision only if no other CPU can steal the task first
     * (a steal rewrites assigned_cpu and can on its own make
     * cpus_used >= 2). With the tasks queued and IRQs on, another CPU
     * could also run one, after which the remove and the old `id = 0`
     * reclaim acted on a task that had run (#1213 class). So the adds,
     * reads and removes run inside a CPU fence; the tasks are created
     * before it and reaped as never-run after it. */
    const int N = 8;
    struct task *tasks[8] = {NULL};
    uint32_t cpu_hits[8] = {0};
    uint32_t queued_on[8];
    int created = 0;
    for (int i = 0; i < 8; i++) {
        queued_on[i] = UNRUN_ANY_CPU;
    }

    for (int i = 0; i < N; i++) {
        tasks[i] = task_create("dist", nop_entry, NULL);
        unrun_note(tasks[i]);
        if (tasks[i] == NULL) {
            break;
        }
        created++;
    }
    irq_flags_t flags;
    bool fenced = created == N &&
        test_cpu_fence_begin("dist", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        for (int i = 0; i < N; i++) {
            scheduler_add_task(tasks[i]);
            queued_on[i] = tasks[i]->assigned_cpu;
            TEST_RACE_WINDOW(RI_S6_HEUR_DISTRIBUTE);
            uint32_t assigned = tasks[i]->assigned_cpu;
            if (assigned < 8) cpu_hits[assigned]++;
        }

        /* Clean up all tasks before the assertion so a partial test
         * failure doesn't leak live tasks into run queues. */
        for (int i = 0; i < N; i++) {
            scheduler_remove_task(tasks[i]);
        }
        fenced = test_cpu_fence_end(flags);
    }
    bool unrun = true;
    for (int i = 0; i < created; i++) {
        unrun &= reap_unrun(tasks[i], queued_on[i]);
    }
    TEST_ASSERT_MESSAGE(created == N, "task_create failed");
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);

    int cpus_used = 0;
    for (uint32_t i = 0; i < cpu_count && i < 8; i++) {
        if (cpu_hits[i] > 0) cpus_used++;
    }
    TEST_ASSERT_MESSAGE(cpus_used >= 2,
        "Heuristic policy should distribute across multiple CPUs");
}

/* ============================================================================
 * AI Scheduler Types Tests (unconditional — ai_types.h is header-only)
 * ============================================================================ */

/*
 * Test: ai_decode_action with index 0 → all fields zero.
 */
static void test_ai_decode_action_zero(void)
{
    struct ai_sched_action a;
    ai_decode_action(0, &a);
    TEST_ASSERT_EQUAL_UINT8(0, a.core_assignment);
    TEST_ASSERT_EQUAL_UINT8(0, a.priority_adj);
    TEST_ASSERT_EQUAL_UINT8(0, a.preempt);
}

/*
 * Test: ai_decode_action correctly separates preempt, priority_adj, core.
 * Encoding: idx = core * 6 + priority_adj * 2 + preempt
 */
static void test_ai_decode_action_components(void)
{
    struct ai_sched_action a;

    /* preempt=1, priority_adj=0, core=0 → idx=1 */
    ai_decode_action(1, &a);
    TEST_ASSERT_EQUAL_UINT8(0, a.core_assignment);
    TEST_ASSERT_EQUAL_UINT8(0, a.priority_adj);
    TEST_ASSERT_EQUAL_UINT8(1, a.preempt);

    /* preempt=0, priority_adj=1, core=0 → idx=2 */
    ai_decode_action(2, &a);
    TEST_ASSERT_EQUAL_UINT8(0, a.core_assignment);
    TEST_ASSERT_EQUAL_UINT8(1, a.priority_adj);
    TEST_ASSERT_EQUAL_UINT8(0, a.preempt);

    /* preempt=0, priority_adj=0, core=1 → idx=6 */
    ai_decode_action(6, &a);
    TEST_ASSERT_EQUAL_UINT8(1, a.core_assignment);
    TEST_ASSERT_EQUAL_UINT8(0, a.priority_adj);
    TEST_ASSERT_EQUAL_UINT8(0, a.preempt);

    /* preempt=1, priority_adj=2, core=2 → idx = 2*6 + 2*2 + 1 = 17 */
    ai_decode_action(17, &a);
    TEST_ASSERT_EQUAL_UINT8(2, a.core_assignment);
    TEST_ASSERT_EQUAL_UINT8(2, a.priority_adj);
    TEST_ASSERT_EQUAL_UINT8(1, a.preempt);
}

/*
 * Test: ai_decode_action with max valid index (N_ACTIONS - 1).
 */
static void test_ai_decode_action_max(void)
{
    struct ai_sched_action a;
    /* idx = 41 (last of 42): core=6, pri_adj=2, preempt=1
     * 41 / 2 = 20 r 1 (preempt=1)
     * 20 / 3 = 6  r 2 (priority_adj=2)
     * core = 6 */
    ai_decode_action(AI_SCHED_N_ACTIONS - 1, &a);
    TEST_ASSERT_EQUAL_UINT8(1, a.preempt);
    TEST_ASSERT_EQUAL_UINT8(2, a.priority_adj);
    TEST_ASSERT_EQUAL_UINT8((AI_SCHED_N_ACTIONS - 1) / 6, a.core_assignment);
}

/*
 * Test: All valid action indices produce in-range component values.
 */
static void test_ai_decode_action_all_valid(void)
{
    struct ai_sched_action a;
    for (int i = 0; i < AI_SCHED_N_ACTIONS; i++) {
        ai_decode_action(i, &a);
        TEST_ASSERT_TRUE(a.preempt <= 1);
        TEST_ASSERT_TRUE(a.priority_adj <= 2);
        /* core_assignment upper bound depends on N_ACTIONS */
        TEST_ASSERT_TRUE(a.core_assignment < (AI_SCHED_N_ACTIONS + 5) / 6);
    }
}

/*
 * Test: State vector dimension constants are self-consistent.
 * (The _Static_assert in ai_types.h catches compile-time errors,
 * but this verifies the runtime values match expectations.)
 */
static void test_ai_state_dim_constants(void)
{
    TEST_ASSERT_EQUAL_INT(108, AI_STATE_DIM);
    TEST_ASSERT_EQUAL_INT(6, AI_STATE_NUM_CORES);
    TEST_ASSERT_EQUAL_INT(6, AI_FEATURES_PER_CORE);
    TEST_ASSERT_EQUAL_INT(8, AI_STATE_NUM_TASKS);
    TEST_ASSERT_EQUAL_INT(8, AI_FEATURES_PER_TASK);
    TEST_ASSERT_EQUAL_INT(8, AI_GLOBAL_FEATURES);
    TEST_ASSERT_EQUAL_INT(AI_STATE_NUM_CORES * AI_FEATURES_PER_CORE +
                          AI_STATE_NUM_TASKS * AI_FEATURES_PER_TASK +
                          AI_GLOBAL_FEATURES, AI_STATE_DIM);
}

/*
 * Test: MLP layer dimensions form a valid chain.
 */
static void test_ai_mlp_layer_dims(void)
{
    /* Each layer's output must match the next layer's input */
    TEST_ASSERT_EQUAL_INT(AI_STATE_DIM, AI_MLP_LAYER0_IN);
    TEST_ASSERT_EQUAL_INT(AI_MLP_LAYER0_OUT, AI_MLP_LAYER1_IN);
    TEST_ASSERT_EQUAL_INT(AI_MLP_LAYER1_OUT, AI_MLP_LAYER2_IN);
    TEST_ASSERT_EQUAL_INT(AI_MLP_LAYER2_OUT, AI_MLP_LAYER3_IN);
    TEST_ASSERT_EQUAL_INT(AI_SCHED_N_ACTIONS, AI_MLP_LAYER3_OUT);
}

/* ============================================================================
 * AI Scheduler Library Tests (only when CONFIG_AI_SCHEDULER is enabled)
 * ============================================================================ */

#if defined(CONFIG_AI_SCHEDULER)

/*
 * Test: ai_extract_state writes to all 108 floats.
 * Verifies the function doesn't crash and overwrites the sentinel pattern.
 * Note: uses memset/byte checks because this test file is compiled
 * with -mgeneral-regs-only (no FP instructions).
 */
static void test_ai_extract_state_writes_all(void)
{
    float state[AI_STATE_DIM];
    /* Fill with 0xDE sentinel pattern */
    memset(state, 0xDE, sizeof(state));

    ai_extract_state(state);

    /* Verify that every 4-byte float slot was written.
     * Check that no float still has the exact sentinel pattern (0xDEDEDEDE).
     * A float with all bytes 0xDE = ~-1.845e+29 — extremely unlikely to be
     * a valid feature value (features are in [0, ~1] range). */
    uint32_t sentinel = 0xDEDEDEDE;
    uint32_t *words = (uint32_t *)state;
    int unwritten = 0;
    for (int i = 0; i < AI_STATE_DIM; i++) {
        if (words[i] == sentinel) unwritten++;
    }
    TEST_ASSERT_EQUAL_INT(0, unwritten);
}

/*
 * AI inference math tests (require both CONFIG_AI_SCHEDULER and ENABLE_BOOT_TESTS).
 * These call helper functions in ai_test_helpers.c (compiled with FP
 * enabled in the ai_sched library). Each helper returns 0 on pass.
 */
#if defined(ENABLE_BOOT_TESTS)
extern int ai_test_matvec_basic(void);
extern int ai_test_matvec_identity(void);
extern int ai_test_matvec_zero_weights(void);
extern int ai_test_relu_mixed(void);
extern int ai_test_relu_all_positive(void);
extern int ai_test_relu_all_negative(void);
extern int ai_test_argmax_basic(void);
extern int ai_test_argmax_last(void);
extern int ai_test_argmax_first(void);
extern int ai_test_argmax_tie(void);
extern int ai_test_argmax_negative(void);
extern int ai_test_mlp_stub_inference(void);
extern int ai_test_ppo_stub_inference(void);
extern int ai_test_validate_action(void);
extern int ai_test_argmax_empty(void);
extern int ai_test_argmax_single(void);
extern int ai_test_relu_single_neg(void);
extern int ai_test_relu_empty(void);
extern int ai_test_matvec_single_row(void);
extern int ai_test_matvec_8x8(void);
extern int ai_test_mlp_null_state(void);
extern int ai_test_ppo_null_state(void);
extern int ai_test_mlp_action_bounds(void);
extern int ai_test_decode_roundtrip(void);

static void test_ai_matvec_basic(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_matvec_basic()); }

static void test_ai_matvec_identity(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_matvec_identity()); }

static void test_ai_matvec_zero_weights(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_matvec_zero_weights()); }

static void test_ai_relu_mixed(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_relu_mixed()); }

static void test_ai_relu_all_positive(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_relu_all_positive()); }

static void test_ai_relu_all_negative(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_relu_all_negative()); }

static void test_ai_argmax_basic(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_basic()); }

static void test_ai_argmax_last(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_last()); }

static void test_ai_argmax_first(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_first()); }

static void test_ai_argmax_tie(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_tie()); }

static void test_ai_argmax_negative(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_negative()); }

static void test_ai_mlp_forward_pass(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_mlp_stub_inference()); }

static void test_ai_ppo_forward_pass(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_ppo_stub_inference()); }

static void test_ai_validate_action_bounds(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_validate_action()); }

static void test_ai_argmax_empty(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_empty()); }

static void test_ai_argmax_single(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_argmax_single()); }

static void test_ai_relu_single_neg(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_relu_single_neg()); }

static void test_ai_relu_empty(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_relu_empty()); }

static void test_ai_matvec_single_row(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_matvec_single_row()); }

static void test_ai_matvec_8x8(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_matvec_8x8()); }

static void test_ai_mlp_null_state(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_mlp_null_state()); }

static void test_ai_ppo_null_state(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_ppo_null_state()); }

static void test_ai_mlp_action_bounds_check(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_mlp_action_bounds()); }

static void test_ai_decode_roundtrip(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_decode_roundtrip()); }

/* State extraction tests (M4) */
extern int ai_test_extract_state_core_type(void);
extern int ai_test_extract_state_task_zero_fill(void);
extern int ai_test_extract_state_global_offset(void);
extern int ai_test_extract_state_utilization_range(void);

static void test_ai_state_core_type(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_core_type()); }

static void test_ai_state_task_zero_fill(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_task_zero_fill()); }

static void test_ai_state_global_offset(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_global_offset()); }

static void test_ai_state_utilization_range(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_utilization_range()); }

extern int ai_test_extract_state_core_zero_fill(void);
extern int ai_test_extract_state_isolated_core(void);
extern int ai_test_extract_state_task_features(void);

static void test_ai_state_core_zero_fill(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_core_zero_fill()); }

static void test_ai_state_isolated_core(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_isolated_core()); }

static void test_ai_state_task_features(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_extract_state_task_features()); }

/* M6+M7: FP context and AI policy integration tests */
extern int ai_test_policy_mlp_end_to_end(void);
extern int ai_test_fp_repeated_save_restore(void);
extern int ai_test_fp_state_size(void);
extern int ai_test_policy_dispatches_any_affinity(void);

static void test_ai_policy_mlp_end_to_end(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_policy_mlp_end_to_end()); }

static void test_ai_fp_repeated_save_restore(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_fp_repeated_save_restore()); }

static void test_ai_fp_state_size(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_fp_state_size()); }

static void test_ai_policy_dispatches_any_affinity(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_policy_dispatches_any_affinity()); }

/* M8: Fallback and isolation tests */
extern int ai_test_policy_fallback(void);
extern int ai_test_policy_respects_isolation(void);

static void test_ai_policy_fallback(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_policy_fallback()); }

static void test_ai_policy_respects_isolation(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_policy_respects_isolation()); }

/* M8: Performance, stress, and integration tests */
extern int ai_test_inference_latency(void);
extern int ai_test_state_extraction_latency(void);
extern int ai_test_fp_latency(void);
extern int ai_test_scheduler_stress(void);
extern int ai_test_mixed_policy_switch(void);

static void test_ai_inference_latency(void)
{
    int avg_ns = ai_test_inference_latency();
    /* Just verify it completed (QEMU timing unreliable for latency bounds) */
    TEST_ASSERT_TRUE(avg_ns >= 0);
}

static void test_ai_state_extraction_latency(void)
{
    int avg_ns = ai_test_state_extraction_latency();
    TEST_ASSERT_TRUE(avg_ns >= 0);
}

static void test_ai_fp_save_restore_latency(void)
{
    int avg_ns = ai_test_fp_latency();
    TEST_ASSERT_TRUE(avg_ns >= 0);
}

static void test_ai_scheduler_stress(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_scheduler_stress()); }

static void test_ai_mixed_policy_switch(void)
{ TEST_ASSERT_EQUAL_INT(0, ai_test_mixed_policy_switch()); }

#endif /* ENABLE_BOOT_TESTS — math test helpers */

/*
 * Test: arrival_time_ns is set when a task is added to the scheduler.
 * This is an integer test (no FP) so it doesn't need ENABLE_BOOT_TESTS.
 */
static void test_ai_arrival_time_set(void)
{
#ifdef CONFIG_AI_SCHEDULER
    struct task *t = task_create("arr_test", nop_entry, NULL);
    unrun_note(t);
    TEST_ASSERT_NOT_NULL(t);

    task_set_affinity(t, 0);
    irq_flags_t flags = irq_save();

    uint64_t before = slm_get_time_ns();
    scheduler_add_task(t);
    uint64_t after = slm_get_time_ns();

    /* arrival_time_ns should be set to a time between before and after */
    TEST_ASSERT_TRUE(t->arrival_time_ns >= before);
    TEST_ASSERT_TRUE(t->arrival_time_ns <= after);

    scheduler_remove_task(t);
    irq_restore(flags);
    bool unrun = reap_unrun(t, 0u);
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
#else
    TEST_IGNORE_MESSAGE("CONFIG_AI_SCHEDULER not enabled");
#endif
}

/*
 * Shell command tests for sched (M8).
 * cmd_sched is always compiled but AI subcommands only work with CONFIG_AI_SCHEDULER.
 */
extern int cmd_sched(int argc, char **argv);

static void test_sched_cmd_no_args(void)
{
    /* sched with no args should show current policy and return 0 */
    char *argv[] = {"sched"};
    int ret = cmd_sched(1, argv);
    TEST_ASSERT_EQUAL_INT(0, ret);
}

static void test_sched_cmd_policy_list(void)
{
    /* sched policy should list policies and return 0 */
    char *argv[] = {"sched", "policy"};
    int ret = cmd_sched(2, argv);
    TEST_ASSERT_EQUAL_INT(0, ret);
}

static void test_sched_cmd_stats(void)
{
    /* sched stats should show statistics and return 0 */
    char *argv[] = {"sched", "stats"};
    int ret = cmd_sched(2, argv);
    TEST_ASSERT_EQUAL_INT(0, ret);
}

static void test_sched_cmd_invalid(void)
{
    /* sched with invalid subcommand should return 1 */
    char *argv[] = {"sched", "bogus"};
    int ret = cmd_sched(2, argv);
    TEST_ASSERT_EQUAL_INT(1, ret);
}

/*
 * Test: Per-CPU utilization counters exist in the run queue struct.
 */
static void test_ai_utilization_counters_exist(void)
{
#ifdef CONFIG_AI_SCHEDULER
    struct cpu_runqueue *rq = sched_cpu_rq(0);
    /* total_ticks should be advancing (scheduler_tick increments it) */
    TEST_ASSERT_TRUE(rq->total_ticks > 0);
    /* running_ticks <= total_ticks */
    TEST_ASSERT_TRUE(rq->running_ticks <= rq->total_ticks);
#else
    TEST_IGNORE_MESSAGE("CONFIG_AI_SCHEDULER not enabled");
#endif
}

/*
 * Test: AI policies (ai_mlp, ai_ppo) are registered and findable.
 */
static void test_ai_policies_registered(void)
{
    const struct sched_policy_ops *mlp = sched_find_policy("ai_mlp");
    TEST_ASSERT_NOT_NULL(mlp);
    TEST_ASSERT_EQUAL_STRING("ai_mlp", mlp->name);
    TEST_ASSERT_NOT_NULL(mlp->assign_cpu);

    const struct sched_policy_ops *ppo = sched_find_policy("ai_ppo");
    TEST_ASSERT_NOT_NULL(ppo);
    TEST_ASSERT_EQUAL_STRING("ai_ppo", ppo->name);
    TEST_ASSERT_NOT_NULL(ppo->assign_cpu);
}

/*
 * Test: Can switch to ai_mlp policy and back to heuristic.
 */
static void test_ai_policy_switch_to_mlp_and_back(void)
{
    const struct sched_policy_ops *mlp = sched_find_policy("ai_mlp");
    TEST_ASSERT_NOT_NULL(mlp);

    int ret = sched_set_policy(mlp);
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_STRING("ai_mlp", sched_get_policy());

    /* Tasks should still be assignable (AI policy picks a valid CPU).
     * #1233: inside a CPU fence, so that no other CPU steals or runs the
     * unpinned task before the remove and the reclaim (#1213 class); the
     * task is created before the fence and the assert comes after it
     * (an assert inside used to return with IRQs masked). */
    struct task *t = task_create("ai_test", nop_entry, NULL);
    unrun_note(t);
    uint32_t placed = UINT32_MAX;
    uint32_t queued_on = UNRUN_ANY_CPU;
    bool unrun = true;
    irq_flags_t flags;
    bool fenced = t != NULL &&
        test_cpu_fence_begin("ai_test", SCHED_FENCE_TIMEOUT_US, &flags);
    if (fenced) {
        scheduler_add_task(t);
        queued_on = t->assigned_cpu;
        TEST_RACE_WINDOW(RI_S6_AI_MLP_SWITCH);
        placed = t->assigned_cpu;
        scheduler_remove_task(t);
        fenced = test_cpu_fence_end(flags);
    }
    if (t) {
        unrun = reap_unrun(t, queued_on);
    }
    if (t == NULL || !fenced || !unrun || placed >= cpu_count) {
        (void)sched_set_policy(sched_find_policy("heuristic"));
    }
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_TRUE_MESSAGE(unrun, UNRUN_MSG);
    TEST_ASSERT_MESSAGE(placed < cpu_count,
        "AI policy assigned to invalid CPU");

    /* Switch back */
    ret = sched_set_policy(sched_find_policy("heuristic"));
    TEST_ASSERT_EQUAL_INT(0, ret);
    TEST_ASSERT_EQUAL_STRING("heuristic", sched_get_policy());
}


/*
 * Test: fp_save and fp_restore are callable and don't crash.
 * (Full FP register verification requires M6; this just tests linkage
 * and basic operation.)
 */
extern void fp_save(void *state);
extern void fp_restore(const void *state);

static void test_fp_save_restore_callable(void)
{
    /* 528 bytes = 32 x 16 (V regs) + 4 (fpcr) + 4 (fpsr), 16-byte aligned */
    alignas(16) uint8_t fp_state[528];

    /* Zero the state buffer */
    for (int i = 0; i < 528; i++) {
        fp_state[i] = 0;
    }

    /* These should not crash */
    fp_save(fp_state);
    fp_restore(fp_state);

    /* If we got here, save/restore linkage and basic operation work */
    TEST_PASS();
}

#endif /* CONFIG_AI_SCHEDULER */

/* Run-queue init and `sched stats` tests that run on every build. */

/*
 * #1045: sched_runqueue_clear must zero the whole run queue, the AI
 * tick counters included. A field-by-field init once missed the
 * counters, which then held leftover data after kexec (the queues lived
 * in unzeroed NC memory at the time). BSS starts zeroed, so poison a
 * local queue instead.
 */
static void test_sched_runqueue_clear_zeroes_all_fields(void)
{
    struct cpu_runqueue rq;
    __builtin_memset(&rq, 0xA5, sizeof(rq));
    sched_runqueue_clear(&rq);
    const uint8_t *p = (const uint8_t *)&rq;
    for (size_t i = 0; i < sizeof(rq); i++) {
        TEST_ASSERT_EQUAL_HEX8(0, p[i]);
    }
    TEST_ASSERT_NULL(rq.head);
    TEST_ASSERT_NULL(rq.tail);
    TEST_ASSERT_NULL(rq.idle_task);
    TEST_ASSERT_NULL(rq.zombie);
    TEST_ASSERT_EQUAL_UINT32(0, rq.ready_count);
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_EQUAL_UINT64(0, rq.running_ticks);
    TEST_ASSERT_EQUAL_UINT64(0, rq.total_ticks);
#endif
    sched_runqueue_clear(NULL);   /* tolerated */
}

/*
 * #1045: utilization must be a fraction on every online CPU. Garbage
 * starting counters showed up as e.g. "CPU 2: 337%".
 */
static void test_ai_utilization_at_most_total_all_cpus(void)
{
#ifdef CONFIG_AI_SCHEDULER
    for (uint32_t c = 0; c < cpu_count; c++) {
        struct cpu_runqueue *rq = sched_cpu_rq(c);
        /* Read running before total: scheduler_tick bumps total first,
         * so this order cannot see running > total even if a tick
         * lands between the two loads. */
        uint64_t run = *(volatile uint64_t *)&rq->running_ticks;
        uint64_t tot = *(volatile uint64_t *)&rq->total_ticks;
        TEST_ASSERT_TRUE(run <= tot);
    }
#else
    TEST_IGNORE_MESSAGE("CONFIG_AI_SCHEDULER not enabled");
#endif
}

extern int cmd_sched(int argc, char **argv);

/* `sched stats gpu-reset` resets on AI scheduler builds and is
 * refused (rc 1) elsewhere rather than silently printing stats. */
static void test_sched_cmd_stats_gpu_reset(void)
{
    char *argv[] = {"sched", "stats", "gpu-reset"};
#ifdef CONFIG_AI_SCHEDULER
    TEST_ASSERT_EQUAL_INT(0, cmd_sched(3, argv));
#else
    TEST_ASSERT_EQUAL_INT(1, cmd_sched(3, argv));
#endif
}

/* ============================================================================
 * Regression Tests: Pi 5 Fixes (April 2026)
 *
 * These tests catch regressions in fixes that were required for Pi 5 hardware.
 * They run on all platforms (QEMU included) to ensure the fixes don't break
 * anything and that the underlying invariants are maintained.
 * ============================================================================ */

/*
 * Regression: sched_set_policy must not enable IRQs mid-switch.
 *
 * On Pi 5, enabling IRQs inside sched_set_policy caused a timer tick that
 * preempted the caller. The idle task then ran with IRQs masked (DAIF.I=1
 * from context restore) and never re-enabled them, hanging the system.
 *
 * Fix: sched_set_policy wraps the entire init/swap/shutdown in irq_save/restore.
 * This test switches policies 50 times under normal scheduling to verify no hang.
 */
static void test_policy_switch_no_hang(void)
{
    if (!sched_find_policy("test_stub")) {
        sched_register_policy(&stub_policy);
    }

    const struct sched_policy_ops *heuristic = sched_find_policy("heuristic");
    TEST_ASSERT_NOT_NULL(heuristic);

    for (int i = 0; i < 50; i++) {
        int ret = sched_set_policy(&stub_policy);
        TEST_ASSERT_EQUAL_INT(0, ret);
        ret = sched_set_policy(heuristic);
        TEST_ASSERT_EQUAL_INT(0, ret);
    }
    /* If we reach here, no hang occurred during rapid policy switching */
    TEST_PASS();
}

/*
 * Regression: hardware timer counter must always advance.
 *
 * On Pi 5, pit_ticks does not advance while tasks run (IRQs masked).
 * Component timeouts were changed to use timer_get_count() which reads
 * the always-running hardware counter. This test verifies the counter
 * advances even without timer IRQs.
 */
static void test_hw_timer_counter_advances(void)
{
    uint64_t t1 = timer_get_count();

    /* Small busy-wait — counter should advance even with IRQs masked */
    for (volatile int i = 0; i < 10000; i++) {}

    uint64_t t2 = timer_get_count();
    TEST_ASSERT_MESSAGE(t2 > t1,
        "Hardware timer counter did not advance (timer_get_count broken)");

    /* Verify frequency is reasonable (> 1 MHz) */
    uint64_t freq = timer_get_frequency();
    TEST_ASSERT_MESSAGE(freq > 1000000,
        "Timer frequency unreasonably low (< 1 MHz)");
}

/*
 * Regression: UART output works mid-boot and the locked variants do
 * not deadlock.
 */
static void test_uart_output_after_init(void)
{
    /* If this test runs at all, UART output is working.
     * The test framework itself uses uart_puts for [PASS]/[FAIL].
     * Explicitly test both locked and unlocked variants. */
    uart_puts_unlocked("");   /* Empty string, unlocked */
    uart_puts("");            /* Empty string, locked */
    uart_printf("%s", "");    /* Empty format, locked */
    TEST_PASS();
}

#if !defined(PLATFORM_X86_64)
/*
 * #1047: tasks are created with DAIF.I=1 and used to run their whole
 * life masked (irq_restore restores the masked flags), so the timer
 * could only interrupt idle and never preempt a task. The entry
 * trampoline now unmasks wherever task_entry_unmasks_irq says it is
 * safe. Check a fresh task's DAIF on CPU 0 and, if present, CPU 1.
 */
static volatile uint64_t daif_probe_val;
static volatile uint32_t daif_probe_cpu;
static volatile int daif_probe_done;

static void daif_probe_entry(void *arg)
{
    (void)arg;
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    daif_probe_val = daif;
    daif_probe_cpu = cpu_id();
    __asm__ volatile("dsb sy" ::: "memory");
    daif_probe_done = 1;
}

static void daif_probe_on(uint32_t cpu)
{
    daif_probe_done = 0;
    struct task *t = task_create("daif_probe", daif_probe_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    t->cpu_affinity = cpu;
    scheduler_add_task_to_cpu(t, cpu);
    /* Wall-clock bound: the old 200,000 yields lasted 460 ms on Pi 5 with
     * the NC axis (2.3 us per yield, C1 run 2); 1 s, rounded up. */
    (void)test_wait_int_at_least("daif_probe", &daif_probe_done, 1,
                                 TEST_WAIT_S(1));
    if (!daif_probe_done) {
        scheduler_terminate_task(t);
        task_destroy(t);
        TEST_FAIL_MESSAGE("daif_probe task never ran");
        return;
    }
    (void)test_wait_task_terminated("daif_probe_exit", t, TEST_WAIT_S(1));
    if (t->state != TASK_TERMINATED) {
        /* Still queued or running: take it off the run queue before
         * freeing it, as the never-ran path does. */
        scheduler_terminate_task(t);
    }
    task_destroy(t);
    TEST_ASSERT_EQUAL_UINT32(cpu, daif_probe_cpu);
    bool masked = (daif_probe_val & 0x80u) != 0;
    TEST_ASSERT_EQUAL(task_entry_unmasks_irq(cpu) ? false : true, masked);
}

static void test_task_entry_unmasks_irq(void)
{
    TEST_ASSERT_TRUE(task_entry_unmasks_irq(0));
    daif_probe_on(0);
    if (cpu_count > 1) {
        daif_probe_on(1);
    }
}
#endif

/*
 * Regression (#1047): the UART console waits for input by polling with
 * yield(), and scheduler_tick counted every such tick as running time,
 * so CPU 0's utilization (an AI-scheduler input) read 100% at an idle
 * prompt. A task marked with task_input_wait_begin() must not count as
 * running; the idle task never does; an ordinary task does.
 */
static void test_input_wait_not_counted_as_running(void)
{
    TEST_ASSERT_FALSE(task_counts_as_running(NULL));

    struct task *t = task_create("iw_test", nop_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);
    TEST_ASSERT_EQUAL_UINT8(0, t->input_wait);   /* no reset on slot reuse yet: #1665 */
    TEST_ASSERT_TRUE(task_counts_as_running(t));
    t->input_wait = 1;
    TEST_ASSERT_FALSE(task_counts_as_running(t));
    t->input_wait = 0;
    t->flags |= TASK_FLAG_IDLE;
    TEST_ASSERT_FALSE(task_counts_as_running(t));
    t->flags &= (uint8_t)~TASK_FLAG_IDLE;
    t->state = TASK_TERMINATED;   /* never scheduled; task_destroy needs it */
    task_destroy(t);
}

/* begin/end mark the *current* task and nest (an inner wait does not
 * clear an outer one). */
static void test_input_wait_begin_end_nest(void)
{
    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);
    uint8_t saved = self->input_wait;
    self->input_wait = 0;

    uint8_t outer = task_input_wait_begin();
    TEST_ASSERT_EQUAL_UINT8(0, outer);
    TEST_ASSERT_FALSE(task_counts_as_running(self));
    uint8_t inner = task_input_wait_begin();
    TEST_ASSERT_EQUAL_UINT8(1, inner);
    task_input_wait_end(inner);
    TEST_ASSERT_FALSE(task_counts_as_running(self));   /* still waiting */
    task_input_wait_end(outer);
    TEST_ASSERT_EQUAL_UINT8(0, self->input_wait);

    self->input_wait = saved;
}

/*
 * Regression: tasks created with task_create use CPU 0 pinning for FFI tests.
 *
 * On Pi 5, slm_task_create dispatches tasks via round-robin which can send
 * them to secondary CPUs. Without cache coherency, shared flags (like
 * ffi_task_proceed) are invisible cross-CPU. FFI tests must use
 * task_create + scheduler_add_task_to_cpu to pin to CPU 0.
 *
 * This test verifies that task_create followed by scheduler_add_task_to_cpu
 * correctly places the task on the specified CPU.
 */
static void test_task_pinned_to_cpu0(void)
{
    struct task *t = task_create("pin_test", nop_entry, NULL);
    TEST_ASSERT_NOT_NULL(t);

    /* The task stays unpinned (cpu_affinity ANY), as in the FFI tests
     * this guards. Under WORK_STEALING scheduler_add_task_to_cpu() also
     * publishes it to CPU 0's steal deque, and an idle CPU could take it
     * before the read below (assigned_cpu 1, 1 of 20 WORK_STEALING=ON
     * runs, #1233). The read is taken inside a CPU fence, where no other
     * CPU can steal, so it checks only what scheduler_add_task_to_cpu()
     * did. */
    irq_flags_t flags;
    bool fenced = test_cpu_fence_begin("pin_test", SCHED_FENCE_TIMEOUT_US,
                                       &flags);
    uint32_t placed = UINT32_MAX;
    if (fenced) {
        scheduler_add_task_to_cpu(t, 0);
        TEST_RACE_WINDOW(RI_S6_PINNED_CPU0);
        placed = t->assigned_cpu;
        fenced = test_cpu_fence_end(flags);
    } else {
        scheduler_add_task_to_cpu(t, 0);
    }
    TEST_ASSERT_TRUE_MESSAGE(fenced, "CPU fence failed (see [cpu_fence])");
    TEST_ASSERT_EQUAL_UINT32(0, placed);

    /* Clean up. Wall-clock bound: the old 100,000 yields lasted 230 ms on
     * Pi 5 with the NC axis (2.3 us per yield, C1 run 2); 1 s floor. */
    (void)test_wait_task_terminated("pin_test", t, TEST_WAIT_S(1));
    task_destroy(t);
}

/* ============================================================================
 * Real-workload comparison harness tests (#882, sub-ticket of #61)
 *
 * The harness lives in `kernel/sched/ai/workloads.c` and is exercised
 * from the shell via `bench sched-policy --workload <name>`. These
 * tests pin the public API (workload lookup, result struct shape) so a
 * future refactor can't silently change the table the docs cite.
 * ============================================================================ */

#ifdef CONFIG_AI_SCHEDULER
#include "../sched/ai/workloads.h"

/* Integer-only smoke: lookup table is what `bench sched-policy
 * --list-workloads` advertises and what the sibling-repo training
 * pipeline expects to read back. */
static void test_bench_workload_find_known_names(void)
{
    TEST_ASSERT_EQUAL_UINT32(4, bench_workload_count());

    const struct bench_workload *mixed = bench_workload_find("mixed");
    TEST_ASSERT_NOT_NULL(mixed);
    TEST_ASSERT_NOT_NULL(mixed->templates);
    TEST_ASSERT_TRUE(mixed->n_templates >= 1);
    TEST_ASSERT_TRUE(mixed->n_tasks_total > 0);
    TEST_ASSERT_TRUE(mixed->n_tasks_total <= BENCH_WORKLOAD_MAX_TASKS);

    TEST_ASSERT_NOT_NULL(bench_workload_find("deadline-heavy"));
    TEST_ASSERT_NOT_NULL(bench_workload_find("latency-sensitive"));
    TEST_ASSERT_NOT_NULL(bench_workload_find("cpu-bound"));

    TEST_ASSERT_NULL(bench_workload_find("does-not-exist"));
    TEST_ASSERT_NULL(bench_workload_find(NULL));

    /* Pin a representative template value so a future edit that
     * accidentally changes a workload's runtime by an order of
     * magnitude surfaces here rather than in silent table drift. */
    TEST_ASSERT_TRUE(mixed->templates[0].est_runtime_us > 0);
    TEST_ASSERT_TRUE(mixed->templates[0].est_runtime_us < 10000);
    TEST_ASSERT_TRUE(mixed->arrival_spacing_us < 10000);
}

static void test_bench_workload_get_enumerates_all(void)
{
    /* Every index < count must return a populated workload; every
     * index >= count must return NULL. This keeps `--list-workloads`
     * honest against a future entry being added without bumping the
     * count or vice versa. */
    uint32_t n = bench_workload_count();
    for (uint32_t i = 0; i < n; i++) {
        const struct bench_workload *wl = bench_workload_get(i);
        TEST_ASSERT_NOT_NULL(wl);
        TEST_ASSERT_NOT_NULL(wl->name);
        TEST_ASSERT_NOT_NULL(wl->templates);
        TEST_ASSERT_TRUE(wl->n_templates >= 1);
        TEST_ASSERT_TRUE(wl->n_tasks_total > 0);
    }
    TEST_ASSERT_NULL(bench_workload_get(n));
    TEST_ASSERT_NULL(bench_workload_get(n + 100));
}

static void test_bench_workload_run_rejects_bad_args(void)
{
    struct bench_workload_result r;
    const struct sched_policy_ops *heur = sched_find_policy("heuristic");
    const struct bench_workload *mixed = bench_workload_find("mixed");
    TEST_ASSERT_NOT_NULL(heur);
    TEST_ASSERT_NOT_NULL(mixed);

    TEST_ASSERT_EQUAL_INT(-1, bench_workload_run(NULL, mixed, &r));
    TEST_ASSERT_EQUAL_INT(-1, bench_workload_run(heur, NULL, &r));
    TEST_ASSERT_EQUAL_INT(-1, bench_workload_run(heur, mixed, NULL));
}

#if defined(ENABLE_BOOT_TESTS)
/* End-to-end: heuristic policy + mixed workload. We don't assert any
 * specific scheduling-quality threshold (QEMU timing is jittery and
 * the harness is characterization-only per #848). Instead we pin the
 * invariants that downstream tooling depends on: dispatch != 0,
 * `tasks_completed <= tasks_dispatched`, percentile fields populated
 * when any task completed, throughput nonzero when any task
 * completed. */
static void test_bench_workload_run_heuristic_mixed(void)
{
    const struct sched_policy_ops *heur = sched_find_policy("heuristic");
    const struct bench_workload *mixed = bench_workload_find("mixed");
    TEST_ASSERT_NOT_NULL(heur);
    TEST_ASSERT_NOT_NULL(mixed);

    struct bench_workload_result r = { 0 };
    int rc = bench_workload_run(heur, mixed, &r);
    TEST_ASSERT_EQUAL_INT(0, rc);

    TEST_ASSERT_TRUE(r.tasks_dispatched > 0);
    TEST_ASSERT_TRUE(r.tasks_dispatched <= mixed->n_tasks_total);
    TEST_ASSERT_TRUE(r.tasks_completed <= r.tasks_dispatched);
    TEST_ASSERT_TRUE(r.deadline_misses <= r.deadline_tasks);
    TEST_ASSERT_TRUE(r.duration_ns > 0);
    if (r.tasks_completed > 0) {
        TEST_ASSERT_TRUE(r.completion_p50_us <= r.completion_p99_us);
        TEST_ASSERT_TRUE(r.completion_p99_us <= r.completion_max_us);
        TEST_ASSERT_TRUE(r.throughput_milli > 0);
    }

    /* Sum of per-CPU completions == total completions (no records
     * leak past the cpu_completions[] array). */
    uint32_t cpu_sum = 0;
    for (uint32_t i = 0; i < MAX_CPUS; i++) {
        cpu_sum += r.cpu_completions[i];
    }
    TEST_ASSERT_EQUAL_UINT32(r.tasks_completed, cpu_sum);
}
#endif /* ENABLE_BOOT_TESTS */

/* ============================================================================
 * AI-decision trace tests (#880, sub-ticket of #61)
 *
 * Pin the wire-format constants the sibling-repo ingester depends on,
 * and round-trip start→record→dump→parse so future layout changes
 * surface here before the ingester silently mis-parses.
 * ============================================================================ */

#include "sched_trace_ai.h"
#include "string.h"

static void test_aitrace_format_constants(void)
{
    TEST_ASSERT_EQUAL_UINT32(0x53544C53u, SCHED_TRACE_AI_MAGIC);
    TEST_ASSERT_EQUAL_UINT32(1u, SCHED_TRACE_AI_VERSION);
    TEST_ASSERT_EQUAL_UINT32(480u, SCHED_TRACE_AI_RECORD_SIZE);
    TEST_ASSERT_EQUAL_UINT32(108u, SCHED_TRACE_AI_STATE_DIM);
    /* Compile-time _Static_assert in the header already enforces
     * sizeof(record) == 480 and sizeof(header) == 32. The runtime
     * checks below are belt-and-suspenders against a struct-layout
     * regression that somehow slips through. */
    TEST_ASSERT_EQUAL_INT(480, (int)sizeof(struct sched_trace_ai_record));
    TEST_ASSERT_EQUAL_INT(32, (int)sizeof(struct sched_trace_ai_file_header));
}

static void test_aitrace_start_stop_idempotent(void)
{
    TEST_ASSERT_EQUAL_INT(0, sched_trace_ai_init());
    TEST_ASSERT_EQUAL_INT(0, sched_trace_ai_init());

    sched_trace_ai_stop();
    TEST_ASSERT_FALSE(sched_trace_ai_is_enabled());

    sched_trace_ai_start();
    TEST_ASSERT_TRUE(sched_trace_ai_is_enabled());

    sched_trace_ai_stop();
    TEST_ASSERT_FALSE(sched_trace_ai_is_enabled());

    /* Re-start clears prior records. */
    sched_trace_ai_start();
    TEST_ASSERT_EQUAL_UINT64(0u, (uint64_t)sched_trace_ai_total_events());
    sched_trace_ai_stop();
}

static void test_aitrace_disabled_record_is_noop(void)
{
    sched_trace_ai_init();
    sched_trace_ai_stop();
    sched_trace_ai_clear();
    TEST_ASSERT_EQUAL_UINT64(0u, (uint64_t)sched_trace_ai_total_events());

    sched_trace_ai_record_decision(NULL, "test", 0);
    sched_trace_ai_record_completion(NULL);
    TEST_ASSERT_EQUAL_UINT64(0u, (uint64_t)sched_trace_ai_total_events());
}

static void test_aitrace_dump_roundtrip(void)
{
    sched_trace_ai_init();
    sched_trace_ai_clear();
    sched_trace_ai_start();

    struct task *self = task_current();
    TEST_ASSERT_NOT_NULL(self);
    for (int i = 0; i < 3; i++) {
        sched_trace_ai_record_decision(self, "heuristic", (uint32_t)i);
    }
    sched_trace_ai_stop();

    TEST_ASSERT_TRUE(sched_trace_ai_total_events() >= 3);
    TEST_ASSERT_TRUE(sched_trace_ai_records_used() >= 3);

    size_t needed = sched_trace_ai_dump_size();
    TEST_ASSERT_TRUE(needed >= sizeof(struct sched_trace_ai_file_header)
                              + 3u * SCHED_TRACE_AI_RECORD_SIZE);

    static uint8_t dump_buf[16 * 1024];
    TEST_ASSERT_TRUE(needed <= sizeof(dump_buf));
    size_t written = sched_trace_ai_dump_to_buf(dump_buf, sizeof(dump_buf));
    TEST_ASSERT_EQUAL_INT((int)needed, (int)written);

    struct sched_trace_ai_file_header hdr;
    memcpy(&hdr, dump_buf, sizeof(hdr));
    TEST_ASSERT_EQUAL_UINT32(SCHED_TRACE_AI_MAGIC, hdr.magic);
    TEST_ASSERT_EQUAL_UINT32(SCHED_TRACE_AI_VERSION, hdr.version);
    TEST_ASSERT_EQUAL_UINT32(SCHED_TRACE_AI_RECORD_SIZE, hdr.record_size);
    TEST_ASSERT_TRUE(hdr.record_count >= 3u);
    TEST_ASSERT_EQUAL_UINT32(SCHED_TRACE_AI_STATE_DIM, hdr.state_dim);

    /* First DECISION record after the header — kind + policy_name. */
    struct sched_trace_ai_record r0;
    memcpy(&r0, dump_buf + sizeof(hdr), sizeof(r0));
    TEST_ASSERT_EQUAL_UINT8(SCHED_TRACE_AI_KIND_DECISION, r0.kind);
    TEST_ASSERT_EQUAL_STRING("heuristic", r0.u.decision.policy_name);
}

static void test_aitrace_dump_short_buffer_rejected(void)
{
    sched_trace_ai_init();
    sched_trace_ai_clear();
    sched_trace_ai_start();
    struct task *self = task_current();
    sched_trace_ai_record_decision(self, "heuristic", 0);
    sched_trace_ai_stop();

    uint8_t tiny[16];
    size_t n = sched_trace_ai_dump_to_buf(tiny, sizeof(tiny));
    TEST_ASSERT_EQUAL_INT(0, (int)n);
}
#endif /* CONFIG_AI_SCHEDULER */

/* ============================================================================
 * Test Suite Entry Point
 * ============================================================================ */

int test_suite_scheduler(void)
{
    UnityBegin("Scheduler Tests");

    /* Regression tests: DAIF context preservation (ARM64 only) */
#if defined(CONFIG_SWITCH_WINDOW_TEST)
    RUN_TEST(test_switch_window_held);                   /* #1234 R1 */
    RUN_TEST(test_switch_window_tick_forced);            /* #1234 no-deadlock bar */
#endif
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_daif_saved_in_context);
    RUN_TEST(test_new_task_daif_irq_masked);
    RUN_TEST(test_daif_not_zero_on_create);
    RUN_TEST(test_task_create_multiple_all_irq_masked);
    RUN_TEST(test_idle_task_daif);
#endif

    /* Unit tests: task_slot() accessor (#321) */
    RUN_TEST(test_task_slot_out_of_range_returns_null);
    RUN_TEST(test_task_slot_in_range_returns_slot);
    RUN_TEST(test_task_slot_finds_created_task);
    RUN_TEST(test_task_slot_skips_freed_by_id);

    /* Unit tests: is_idle_task() predicate (#200/#622) */
    RUN_TEST(test_is_idle_task_null_returns_false);
    RUN_TEST(test_is_idle_task_regular_task_returns_false);
    RUN_TEST(test_is_idle_task_cpu0_idle_returns_true);

    /* Unit tests: stack canary diagnostic (#601) */
    RUN_TEST(test_canary_intact_on_task_create);
    RUN_TEST(test_canary_detects_overwrite);
    RUN_TEST(test_canary_detects_single_byte_overwrite);
    RUN_TEST(test_canary_check_all_returns_count);
    RUN_TEST(test_canary_check_null_and_dead_safe);

    /* Unit tests: task_sleep_ms() scheduler-blocking sleep (#319) */
    RUN_TEST(test_task_sleep_ms_zero_returns_immediately);
    RUN_TEST(test_task_sleep_ms_sleeps_at_least_ms);
    RUN_TEST(test_task_sleep_ms_clears_wake_state);
    RUN_TEST(test_task_sleep_ms_multiple_sleepers_wake_in_order);
    RUN_TEST(test_task_sleep_wake_early_wake);
    RUN_TEST(test_task_sleep_wake_before_sleep_sets_pending);

    /* Unit tests: Deadline boost logic */
    RUN_TEST(test_no_deadline_no_boost);
    RUN_TEST(test_deadline_field_set);
    RUN_TEST(test_distant_deadline_no_boost);
    RUN_TEST(test_deadline_100ms_boost_plus_one);
    RUN_TEST(test_deadline_50ms_boost_to_high);
    RUN_TEST(test_deadline_10ms_boost_to_critical);
    RUN_TEST(test_missed_deadline_boost_to_critical);

    /* Unit tests: Priority setting */
    RUN_TEST(test_set_priority_updates_field);
    RUN_TEST(test_priority_clamped_to_max);

    /* Unit tests: FFI task API */
    RUN_TEST(test_ffi_task_create_returns_id);
    RUN_TEST(test_ffi_set_priority);
    RUN_TEST(test_ffi_set_deadline);
    RUN_TEST(test_ffi_invalid_task_id);

    /* Unit tests: Core isolation */
    RUN_TEST(test_isolate_core_marks_isolated);
    RUN_TEST(test_cannot_isolate_cpu0);
    RUN_TEST(test_isolate_invalid_cpu);
    RUN_TEST(test_affinity_any_avoids_isolated);
    RUN_TEST(test_pinned_task_runs_on_isolated);
    RUN_TEST(test_set_affinity_updates_field);
    RUN_TEST(test_set_affinity_invalid_cpu);
    RUN_TEST(test_migrate_stolen_task_no_double_queue);
    migrate_spin_cleanup();
    RUN_TEST(test_migrate_ready_task_updates_assigned_cpu);
    RUN_TEST(test_preempt_flag_follows_migrated_task);   /* #1229 */
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_pdmf_unpinned_natural);                /* #1284 forcing */
    RUN_TEST(test_pdmf_unpinned_read_gap);
    RUN_TEST(test_pdmf_masked_read_gap);
    RUN_TEST(test_pdmf_resume);
    RUN_TEST(test_pdmf_clear);
    RUN_TEST(test_pdmf_window_steal);
    RUN_TEST(test_pdmf_tramp);
    RUN_TEST(test_pdmf_first_run);
    RUN_TEST(test_pdmf_early_ret);
    RUN_TEST(test_pdmf_all);
    RUN_TEST(test_pdmf_steal);
    RUN_TEST(test_pdmf_steal_window);
    RUN_TEST(test_pdmf_steal_unpinned);
#endif
    RUN_TEST(test_migrate_ready_during_switch_out);      /* #1234 R3 */
    RUN_TEST(test_wake_during_switch_out);               /* #1234 R3 */
    RUN_TEST(test_task_current_after_tick_and_migration); /* #1262, #1505 */
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_task_exit_leaves_sleep_queue);         /* #1512 */
    RUN_TEST(test_destroyed_sleeper_leaves_sleep_queue); /* #1512 */
    RUN_TEST(test_sleep_wake_skips_terminated_sleeper); /* #1512 */
    RUN_TEST(test_destroyed_linked_task_leaves_sleep_queue); /* #1512 with #1147 */
    RUN_TEST(test_sleep_wake_skips_terminated_linked_task); /* #1512 with #1147 */
#endif
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_wake_during_switch_out_tc_forced);     /* #1262 forced */
    RUN_TEST(test_wake_during_switch_out_tc_witness);    /* #1262 hooked, no delay */
    RUN_TEST(test_sleep_queue_slot_reuse_after_misread); /* #1262, #1512 forced */
    RUN_TEST(test_wake_in_flight_skips_exited_task);   /* #1512 forced */
#endif
    migrate_spin_cleanup();
    RUN_TEST(test_multiple_cores_isolated);
    RUN_TEST(test_isolation_test_left_state_clean);      /* #1272 */

    /* Integration tests: Priority ordering */
    RUN_TEST(test_high_priority_runs_first);
    RUN_TEST(test_priority_ordering_multiple_levels);
    RUN_TEST(test_deadline_boost_affects_order);

    /* Stress tests */
    RUN_TEST(test_no_starvation);
    RUN_TEST(test_stress_mixed_priorities);

    /* Regression: task_exit race (runs on all platforms) */
    RUN_TEST(test_rapid_task_exit_no_panic);

    /* Regression: slot reuse during switch-out (#1213) */
    RUN_TEST(test_task_destroy_gen_skips_reused_slot);
    RUN_TEST(test_task_slot_reuse_under_switch);

    /* Latency and benchmark tests */
    RUN_TEST(test_isolated_core_latency);
    RUN_TEST(test_benchmark_context_switch);
    RUN_TEST(test_benchmark_queue_operations);

    /* Timer basic tests (TEST-L6) */
    RUN_TEST(test_timer_counter_readable);
    RUN_TEST(test_timer_counter_advances);
    RUN_TEST(test_timer_frequency_reasonable);
    RUN_TEST(test_timer_irq_is_physical);
    RUN_TEST(test_slm_time_ticks_to_ns_no_overflow);

#if !defined(PLATFORM_X86_64)
    /* GIC handler registration table (#204 follow-up) */
    RUN_TEST(test_gic_register_lookup_roundtrip);
    RUN_TEST(test_gic_lookup_miss_returns_null);
    RUN_TEST(test_gic_register_null_rejected);
    RUN_TEST(test_gic_unregister_frees_slot);
    RUN_TEST(test_gic_unregister_miss);
#endif

    /* Spinlock hardware mode tests (post-MMU) */
    RUN_TEST(test_spinlock_hw_enabled_after_boot);
    RUN_TEST(test_spinlock_hw_acquire_release);
    RUN_TEST(test_spinlock_hw_trylock_contention);
    RUN_TEST(test_spinlock_hw_irqsafe);

    /* SMP: MPIDR encoding and secondary MMU */
    RUN_TEST(test_cpu_logical_map_encoding);
    RUN_TEST(test_cpu_current_el_recorded);
    RUN_TEST(test_secondary_mmu_ttbr_set);

    /* SMP: multi-core online verification */
    RUN_TEST(test_all_cpus_online);
    RUN_TEST(test_cpu_data_online_flags);
    RUN_TEST(test_boot_cpu_is_cpu0);

    /* SMP: cache coherency regression tests */
    RUN_TEST(test_cpus_online_matches_flags);
    RUN_TEST(test_cpu_data_fields_consistent);

    /* SPSC ring buffer (UART IRQ RX algorithm) */
    RUN_TEST(test_ringbuf_empty);
    RUN_TEST(test_ringbuf_fifo_order);
    RUN_TEST(test_ringbuf_full);
    RUN_TEST(test_ringbuf_wrap);
    RUN_TEST(test_ringbuf_interleaved);

    /* Sleep: timer-driven sleep */
    RUN_TEST(test_sleep_zero_returns_immediately);
    RUN_TEST(test_sleep_ms_duration);
    RUN_TEST(test_sleep_ms_short);
    RUN_TEST(test_sleep_us_wakes_on_tick);
    RUN_TEST(test_sleep_sequential);
    RUN_TEST(test_sleep_task_state_restored);

    /* Cross-CPU dispatch infrastructure */
    RUN_TEST(test_cpu_id_returns_correct_value);
    RUN_TEST(test_round_robin_distributes_tasks);
    RUN_TEST(test_round_robin_left_state_clean);         /* #1272 */
    RUN_TEST(test_scheduler_start_accepts_cpu_param);
    RUN_TEST(test_deadline_boost_raises_priority);
    RUN_TEST(test_inherited_priority_is_floor_on_recompute);
    RUN_TEST(test_reposition_only_moves_queued_task);
    RUN_TEST(test_reposition_keeps_place_when_order_holds);
    RUN_TEST(test_reposition_moves_task_queued_on_other_cpu);
    RUN_TEST(test_isolation_excludes_from_dispatch);
#if defined(CONFIG_RACE_INJECT)
    RUN_TEST(test_release_of_picked_task);               /* #1396 forced */
#endif

    /* Pluggable scheduler policy interface */
    RUN_TEST(test_policy_default_is_heuristic);
    RUN_TEST(test_policy_find_heuristic);
    RUN_TEST(test_policy_find_unknown_returns_null);
    RUN_TEST(test_policy_count_at_least_one);
    RUN_TEST(test_policy_get_bounds);
    RUN_TEST(test_policy_set_null_rejected);
    RUN_TEST(test_policy_register_rejects_invalid);
    RUN_TEST(test_policy_register_and_find);
    RUN_TEST(test_policy_switch_calls_init_shutdown);
    RUN_TEST(test_policy_custom_assign_cpu_called);
    RUN_TEST(test_policy_bypassed_for_explicit_affinity);
    RUN_TEST(test_proactive_load_balance_redirect);
    RUN_TEST(test_proactive_load_balance_respects_isolation);
    RUN_TEST(test_proactive_load_balance_inert_when_light);
#ifdef CONFIG_AI_SCHEDULER
    RUN_TEST(test_proactive_load_balance_runtime_config_disable);
    RUN_TEST(test_proactive_load_balance_runtime_config_aggressive);
    RUN_TEST(test_sched_runtime_config_activation_sets_active_blob);
    RUN_TEST(test_sched_runtime_config_rejects_nonzero_reserved_fields);
    RUN_TEST(test_sched_runtime_config_rejects_invalid_versions_and_values);
    RUN_TEST(test_sched_runtime_rollback_rejects_busy_active_slot);
    RUN_TEST(test_sched_runtime_thresholds_activation_sets_active_blob);
    RUN_TEST(test_sched_runtime_thresholds_reject_invalid_versions_and_ranges);
    RUN_TEST(test_sched_runtime_thresholds_override_deadline_boost);
    RUN_TEST(test_sched_runtime_rebalance_activation_sets_active_blob);
    RUN_TEST(test_sched_runtime_rebalance_rejects_invalid_versions_and_values);
    RUN_TEST(test_sched_runtime_rebalance_controls_tick_migration);
#endif
    RUN_TEST(test_policy_init_failure_keeps_old);
    RUN_TEST(test_policy_tick_callback_invoked);
    RUN_TEST(test_policy_heuristic_distributes_tasks);

    /* Regression tests: Pi 5 fixes (April 2026) */
    RUN_TEST(test_policy_switch_no_hang);
    RUN_TEST(test_hw_timer_counter_advances);
    RUN_TEST(test_uart_output_after_init);
    RUN_TEST(test_task_pinned_to_cpu0);
#if !defined(PLATFORM_X86_64)
    RUN_TEST(test_task_entry_unmasks_irq);   /* #1047 */
#endif
    RUN_TEST(test_input_wait_not_counted_as_running);   /* #1047 */
    RUN_TEST(test_input_wait_begin_end_nest);           /* #1047 */

    /* AI scheduler types (unconditional — header-only) */
    RUN_TEST(test_ai_decode_action_zero);
    RUN_TEST(test_ai_decode_action_components);
    RUN_TEST(test_ai_decode_action_max);
    RUN_TEST(test_ai_decode_action_all_valid);
    RUN_TEST(test_ai_state_dim_constants);
    RUN_TEST(test_ai_mlp_layer_dims);

    /* Run-queue init (#1045) and `sched stats gpu-reset` (any build). */
    RUN_TEST(test_sched_runqueue_clear_zeroes_all_fields);
    RUN_TEST(test_ai_utilization_at_most_total_all_cpus);
    RUN_TEST(test_sched_cmd_stats_gpu_reset);

#ifdef CONFIG_AI_SCHEDULER
    /* AI scheduler library tests (only with -DENABLE_AI_SCHEDULER=ON) */
    RUN_TEST(test_ai_extract_state_writes_all);
    RUN_TEST(test_ai_priority_step_levels);
    RUN_TEST(test_ai_priority_action_survives_enqueue);
    RUN_TEST(test_ai_priority_deadline_boost_never_lowers);
    RUN_TEST(test_ai_priority_action_skipped_while_inheriting);
    RUN_TEST(test_ai_policies_registered);
    RUN_TEST(test_ai_policy_switch_to_mlp_and_back);
    RUN_TEST(test_fp_save_restore_callable);

#if defined(ENABLE_BOOT_TESTS)
    /* AI inference engine math tests (M3) — need FP-enabled test helpers */
    RUN_TEST(test_ai_matvec_basic);
    RUN_TEST(test_ai_matvec_identity);
    RUN_TEST(test_ai_matvec_zero_weights);
    RUN_TEST(test_ai_relu_mixed);
    RUN_TEST(test_ai_relu_all_positive);
    RUN_TEST(test_ai_relu_all_negative);
    RUN_TEST(test_ai_argmax_basic);
    RUN_TEST(test_ai_argmax_last);
    RUN_TEST(test_ai_argmax_first);
    RUN_TEST(test_ai_argmax_tie);
    RUN_TEST(test_ai_argmax_negative);
    RUN_TEST(test_ai_mlp_forward_pass);
    RUN_TEST(test_ai_ppo_forward_pass);
    RUN_TEST(test_ai_validate_action_bounds);

    /* Edge cases and NULL handling */
    RUN_TEST(test_ai_argmax_empty);
    RUN_TEST(test_ai_argmax_single);
    RUN_TEST(test_ai_relu_single_neg);
    RUN_TEST(test_ai_relu_empty);
    RUN_TEST(test_ai_matvec_single_row);
    RUN_TEST(test_ai_matvec_8x8);
    RUN_TEST(test_ai_mlp_null_state);
    RUN_TEST(test_ai_ppo_null_state);
    RUN_TEST(test_ai_mlp_action_bounds_check);
    RUN_TEST(test_ai_decode_roundtrip);

    /* State extraction tests (M4) */
    RUN_TEST(test_ai_state_core_type);
    RUN_TEST(test_ai_state_task_zero_fill);
    RUN_TEST(test_ai_state_global_offset);
    RUN_TEST(test_ai_state_utilization_range);
    RUN_TEST(test_ai_state_core_zero_fill);
    RUN_TEST(test_ai_state_isolated_core);
    RUN_TEST(test_ai_state_task_features);

    /* M6+M7: FP context and AI policy integration */
    RUN_TEST(test_ai_fp_state_size);
    RUN_TEST(test_ai_fp_repeated_save_restore);
    RUN_TEST(test_ai_policy_mlp_end_to_end);
    RUN_TEST(test_ai_policy_dispatches_any_affinity);

    /* M8: Performance tests (report-only on QEMU) */
    RUN_TEST(test_ai_inference_latency);
    RUN_TEST(test_ai_state_extraction_latency);
    RUN_TEST(test_ai_fp_save_restore_latency);

    /* M8: Integration/stress tests */
    RUN_TEST(test_ai_scheduler_stress);
    RUN_TEST(test_ai_mixed_policy_switch);

    /* M8: Fallback and isolation tests */
    RUN_TEST(test_ai_policy_fallback);
    RUN_TEST(test_ai_policy_respects_isolation);
#endif /* ENABLE_BOOT_TESTS */

    /* M5 counter tests (integer-only, no ENABLE_BOOT_TESTS needed) */
    RUN_TEST(test_ai_arrival_time_set);
    RUN_TEST(test_ai_utilization_counters_exist);

    /* Shell command tests */
    RUN_TEST(test_sched_cmd_no_args);
    RUN_TEST(test_sched_cmd_policy_list);
    RUN_TEST(test_sched_cmd_stats);
    RUN_TEST(test_sched_cmd_invalid);

    /* #882 — real-workload comparison harness (kernel/sched/ai/workloads.c). */
    RUN_TEST(test_bench_workload_find_known_names);
    RUN_TEST(test_bench_workload_get_enumerates_all);
    RUN_TEST(test_bench_workload_run_rejects_bad_args);
#if defined(ENABLE_BOOT_TESTS)
    RUN_TEST(test_bench_workload_run_heuristic_mixed);
#endif

    /* #880 — AI-decision trace ring (kernel/sched/ai/sched_trace_ai.c). */
    RUN_TEST(test_aitrace_format_constants);
    RUN_TEST(test_aitrace_start_stop_idempotent);
    RUN_TEST(test_aitrace_disabled_record_is_noop);
    RUN_TEST(test_aitrace_dump_roundtrip);
    RUN_TEST(test_aitrace_dump_short_buffer_rejected);
#endif

    return UnityEnd();
}
