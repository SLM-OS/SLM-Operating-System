/*
 * test_percpu_layout.c - Every hot per-CPU element owns its cache line (#1263)
 *
 * rq_lock[] and steal_deque_lock[] used to be aligned as arrays only, so
 * every lock word shared one cache line (one exclusives reservation
 * granule) and a CPU could fail to take its own free lock for milliseconds
 * while another CPU stored to a neighbouring lock. The same packing put
 * preempt_disabled[], the sched_diag counters, current_task[] and the other
 * per-CPU scheduler words of all CPUs into shared lines.
 *
 * These tests take the address of element 0 and element 1 of each such
 * array in the running kernel and fail if the elements are closer than a
 * cache line, are not line-aligned, or do not fill whole lines. A change
 * that puts SPINLOCK_ARRAY or a per-CPU cell back to a packed element
 * fails here (and at the static asserts next to the types).
 *
 * Limit: only listed arrays are checked. A NEW per-CPU array declared
 * packed is not caught by anything here; whoever adds one adds it to a
 * layout table (PERCPU_LAYOUT_ENT) or to test_global_arrays_one_line_per_cpu.
 *
 * resched_trampoline (vectors.S) indexes preempt_disabled[], orig_elr[]
 * and orig_spsr[] by `cpu << CACHE_LINE_SHIFT` and stores at offset 0; the
 * asserts below pin the C layout to that.
 */

#include "unity.h"
#include "test_harness.h"
#include "../include/cacheline.h"
#include "../include/cpu_par.h"
#include "../include/percpu_layout.h"
#include "../include/sched.h"
#include "../include/sched_diag.h"
#include "../include/spinlock.h"
#include "../include/steal_deque.h"
#include "../include/task.h"
#include "../include/config.h"
#include "../include/uart.h"
#include "../include/smp.h"
#if defined(SECONDARY_PREEMPT) && !defined(PLATFORM_X86_64)
#include "../include/preempt.h"
#endif
#if defined(PLATFORM_X86_64)
#include "../arch/x86_64/x86_smp.h"
#endif
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* What the assembly assumes. */
_Static_assert(sizeof(percpu_int_t) == (1U << CACHE_LINE_SHIFT) &&
               offsetof(percpu_int_t, v) == 0,
               "vectors.S: preempt_disabled[cpu].v is at cpu << CACHE_LINE_SHIFT");
_Static_assert(sizeof(percpu_u64_t) == (1U << CACHE_LINE_SHIFT) &&
               offsetof(percpu_u64_t, v) == 0,
               "vectors.S: orig_elr/orig_spsr[cpu].v is at cpu << CACHE_LINE_SHIFT");
_Static_assert(sizeof(preempt_disabled[0]) == CACHE_LINE_SIZE,
               "preempt_disabled[] must have one cache line per CPU");

/* The lock array element. */
_Static_assert(sizeof(spinlock_padded_t) == CACHE_LINE_SIZE &&
               _Alignof(spinlock_padded_t) == CACHE_LINE_SIZE &&
               offsetof(spinlock_padded_t, lock) == 0,
               "SPINLOCK_ARRAY element must be one cache line");

/* Per-CPU structs: whole lines each. */
CACHE_LINE_ASSERT_PADDED(struct cpu_runqueue);
CACHE_LINE_ASSERT_PADDED(struct sched_diag_cpu);
CACHE_LINE_ASSERT_PADDED(steal_deque_t);

/* The one rule every entry is held to: elements 0 and 1 both start on a
 * line, are exactly one element apart, the element is whole lines, and
 * there is one element per possible CPU. */
static bool layout_ok(const struct percpu_layout_ent *e)
{
    uintptr_t a0 = (uintptr_t)e->e0;
    uintptr_t a1 = (uintptr_t)e->e1;

    return (a0 % CACHE_LINE_SIZE) == 0 &&
           (a1 % CACHE_LINE_SIZE) == 0 &&
           a1 - a0 >= CACHE_LINE_SIZE &&
           a1 - a0 == e->elem_size &&
           (e->elem_size % CACHE_LINE_SIZE) == 0 &&
           e->count == MAX_CPUS;
}

static void check_ent(const struct percpu_layout_ent *e)
{
    uart_printf("  [percpu] %-32s base %p stride %u size %u count %u\n",
                e->name, (const void *)e->e0,
                (unsigned)((uintptr_t)e->e1 - (uintptr_t)e->e0),
                (unsigned)e->elem_size, (unsigned)e->count);
    TEST_ASSERT_TRUE_MESSAGE(layout_ok(e), e->name);
}

/* The checker itself: it must reject the old layouts, or every test below
 * is vacuous. Each rejected case is one way the padding could regress. */
