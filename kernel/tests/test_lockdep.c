/*
 * test_lockdep.c - seeded violations for lockdep-lite (LOCKDEP=ON only)
 *
 * One test per check in kernel/include/lockdep.h. Each test builds the
 * violation on its own classes, which carry LOCKDEP_F_SEEDED, so their
 * reports count as seeded and never as unlisted. Each test first calls
 * lockdep_test_forget() on its classes, so the test can run again
 * (TEST_REPEAT, ktest) and leaves the rest of the graph untouched. Every
 * test asserts that exactly one report of its check was made, that the
 * report named the seeded classes, and that no unlisted report appeared
 * meanwhile. The LOCKDEP: lines themselves go to the console.
 *
 * test_suite_lockdep_final runs after every other suite and fails if any
 * report outside the seeded tests was made during the run.
 *
 * Built only into LOCKDEP=ON kernels (CMakeLists.txt).
 */

#include "unity.h"
#include "test_harness.h"
#include "test_wait.h"
#include "../include/lockdep.h"
#include "../include/spinlock.h"
#include "../include/arch.h"
#include "../include/sched.h"
#include "../include/smp.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include <stdbool.h>
#include <stddef.h>

static int ld_streq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Spin (no yield: a yield under a held lock is itself a report) until
 * *flag is set or about 2 s pass. */
static bool ld_spin_until(volatile uint32_t *flag)
{
    uint64_t freq = timer_get_frequency();
    uint64_t end = timer_get_count() + 2 * freq;
    while (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == 0) {
        if (timer_get_count() > end) {
            return false;
        }
#if defined(PLATFORM_X86_64)
        __asm__ volatile("pause" ::: "memory");
#else
        __asm__ volatile("yield" ::: "memory");
#endif
    }
    return true;
}

#define SEEDED(n) { .name = (n), .flags = LOCKDEP_F_SEEDED }

/* ------------------------------------------------------------------ */
/* 1. order inversion (ABBA)                                           */
/* ------------------------------------------------------------------ */

static struct lockdep_key k_abba_a = SEEDED("ld_test_abba_A");
static struct lockdep_key k_abba_b = SEEDED("ld_test_abba_B");

static void test_lockdep_abba_inversion_reported_once(void)
{
    static spinlock_t a, b;
    struct lockdep_key *const keys[] = { &k_abba_a, &k_abba_b };
    lockdep_test_forget(keys, 2);
    spin_init(&a);
    spin_init(&b);
    lockdep_set_key(&a, &k_abba_a);
    lockdep_set_key(&b, &k_abba_b);

    uint32_t before = lockdep_report_count_of(LOCKDEP_ORDER);
    uint32_t unlisted = lockdep_unlisted_count();

    spin_lock(&a);
    spin_lock(&b);
    spin_unlock(&b);
    spin_unlock(&a);
    TEST_ASSERT_EQUAL_UINT32(before, lockdep_report_count_of(LOCKDEP_ORDER));

    for (int i = 0; i < 2; i++) {          /* the second pass is deduplicated */
        spin_lock(&b);
        spin_lock(&a);
        spin_unlock(&a);
        spin_unlock(&b);
    }

    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_ORDER));
    TEST_ASSERT_TRUE(ld_streq("ld_test_abba_B", lockdep_last_class(LOCKDEP_ORDER, 0)));
    TEST_ASSERT_TRUE(ld_streq("ld_test_abba_A", lockdep_last_class(LOCKDEP_ORDER, 1)));
    TEST_ASSERT_EQUAL_UINT32(unlisted, lockdep_unlisted_count());
}

/* A longer cycle: A -> B, B -> C, then C -> A. */
static struct lockdep_key k_cyc_a = SEEDED("ld_test_cycle_A");
static struct lockdep_key k_cyc_b = SEEDED("ld_test_cycle_B");
static struct lockdep_key k_cyc_c = SEEDED("ld_test_cycle_C");

