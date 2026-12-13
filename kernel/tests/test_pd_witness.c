/*
 * test_pd_witness.c - seeded violations for the preempt_disabled[] witness
 * (PD_WITNESS=ON only; #1287, kernel/include/pd_witness.h).
 *
 * With the tick masked, so everything happens on one CPU, the test sets its
 * own CPU's flag to the wrong value for each check, calls the check, and
 * puts the flag back; inside pd_witness_seed_begin()/_end() the violations
 * count as seeded. It asserts that each kind recorded exactly one violation,
 * all of them seeded, and that the same checks with the right value record
 * none. A real violation on this CPU inside the bracket would make a count
 * two and fail the test; one on another CPU stays unexpected and fails the
 * run at the harness gate (test_harness.c, harness_pd_witness_gate).
 *
 * Writing the own flag with the tick masked is invisible to this CPU's
 * scheduler (the tick cannot run). Another CPU reads it only in
 * sched_try_steal's early-out, where a stray 1 makes a thief skip this CPU
 * for those few instructions.
 */
#include "unity.h"
#include "test_harness.h"
#include "../include/pd_witness.h"
#include "../include/sched.h"
#include "../include/smp.h"
#include "../include/spinlock.h"
#include <stdint.h>

static irq_flags_t pdwt_mask(void)
{
#if defined(PI5_FIQ_TIMER) && !defined(PLATFORM_X86_64)
    irq_flags_t f;
    __asm__ volatile("mrs %0, daif\n\tmsr daifset, #3" : "=r"(f) :: "memory");
    return f;
#else
    return irq_save();
#endif
}

static void test_pd_witness_seeded_each_kind_once(void)
{
    struct pd_witness_totals a;
    struct pd_witness_totals b;
    uint64_t unexpected0 = pd_witness_unexpected();
    pd_witness_totals(&a);

    irq_flags_t f = pdwt_mask();
    uint32_t c = cpu_id();
    int saved = preempt_disabled[c].v;      /* 0: a task outside schedule() */

    /* Right values: no violation (checked against the counts below). */
    preempt_disabled[c].v = 1;
    pd_witness_resume();
    pd_witness_first_run();
    pd_witness_early_ret(c, 1);
    preempt_disabled[c].v = 0;
    pd_witness_exit();
    pd_witness_first_exit();
    pd_witness_owner(c, PDW_SITE_SEEDED);

    /* Wrong values: one violation per kind, seeded. */
    pd_witness_seed_begin();
    preempt_disabled[c].v = 0;
    pd_witness_resume();                    /* W1 wants 1 */
    pd_witness_first_run();                 /* W1F wants 1 */
    pd_witness_early_ret(c, 1);             /* W4: changed since the lock */
    preempt_disabled[c].v = 1;
    pd_witness_exit();                      /* W2 wants 0 */
    pd_witness_first_exit();                /* W2F wants 0 */
    pd_witness_owner(c + 1, PDW_SITE_SEEDED);   /* W3: another CPU's slot */
    pd_witness_seed_end();

    preempt_disabled[c].v = saved;
    irq_restore(f);

    pd_witness_totals(&b);
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        /* Two here; other CPUs' schedule() calls add their own. */
        TEST_ASSERT_TRUE(b.checks[k] - a.checks[k] >= 2);
        TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)(b.viol[k] - a.viol[k]));
        TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)(b.seeded[k] - a.seeded[k]));
    }
    /* The W3 violation is counted at its site too, and a snapshot never
     * shows more site counts than owner violations or more seeded than
     * violations (the read order of pd_witness_snapshot()). */
    TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)(b.owner_sites - a.owner_sites));
    TEST_ASSERT_TRUE(b.owner_sites <= b.viol[PDW_OWNER]);
    for (uint32_t k = 0; k < PDW_KINDS; k++) {
        TEST_ASSERT_TRUE(b.seeded[k] <= b.viol[k]);
    }
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)(pd_witness_unexpected() - unexpected0));
    TEST_ASSERT_EQUAL_INT(saved, preempt_disabled[c].v);
}

int test_suite_pd_witness(void)
{
    UnityBegin("test_pd_witness.c");
    RUN_TEST(test_pd_witness_seeded_each_kind_once);
    return UnityEnd();
}