static void test_checker_rejects_a_packed_array(void)
{
    /* The old SPINLOCK_ARRAY: array aligned, 4-byte elements. */
    static volatile uint32_t packed[MAX_CPUS] __attribute__((aligned(64)));
    const struct percpu_layout_ent e_packed = PERCPU_LAYOUT_ENT(packed);
    TEST_ASSERT_FALSE(layout_ok(&e_packed));
    /* All eight words sit in the line of element 0. */
    TEST_ASSERT_TRUE((uintptr_t)&packed[0] / CACHE_LINE_SIZE ==
                     (uintptr_t)&packed[MAX_CPUS - 1] / CACHE_LINE_SIZE);

    /* Line-sized elements that do not start on a line. */
    static struct { uint32_t pad; struct { uint8_t b[64]; } e[MAX_CPUS]; }
        shifted __attribute__((aligned(64)));
    const struct percpu_layout_ent e_shifted = PERCPU_LAYOUT_ENT(shifted.e);
    TEST_ASSERT_FALSE(layout_ok(&e_shifted));

    /* Aligned, but elements of one and a half lines. */
    static struct { uint8_t b[96]; } odd[MAX_CPUS] __attribute__((aligned(64)));
    const struct percpu_layout_ent e_odd = PERCPU_LAYOUT_ENT(odd);
    TEST_ASSERT_FALSE(layout_ok(&e_odd));

    /* Padded elements, but fewer than one per possible CPU. */
    static percpu_u32_t few[MAX_CPUS - 1];
    const struct percpu_layout_ent e_few = PERCPU_LAYOUT_ENT(few);
    TEST_ASSERT_FALSE(layout_ok(&e_few));

    /* And it accepts a padded array. */
    static percpu_u32_t good[MAX_CPUS];
    const struct percpu_layout_ent e_good = PERCPU_LAYOUT_ENT(good);
    TEST_ASSERT_TRUE(layout_ok(&e_good));
}

static void test_sched_static_arrays_one_line_per_cpu(void)
{
#if defined(ENABLE_BOOT_TESTS)
    const struct percpu_layout_ent *tab = NULL;
    size_t n = sched_percpu_layout(&tab);

    TEST_ASSERT_NOT_NULL(tab);
    /* rq_lock, run queues, switch_in_waiting, last-tick stamps at least. */
    TEST_ASSERT_TRUE(n >= 4);
    for (size_t i = 0; i < n; i++) {
        check_ent(&tab[i]);
    }
    /* The worker slots of cpu_par.c (#1170). */
    n = cpu_par_percpu_layout(&tab);
    TEST_ASSERT_EQUAL_UINT64(1, n);
    check_ent(&tab[0]);
#else
    TEST_IGNORE_MESSAGE("test kernel only");
#endif
}