static void test_lockdep_three_class_cycle_reported(void)
{
    static spinlock_t a, b, c;
    struct lockdep_key *const keys[] = { &k_cyc_a, &k_cyc_b, &k_cyc_c };
    lockdep_test_forget(keys, 3);
    spin_init(&a);
    spin_init(&b);
    spin_init(&c);
    lockdep_set_key(&a, &k_cyc_a);
    lockdep_set_key(&b, &k_cyc_b);
    lockdep_set_key(&c, &k_cyc_c);

    uint32_t before = lockdep_report_count_of(LOCKDEP_ORDER);
    spin_lock(&a); spin_lock(&b); spin_unlock(&b); spin_unlock(&a);
    spin_lock(&b); spin_lock(&c); spin_unlock(&c); spin_unlock(&b);
    TEST_ASSERT_EQUAL_UINT32(before, lockdep_report_count_of(LOCKDEP_ORDER));
    spin_lock(&c); spin_lock(&a); spin_unlock(&a); spin_unlock(&c);
    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_ORDER));
    TEST_ASSERT_TRUE(ld_streq("ld_test_cycle_C", lockdep_last_class(LOCKDEP_ORDER, 0)));
    TEST_ASSERT_TRUE(ld_streq("ld_test_cycle_A", lockdep_last_class(LOCKDEP_ORDER, 1)));
}

/* ------------------------------------------------------------------ */
/* 2. IRQ-unsafe: taken from a real IRQ and with IRQs enabled          */
/* ------------------------------------------------------------------ */

static struct lockdep_key k_irq = SEEDED("ld_test_irq_unsafe");
static spinlock_t irq_lock;
static volatile uint32_t irq_ran;
static volatile uint32_t irq_depth_seen;

static void ld_irq_hook(void)
{
    /* Runs inside lockdep_irq_enter(), from the real IRQ vector. */
    spin_lock(&irq_lock);
    irq_depth_seen = arch_irqs_enabled() ? 0u : 1u;
    spin_unlock(&irq_lock);
    __atomic_store_n(&irq_ran, 1u, __ATOMIC_RELEASE);
}

static void test_lockdep_irq_unsafe_class_reported(void)
{
    struct lockdep_key *const keys[] = { &k_irq };
    lockdep_test_forget(keys, 1);
    spin_init(&irq_lock);
    lockdep_set_key(&irq_lock, &k_irq);
    irq_ran = 0;

    uint32_t before = lockdep_report_count_of(LOCKDEP_IRQ_UNSAFE);
    uint32_t unlisted = lockdep_unlisted_count();

    /* Wait for the next IRQ on this CPU with IRQs open and no migration
     * window: the hook is armed for the CPU that arms it. */
    irq_flags_t f = irq_save();
    lockdep_test_irq_once(ld_irq_hook);
    arch_irq_enable();
    bool ran = ld_spin_until(&irq_ran);
    irq_restore(f);
    TEST_ASSERT_TRUE_MESSAGE(ran, "no IRQ ran the hook within 2 s");
    TEST_ASSERT_EQUAL_UINT32(1, irq_depth_seen);   /* IRQs masked in the hook */
    TEST_ASSERT_EQUAL_UINT32(before, lockdep_report_count_of(LOCKDEP_IRQ_UNSAFE));

    f = irq_save();
    arch_irq_enable();
    spin_lock(&irq_lock);                           /* IRQs enabled: unsafe */
    spin_unlock(&irq_lock);
    irq_restore(f);

    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_IRQ_UNSAFE));
    TEST_ASSERT_TRUE(ld_streq("ld_test_irq_unsafe",
                              lockdep_last_class(LOCKDEP_IRQ_UNSAFE, 0)));
    TEST_ASSERT_EQUAL_UINT32(unlisted, lockdep_unlisted_count());

    /* The same class taken with irqsave only does not report again. */
    irq_flags_t g = spin_lock_irqsave(&irq_lock);
    spin_unlock_irqrestore(&irq_lock, g);
    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_IRQ_UNSAFE));
}