static void test_rq_lock_is_first_and_padded(void)
{
#if defined(ENABLE_BOOT_TESTS)
    /* The array #1263 is about, by name: one line per lock, and the lock
     * word alone at the start of its line. */
    const struct percpu_layout_ent *tab = NULL;
    size_t n = sched_percpu_layout(&tab);
    bool found_rq = false;
    bool found_steal = false;

    for (size_t i = 0; i < n; i++) {
        bool rq = strcmp(tab[i].name, "rq_lock") == 0;
        bool sd = strcmp(tab[i].name, "steal_deque_lock") == 0;
        if (rq || sd) {
            TEST_ASSERT_EQUAL_UINT64(CACHE_LINE_SIZE, tab[i].elem_size);
            TEST_ASSERT_EQUAL_UINT64(CACHE_LINE_SIZE,
                                     (uintptr_t)tab[i].e1 - (uintptr_t)tab[i].e0);
            found_rq = found_rq || rq;
            found_steal = found_steal || sd;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(found_rq, "rq_lock missing from the layout table");
#if CONFIG_WORK_STEALING
    TEST_ASSERT_TRUE_MESSAGE(found_steal, "steal_deque_lock missing from the layout table");
#else
    (void)found_steal;
#endif
#else
    TEST_IGNORE_MESSAGE("test kernel only");
#endif
}

static void test_global_arrays_one_line_per_cpu(void)
{
    const struct percpu_layout_ent ents[] = {
        PERCPU_LAYOUT_ENT(preempt_disabled),
        PERCPU_LAYOUT_ENT(sched_diag),
#if defined(PLATFORM_X86_64)
        PERCPU_LAYOUT_ENT(smp_resched_ipi_count),
        PERCPU_LAYOUT_ENT(smp_resched_ipi_dropped),
        PERCPU_LAYOUT_ENT(smp_resched_ipi_drop_count),
#endif
    };

    for (size_t i = 0; i < sizeof(ents) / sizeof(ents[0]); i++) {
        check_ent(&ents[i]);
    }
    /* The value the assembly stores is the first word of the line. */
    TEST_ASSERT_EQUAL_PTR(&preempt_disabled[1], &preempt_disabled[1].v);
}

static void test_current_task_slots_one_line_per_cpu(void)
{
#if defined(ENABLE_BOOT_TESTS)
    for (uint32_t cpu = 0; cpu + 1 < MAX_CPUS; cpu++) {
        uintptr_t a = (uintptr_t)task_current_slot_addr(cpu);
        uintptr_t b = (uintptr_t)task_current_slot_addr(cpu + 1);

        TEST_ASSERT_EQUAL_UINT64(0, a % CACHE_LINE_SIZE);
        TEST_ASSERT_EQUAL_UINT64(CACHE_LINE_SIZE, b - a);
    }
#else
    TEST_IGNORE_MESSAGE("test kernel only");
#endif
}

static void test_preempt_state_one_line_per_cpu(void)
{
#if defined(SECONDARY_PREEMPT) && !defined(PLATFORM_X86_64)
    /* Pointers set by preempt_init(); the trampoline indexes the last two
     * with CACHE_LINE_SHIFT. */
    TEST_ASSERT_NOT_NULL(reschedule_pending);
    TEST_ASSERT_NOT_NULL(orig_elr);
    TEST_ASSERT_NOT_NULL(orig_spsr);

    const struct percpu_layout_ent ents[] = {
        { "reschedule_pending", &reschedule_pending[0], &reschedule_pending[1],
          sizeof(reschedule_pending[0]), MAX_CPUS },
        { "orig_elr", &orig_elr[0], &orig_elr[1], sizeof(orig_elr[0]), MAX_CPUS },
        { "orig_spsr", &orig_spsr[0], &orig_spsr[1], sizeof(orig_spsr[0]), MAX_CPUS },
    };
    for (size_t i = 0; i < sizeof(ents) / sizeof(ents[0]); i++) {
        check_ent(&ents[i]);
        TEST_ASSERT_EQUAL_UINT64(1U << CACHE_LINE_SHIFT,
                                 (uintptr_t)ents[i].e1 - (uintptr_t)ents[i].e0);
    }
#else
    TEST_IGNORE_MESSAGE("SECONDARY_PREEMPT not built");
#endif
}

/* #1396 wake-SGI per-CPU state (smp.h): taken counts and the idle-loop
 * flag are written on the owning CPU's IRQ path, the sent rows and trace
 * rows by their sender, the in-tick mark by its owner's tick. */
static void test_smp_wake_sgi_arrays_one_line_per_cpu(void)
{
#if !defined(PLATFORM_X86_64)
    const struct percpu_layout_ent ents[] = {
        PERCPU_LAYOUT_ENT(smp_resched_sgi_count),
        PERCPU_LAYOUT_ENT(smp_wake_sgi_seen),
        PERCPU_LAYOUT_ENT(smp_wake_in_tick),
        PERCPU_LAYOUT_ENT(smp_resched_sgi_sent),
        PERCPU_LAYOUT_ENT(smp_wake_trace),
    };
    for (size_t i = 0; i < sizeof(ents) / sizeof(ents[0]); i++) {
        check_ent(&ents[i]);
    }
#else
    TEST_IGNORE_MESSAGE("ARM64 wake SGI only");
#endif
}

static void test_pmu_arrays_one_line_per_cpu(void)
{
#if defined(ENABLE_BOOT_TESTS) && !defined(PLATFORM_X86_64)
    const struct percpu_layout_ent *tab = NULL;
    size_t n = pmu_percpu_layout(&tab);

    TEST_ASSERT_NOT_NULL(tab);
    TEST_ASSERT_EQUAL_UINT64(2, n);
    for (size_t i = 0; i < n; i++) {
        check_ent(&tab[i]);
    }
#else
    TEST_IGNORE_MESSAGE("ARM64 test kernel only");
#endif
}

static void test_slot_trace_arrays_one_line_per_cpu(void)
{
#if defined(ENABLE_BOOT_TESTS) && defined(CONFIG_SLOT_TRACE)
    const struct percpu_layout_ent *tab = NULL;
    size_t n = slot_trace_percpu_layout(&tab);

    TEST_ASSERT_NOT_NULL(tab);
    TEST_ASSERT_TRUE(n == 3);
    for (size_t i = 0; i < n; i++) {
        check_ent(&tab[i]);
    }
#else
    TEST_IGNORE_MESSAGE("SLOT_TRACE test kernel only");
#endif
}

/* The locks still lock: element i's lock word is the one spin_trylock
 * takes, and taking lock 0 leaves lock 1 free. */
static void test_spinlock_array_elements_are_independent(void)
{
    static SPINLOCK_ARRAY(locks, 2);

    spin_init(SPINLOCK_AT(locks, 0));
    spin_init(SPINLOCK_AT(locks, 1));
    TEST_ASSERT_EQUAL_UINT64(CACHE_LINE_SIZE,
                             (uintptr_t)SPINLOCK_AT(locks, 1) -
                             (uintptr_t)SPINLOCK_AT(locks, 0));
    TEST_ASSERT_EQUAL_UINT64(0, (uintptr_t)SPINLOCK_AT(locks, 0) % CACHE_LINE_SIZE);

    TEST_ASSERT_TRUE(spin_trylock(SPINLOCK_AT(locks, 0)));
    TEST_ASSERT_TRUE(spin_trylock(SPINLOCK_AT(locks, 1)));
    spin_unlock(SPINLOCK_AT(locks, 1));
    spin_unlock(SPINLOCK_AT(locks, 0));
    TEST_ASSERT_EQUAL_UINT32(0, SPINLOCK_AT(locks, 0)->lock);
    TEST_ASSERT_EQUAL_UINT32(0, SPINLOCK_AT(locks, 1)->lock);
}

/* spin_trylock contract (#1367): strong. The boot-test hook in
 * spinlock.h executes CLREX between LDAXR and STXR, which makes the STXR
 * fail on a free lock exactly as a timer IRQ (exception return) between
 * the pair does, but every time instead of once in many runs. A trylock
 * that reported such a failure as "held" (the pre-#1367 code) returns 0
 * here; the strong loop retries the pair, consumes all three forced
 * failures and takes the lock. A held lock still fails, on the first
 * LDAXR, without reaching the STXR. x86-64's XCHG has no spurious
 * failure; there the test checks the same contract directly. */
#if defined(ENABLE_BOOT_TESTS) && !defined(PLATFORM_X86_64) && !defined(SPINLOCK_SKIP_LOCKING)
spinlock_t *volatile spin_trylock_test_lock;
volatile uint32_t spin_trylock_test_clrex;
#endif

static void test_spin_trylock_strong_under_stxr_failure(void)
{
    static SPINLOCK_ARRAY(lk, 1);
    spinlock_t *lock = SPINLOCK_AT(lk, 0);
    spin_init(lock);

#if defined(ENABLE_BOOT_TESTS) && !defined(PLATFORM_X86_64) && !defined(SPINLOCK_SKIP_LOCKING)
    TEST_ASSERT_TRUE(spinlock_hw_enabled);

    spin_trylock_test_clrex = 3;
    spin_trylock_test_lock = lock;
    int got = spin_trylock(lock);
    uint32_t left = spin_trylock_test_clrex;
    spin_trylock_test_lock = NULL;
    spin_trylock_test_clrex = 0;
    TEST_ASSERT_MESSAGE(left == 0, "forced STXR failures not all consumed");
    TEST_ASSERT_MESSAGE(got == 1, "free lock reported held after an STXR failure");
    TEST_ASSERT_EQUAL_UINT32(1, lock->lock);

    spin_trylock_test_clrex = 2;
    spin_trylock_test_lock = lock;
    got = spin_trylock(lock);
    left = spin_trylock_test_clrex;
    spin_trylock_test_lock = NULL;
    spin_trylock_test_clrex = 0;
    TEST_ASSERT_MESSAGE(got == 0, "held lock reported free");
    TEST_ASSERT_MESSAGE(left == 2, "held lock reached the STXR");
#else
    TEST_ASSERT_EQUAL_INT(1, spin_trylock(lock));
    TEST_ASSERT_EQUAL_INT(0, spin_trylock(lock));
#endif
    spin_unlock(lock);
    TEST_ASSERT_EQUAL_UINT32(0, lock->lock);
}

int test_suite_percpu_layout(void)
{
    UnityBegin("test_percpu_layout.c");
    uart_puts("  [percpu_layout] one cache line per per-CPU element (#1263)\n");
    RUN_TEST(test_checker_rejects_a_packed_array);
    RUN_TEST(test_sched_static_arrays_one_line_per_cpu);
    RUN_TEST(test_rq_lock_is_first_and_padded);
    RUN_TEST(test_global_arrays_one_line_per_cpu);
    RUN_TEST(test_current_task_slots_one_line_per_cpu);
    RUN_TEST(test_preempt_state_one_line_per_cpu);
    RUN_TEST(test_smp_wake_sgi_arrays_one_line_per_cpu);
    RUN_TEST(test_pmu_arrays_one_line_per_cpu);
    RUN_TEST(test_slot_trace_arrays_one_line_per_cpu);
    RUN_TEST(test_spinlock_array_elements_are_independent);
    RUN_TEST(test_spin_trylock_strong_under_stxr_failure);
    return UnityEnd();
}