/* ------------------------------------------------------------------ */
/* 3. sleep (yield) under a spinlock; scheduler classes exempt         */
/* ------------------------------------------------------------------ */

static struct lockdep_key k_sleep = SEEDED("ld_test_sleep");
static struct lockdep_key k_sched = { .name = "ld_test_sched_exempt",
                                      .flags = LOCKDEP_F_SEEDED | LOCKDEP_F_SCHED };

static void test_lockdep_yield_under_lock_reported(void)
{
    static spinlock_t s;
    struct lockdep_key *const keys[] = { &k_sleep };
    lockdep_test_forget(keys, 1);
    spin_init(&s);
    lockdep_set_key(&s, &k_sleep);

    uint32_t before = lockdep_report_count_of(LOCKDEP_SLEEP);
    uint32_t unlisted = lockdep_unlisted_count();
    spin_lock(&s);
    yield();
    spin_unlock(&s);
    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_SLEEP));
    TEST_ASSERT_TRUE(ld_streq("ld_test_sleep", lockdep_last_class(LOCKDEP_SLEEP, 0)));
    TEST_ASSERT_EQUAL_UINT32(unlisted, lockdep_unlisted_count());
}

static void test_lockdep_sched_class_exempt_from_sleep_check(void)
{
    static spinlock_t s;
    struct lockdep_key *const keys[] = { &k_sched };
    lockdep_test_forget(keys, 1);
    spin_init(&s);
    lockdep_set_key(&s, &k_sched);

    uint32_t before = lockdep_report_count_of(LOCKDEP_SLEEP);
    spin_lock(&s);
    yield();
    spin_unlock(&s);
    TEST_ASSERT_EQUAL_UINT32(before, lockdep_report_count_of(LOCKDEP_SLEEP));
}

/* ------------------------------------------------------------------ */
/* 4. unlock on another CPU                                            */
/* ------------------------------------------------------------------ */

static struct lockdep_key k_xcpu = SEEDED("ld_test_cross_cpu");
static spinlock_t xcpu_lock;
static volatile uint32_t xcpu_locked, xcpu_unlocked, xcpu_lock_cpu, xcpu_unlock_cpu;

static void ld_xcpu_locker(void *arg)
{
    (void)arg;
    spin_lock(&xcpu_lock);
    xcpu_lock_cpu = cpu_id();
    __atomic_store_n(&xcpu_locked, 1u, __ATOMIC_RELEASE);
    (void)ld_spin_until(&xcpu_unlocked);
}

static void ld_xcpu_unlocker(void *arg)
{
    (void)arg;
    if (ld_spin_until(&xcpu_locked)) {
        xcpu_unlock_cpu = cpu_id();
        spin_unlock(&xcpu_lock);
    }
    __atomic_store_n(&xcpu_unlocked, 1u, __ATOMIC_RELEASE);
}

static void test_lockdep_cross_cpu_unlock_reported(void)
{
    if (cpus_online < 3) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
        return;
    }
    struct lockdep_key *const keys[] = { &k_xcpu };
    lockdep_test_forget(keys, 1);
    spin_init(&xcpu_lock);
    lockdep_set_key(&xcpu_lock, &k_xcpu);
    xcpu_locked = 0;
    xcpu_unlocked = 0;

    uint32_t before = lockdep_report_count_of(LOCKDEP_CROSS_CPU);
    uint32_t unlisted = lockdep_unlisted_count();
    struct task *l = task_create("ld_xlock", ld_xcpu_locker, NULL);
    struct task *u = task_create("ld_xunlock", ld_xcpu_unlocker, NULL);
    TEST_ASSERT_NOT_NULL(l);
    TEST_ASSERT_NOT_NULL(u);
    scheduler_add_task_to_cpu(l, 1);
    scheduler_add_task_to_cpu(u, 2);
    TEST_ASSERT_TRUE(test_wait_task_terminated("ld_xlock", l, TEST_WAIT_S(5)) >= 0);
    TEST_ASSERT_TRUE(test_wait_task_terminated("ld_xunlock", u, TEST_WAIT_S(5)) >= 0);

    TEST_ASSERT_EQUAL_UINT32(1, xcpu_lock_cpu);
    TEST_ASSERT_EQUAL_UINT32(2, xcpu_unlock_cpu);
    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_CROSS_CPU));
    TEST_ASSERT_TRUE(ld_streq("ld_test_cross_cpu",
                              lockdep_last_class(LOCKDEP_CROSS_CPU, 0)));
    /* The locker exited with a stale entry: no held-at-exit report. */
    TEST_ASSERT_EQUAL_UINT32(unlisted, lockdep_unlisted_count());
}

/* ------------------------------------------------------------------ */
/* 5. held at task exit                                                */
/* ------------------------------------------------------------------ */

static struct lockdep_key k_exit = SEEDED("ld_test_held_at_exit");
static spinlock_t exit_lock;

static void ld_exit_task(void *arg)
{
    (void)arg;
    spin_lock(&exit_lock);
    /* returns holding it: task_entry_trampoline calls task_exit() */
}

static void test_lockdep_held_at_exit_reported(void)
{
    struct lockdep_key *const keys[] = { &k_exit };
    lockdep_test_forget(keys, 1);
    spin_init(&exit_lock);
    lockdep_set_key(&exit_lock, &k_exit);

    uint32_t before = lockdep_report_count_of(LOCKDEP_HELD_AT_EXIT);
    uint32_t unlisted = lockdep_unlisted_count();
    struct task *t = task_create("ld_exit", ld_exit_task, NULL);
    TEST_ASSERT_NOT_NULL(t);
    scheduler_add_task_to_cpu(t, cpus_online > 1 ? 1 : 0);
    TEST_ASSERT_TRUE(test_wait_task_terminated("ld_exit", t, TEST_WAIT_S(5)) >= 0);

    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_HELD_AT_EXIT));
    TEST_ASSERT_TRUE(ld_streq("ld_test_held_at_exit",
                              lockdep_last_class(LOCKDEP_HELD_AT_EXIT, 0)));
    TEST_ASSERT_EQUAL_UINT32(1, exit_lock.lock);
    spin_unlock(&exit_lock);        /* orphaned: untracked, no report */
    TEST_ASSERT_EQUAL_UINT32(unlisted, lockdep_unlisted_count());
}

/* ------------------------------------------------------------------ */
/* 6. recursion; spin_lock_nested() marks a deliberate nesting          */
/* ------------------------------------------------------------------ */

static struct lockdep_key k_rec = SEEDED("ld_test_recursion");

static void test_lockdep_recursion_reported_nested_allowed(void)
{
    static SPINLOCK_ARRAY(r, 2);
    struct lockdep_key *const keys[] = { &k_rec };
    lockdep_test_forget(keys, 1);
    spin_init(SPINLOCK_AT(r, 0));
    spin_init(SPINLOCK_AT(r, 1));
    lockdep_set_key(SPINLOCK_AT(r, 0), &k_rec);
    lockdep_set_key(SPINLOCK_AT(r, 1), &k_rec);

    uint32_t before = lockdep_report_count_of(LOCKDEP_RECURSION);
    uint32_t unlisted = lockdep_unlisted_count();

    /* Deliberate nesting of two instances, subclass 1 for the inner one:
     * allowed, no report. */
    spin_lock(SPINLOCK_AT(r, 0));
    spin_lock_nested(SPINLOCK_AT(r, 1), 1);
    spin_unlock(SPINLOCK_AT(r, 1));
    spin_unlock(SPINLOCK_AT(r, 0));
    TEST_ASSERT_EQUAL_UINT32(before, lockdep_report_count_of(LOCKDEP_RECURSION));

    /* The same class again without a subclass: recursion. */
    spin_lock(SPINLOCK_AT(r, 0));
    spin_lock(SPINLOCK_AT(r, 1));
    spin_unlock(SPINLOCK_AT(r, 1));
    spin_unlock(SPINLOCK_AT(r, 0));
    TEST_ASSERT_EQUAL_UINT32(before + 1, lockdep_report_count_of(LOCKDEP_RECURSION));
    TEST_ASSERT_TRUE(ld_streq("ld_test_recursion",
                              lockdep_last_class(LOCKDEP_RECURSION, 0)));
    TEST_ASSERT_EQUAL_UINT32(unlisted, lockdep_unlisted_count());
}

/* The tracker is still usable after the seeded reports: a clean nested
 * sequence on fresh classes makes no report at all. */
static struct lockdep_key k_ok_a = SEEDED("ld_test_clean_A");
static struct lockdep_key k_ok_b = SEEDED("ld_test_clean_B");

static void test_lockdep_clean_sequence_no_report(void)
{
    static spinlock_t a, b;
    struct lockdep_key *const keys[] = { &k_ok_a, &k_ok_b };
    lockdep_test_forget(keys, 2);
    spin_init(&a);
    spin_init(&b);
    lockdep_set_key(&a, &k_ok_a);
    lockdep_set_key(&b, &k_ok_b);
    uint32_t before = lockdep_report_count();
    for (int i = 0; i < 3; i++) {
        irq_flags_t f = spin_lock_irqsave(&a);
        spin_lock(&b);
        TEST_ASSERT_TRUE(spin_trylock(&b) == 0);
        spin_unlock(&b);
        spin_unlock_irqrestore(&a, f);
    }
    TEST_ASSERT_EQUAL_UINT32(before, lockdep_report_count());
}

static void test_lockdep_is_active(void)
{
    TEST_ASSERT_TRUE(lockdep_active());
}

int test_suite_lockdep(void)
{
    UnityBegin("test_lockdep.c");
    uart_puts("  [lockdep] seeded violations, one per check (LOCKDEP=ON)\n");
    RUN_TEST(test_lockdep_is_active);
    RUN_TEST(test_lockdep_abba_inversion_reported_once);
    RUN_TEST(test_lockdep_three_class_cycle_reported);
    RUN_TEST(test_lockdep_irq_unsafe_class_reported);
    RUN_TEST(test_lockdep_yield_under_lock_reported);
    RUN_TEST(test_lockdep_sched_class_exempt_from_sleep_check);
    RUN_TEST(test_lockdep_cross_cpu_unlock_reported);
    RUN_TEST(test_lockdep_held_at_exit_reported);
    RUN_TEST(test_lockdep_recursion_reported_nested_allowed);
    RUN_TEST(test_lockdep_clean_sequence_no_report);
    return UnityEnd();
}

/* After every other suite: no report outside the seeded tests. */
static void test_lockdep_no_unlisted_reports(void)
{
    uart_printf("[LOCKDEP] summary: reports=%u unlisted=%u order=%u irq-unsafe=%u "
                "sleep=%u cross-cpu=%u held-at-exit=%u recursion=%u internal=%u\n",
                lockdep_report_count(), lockdep_unlisted_count(),
                lockdep_report_count_of(LOCKDEP_ORDER),
                lockdep_report_count_of(LOCKDEP_IRQ_UNSAFE),
                lockdep_report_count_of(LOCKDEP_SLEEP),
                lockdep_report_count_of(LOCKDEP_CROSS_CPU),
                lockdep_report_count_of(LOCKDEP_HELD_AT_EXIT),
                lockdep_report_count_of(LOCKDEP_RECURSION),
                lockdep_report_count_of(LOCKDEP_INTERNAL));
    TEST_ASSERT_EQUAL_UINT32(0, lockdep_unlisted_count());
}

int test_suite_lockdep_final(void)
{
    UnityBegin("test_lockdep.c (final)");
    RUN_TEST(test_lockdep_no_unlisted_reports);
    return UnityEnd();
}
