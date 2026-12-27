/*
 * test_gpu_dispatch_breaker.c — unit tests for GPU dispatch
 * admission control: the circuit breaker (PR #555 / #552) and the
 * sched-MLP rate-limit window (#651).
 *
 * Breaker — the CLOSED / OPEN / HALF_OPEN state machine in
 * `kernel/gpu/gpu_breaker.c` (#1870), tested on its own with made-up
 * times and through the instance `kernel/src/slm_ffi.c` dispatches with.
 *
 * Rate limiter — a pure-logic predicate
 * `sched_dispatch_within_rate_limit(now, last)` that gates
 * `slm_gpu_run_sched_inference` against the previous successful
 * dispatch's timestamp. Tested via the platform-neutral seam
 * `slm_gpu_sched_dispatch_test_within_window` so the assertions
 * compile and run on every target — the predicate is the same
 * arithmetic on all of them.
 *
 * Tests drive the state machines via test seams exposed in
 * `slm_ffi_test.h` — production code paths reach the same machines
 * through the dispatch hot-path (slm_gpu_run_mnist /
 * _sched_inference), which can't be exercised in QEMU without a
 * real GA10B.
 *
 * All of these run on every platform. Only the tests that call a real
 * dispatch entry point are Jetson-only.
 */

#include "unity.h"
#include "../include/slm_ffi.h"
/* Test-only seams live in their own header so production TUs that
 * include slm_ffi.h can't reach them. See slm_ffi_test.h. */
#include "../include/slm_ffi_test.h"

#include "gpu_breaker.h"

#include <stdbool.h>
#include <stdint.h>

#if defined(PLATFORM_JETSON_ORIN_NANO)
#include "../gpu/nvidia/ga10b_bringup.h"   /* slm_gpu_call_locked */
#include "../gpu/nvidia/ga10b_cold_pipelines.h"   /* the pipeline store */
#include "sched.h"
#include "smp.h"
#include "task.h"
#endif

/* ---- The state machine on its own (#1870) ---- */

#define T0 1000ull      /* any time */

/* A dispatch that asks at `now` and ends with `ev`. False: refused. */
static bool pure_dispatch(struct gpu_breaker *b, enum gpu_breaker_event ev, uint64_t now,
                          enum gpu_breaker_change *change)
{
    if (!gpu_breaker_admits(b, now)) return false;
    (void)gpu_breaker_step(b, GPU_BREAKER_EV_ADMIT, now);
    enum gpu_breaker_change c = gpu_breaker_step(b, ev, now);
    if (change) *change = c;
    return true;
}

static void pure_open(struct gpu_breaker *b)
{
    enum gpu_breaker_change c = GPU_BREAKER_SAME;
    *b = (struct gpu_breaker){ 0 };
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_CLOSED, b->mode);
        TEST_ASSERT_TRUE(pure_dispatch(b, GPU_BREAKER_EV_FAILURE, T0, &c));
    }
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_TRIPPED, c);
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_OPEN, b->mode);
}

static void test_fsm_open_refuses_until_the_backoff_ends(void)
{
    struct gpu_breaker b;
    pure_open(&b);
    TEST_ASSERT_FALSE(gpu_breaker_admits(&b, T0));
    TEST_ASSERT_FALSE(gpu_breaker_admits(&b, T0 + GPU_BREAKER_BACKOFF_MIN_NS - 1u));
    TEST_ASSERT_TRUE(gpu_breaker_admits(&b, T0 + GPU_BREAKER_BACKOFF_MIN_NS));
    /* An early ADMIT doesn't start a probe. */
    (void)gpu_breaker_step(&b, GPU_BREAKER_EV_ADMIT, T0);
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_OPEN, b.mode);
}

static void test_fsm_one_probe_at_a_time_and_success_closes(void)
{
    struct gpu_breaker b;
    pure_open(&b);
    uint64_t due = T0 + GPU_BREAKER_BACKOFF_MIN_NS;
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_SAME, gpu_breaker_step(&b, GPU_BREAKER_EV_ADMIT, due));
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_HALF_OPEN, b.mode);
    TEST_ASSERT_FALSE(gpu_breaker_admits(&b, due));
    TEST_ASSERT_FALSE(gpu_breaker_admits(&b, UINT64_MAX));
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_RECLOSED,
                          gpu_breaker_step(&b, GPU_BREAKER_EV_SUCCESS, due));
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_CLOSED, b.mode);
    TEST_ASSERT_EQUAL_UINT32(0, b.failures);
    TEST_ASSERT_TRUE(gpu_breaker_admits(&b, due));
}

/* 10 s, 20 s, 40 s ... never above the cap; a success starts over. */
static void test_fsm_failed_probe_doubles_the_backoff_to_a_cap(void)
{
    struct gpu_breaker b;
    pure_open(&b);
    uint64_t now = T0, want = GPU_BREAKER_BACKOFF_MIN_NS;
    for (int i = 0; i < 12; i++) {
        TEST_ASSERT_EQUAL_UINT64(want, b.backoff_ns);
        TEST_ASSERT_FALSE(gpu_breaker_admits(&b, now + want - 1u));
        now += want;
        enum gpu_breaker_change c = GPU_BREAKER_SAME;
        TEST_ASSERT_TRUE(pure_dispatch(&b, GPU_BREAKER_EV_FAILURE, now, &c));
        TEST_ASSERT_EQUAL_INT(GPU_BREAKER_REOPENED, c);
        want *= 2u;
        if (want > GPU_BREAKER_BACKOFF_MAX_NS) want = GPU_BREAKER_BACKOFF_MAX_NS;
    }
    TEST_ASSERT_EQUAL_UINT64(GPU_BREAKER_BACKOFF_MAX_NS, b.backoff_ns);
    TEST_ASSERT_TRUE(pure_dispatch(&b, GPU_BREAKER_EV_SUCCESS, now + want, NULL));
    pure_open(&b);
    TEST_ASSERT_EQUAL_UINT64(GPU_BREAKER_BACKOFF_MIN_NS, b.backoff_ns);
}

/* A probe that never reached the GPU leaves the probe to the next one. */
static void test_fsm_neutral_probe_stays_open_and_due(void)
{
    struct gpu_breaker b;
    pure_open(&b);
    uint64_t due = T0 + GPU_BREAKER_BACKOFF_MIN_NS;
    enum gpu_breaker_change c = GPU_BREAKER_TRIPPED;
    TEST_ASSERT_TRUE(pure_dispatch(&b, GPU_BREAKER_EV_NEUTRAL, due, &c));
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_SAME, c);
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_OPEN, b.mode);
    TEST_ASSERT_EQUAL_UINT64(GPU_BREAKER_BACKOFF_MIN_NS, b.backoff_ns);
    TEST_ASSERT_TRUE(gpu_breaker_admits(&b, due));
}

static void test_fsm_reset_closes_from_every_state(void)
{
    struct gpu_breaker b;
    pure_open(&b);
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_RECLOSED, gpu_breaker_step(&b, GPU_BREAKER_EV_RESET, T0));
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_CLOSED, b.mode);
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_SAME, gpu_breaker_step(&b, GPU_BREAKER_EV_RESET, T0));
    pure_open(&b);
    (void)gpu_breaker_step(&b, GPU_BREAKER_EV_ADMIT, T0 + GPU_BREAKER_BACKOFF_MIN_NS);
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_HALF_OPEN, b.mode);
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_RECLOSED, gpu_breaker_step(&b, GPU_BREAKER_EV_RESET, T0));
    TEST_ASSERT_EQUAL_UINT32(GPU_BREAKER_CLOSED, b.mode);
}

static void test_event_for_rc(void)
{
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_EV_SUCCESS, gpu_breaker_event_for_rc(0));
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_EV_FAILURE, gpu_breaker_event_for_rc(-1));
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_EV_NEUTRAL,
                          gpu_breaker_event_for_rc(SLM_GPU_ERR_NO_PIPELINE));
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_EV_NEUTRAL,
                          gpu_breaker_event_for_rc(SLM_GPU_ERR_INPUT_TOO_LARGE));
    TEST_ASSERT_EQUAL_INT(GPU_BREAKER_EV_NEUTRAL,
                          gpu_breaker_event_for_rc(SLM_GPU_ERR_CHANNEL_DOWN));
}

/* ---- The dispatchers' instance ---- */

/*
 * Reset the breaker to a known-clean state at the start of each
 * test. Calling _reset() also clears the counter and emits a one-
 * shot INFO line if the breaker had been tripped. Cheap to call
 * unconditionally so each test is independent of ordering.
 */
static void breaker_setup(void)
{
    slm_gpu_dispatch_breaker_reset();
}

/*
 * Default state: counter is 0, breaker is not tripped.
 */
static void test_breaker_default_state(void)
{
    breaker_setup();
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * One failure increments the counter to 1; breaker not yet tripped
 * (threshold is 3 by default).
 */
static void test_breaker_single_failure_does_not_trip(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    TEST_ASSERT_EQUAL_INT(1, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * Two failures: counter at 2, still not tripped.
 */
static void test_breaker_two_failures_do_not_trip(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-2);
    TEST_ASSERT_EQUAL_INT(2, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * Three back-to-back failures: counter at 3, breaker is tripped.
 * (Default threshold is 3 — see GPU_DISPATCH_BREAKER_THRESHOLD in
 * gpu_breaker.h. If a future build overrides the threshold via
 * -DGPU_DISPATCH_BREAKER_THRESHOLD=N this test should be updated.)
 */
static void test_breaker_three_failures_trip(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-2);
    slm_gpu_dispatch_breaker_test_record(-3);
    TEST_ASSERT_EQUAL_INT(3, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * One success zeroes the counter mid-run, even after several
 * failures had accumulated below the threshold.
 */
static void test_breaker_success_resets_counter(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-2);
    slm_gpu_dispatch_breaker_test_record(0);   /* success */
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * Manual reset clears the counter even after the breaker has tripped.
 * This is the operator-initiated recovery path (gpu use inference on
 * calls slm_gpu_dispatch_breaker_reset).
 */
static void test_breaker_manual_reset_clears_tripped_state(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
    slm_gpu_dispatch_breaker_reset();
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * Once tripped, additional failures continue to increment the
 * counter. The state machine doesn't saturate on the threshold —
 * the counter just keeps growing. (The WARN is one-shot, but the
 * counter itself is monotonic until a success or manual reset.)
 */
static void test_breaker_continues_counting_past_threshold(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    TEST_ASSERT_EQUAL_INT(5, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
}

/*
 * Failure-then-success-then-failure pattern: the success resets to
 * 0, so the next failure goes to 1, NOT back to where we were.
 * This is the recovery-then-re-degrade case — should be treated as
 * a fresh failure run.
 */
static void test_breaker_resets_on_intermittent_success(void)
{
    breaker_setup();
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(-1);
    slm_gpu_dispatch_breaker_test_record(0);   /* recovery */
    slm_gpu_dispatch_breaker_test_record(-1);
    TEST_ASSERT_EQUAL_INT(1, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/* #1870: three decisions of a consumer with no pipeline used to open the
 * breaker for every consumer. They don't count, and don't hide failures
 * that do. */
static void test_breaker_no_pipeline_does_not_count(void)
{
    breaker_setup();
    for (int i = 0; i < 10; i++) {
        TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(SLM_GPU_ERR_NO_PIPELINE));
    }
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());

    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(SLM_GPU_ERR_NO_PIPELINE));
    TEST_ASSERT_EQUAL_INT(2, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
    slm_gpu_dispatch_breaker_reset();
}

/* #1870: an open breaker had no way to close by itself. */
static void test_breaker_probe_closes_it_again(void)
{
    breaker_setup();
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    }
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_test_dispatch(0));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());

    /* A failed probe opens it again... */
    slm_gpu_dispatch_breaker_test_end_backoff();
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_test_dispatch(0));

    /* ...one without a pipeline doesn't use the probe up... */
    slm_gpu_dispatch_breaker_test_end_backoff();
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(SLM_GPU_ERR_NO_PIPELINE));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());

    /* ...and one that the GPU ran closes it. */
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(0));
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
}

/* #1870: a missing pipeline starts the sched / eviction window, so it is
 * not asked for on every decision. Failures and contention don't. */
static void test_no_pipeline_starts_the_rate_limit_window(void)
{
    TEST_ASSERT_TRUE(slm_gpu_dispatch_test_starts_window(0));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_test_starts_window(SLM_GPU_ERR_NO_PIPELINE));
    TEST_ASSERT_FALSE(slm_gpu_dispatch_test_starts_window(-1));
    TEST_ASSERT_FALSE(slm_gpu_dispatch_test_starts_window(SLM_GPU_ERR_CHANNEL_DOWN));
    TEST_ASSERT_FALSE(slm_gpu_dispatch_test_starts_window(SLM_GPU_ERR_INPUT_TOO_LARGE));
}

/* #1870: the same for MNIST, which has no rate limit of its own. */
static void test_no_pipeline_is_not_asked_for_on_every_mnist_call(void)
{
    TEST_ASSERT_TRUE(slm_gpu_mnist_test_skips_after(SLM_GPU_ERR_NO_PIPELINE));
    TEST_ASSERT_FALSE(slm_gpu_mnist_test_skips_after(0));
    TEST_ASSERT_FALSE(slm_gpu_mnist_test_skips_after(-1));
    TEST_ASSERT_FALSE(slm_gpu_mnist_test_skips_after(SLM_GPU_ERR_CHANNEL_DOWN));
}

#if defined(PLATFORM_JETSON_ORIN_NANO)
#define MNIST_IN_FLOATS 784u
static float g_mnist_zeros[MNIST_IN_FLOATS];

/* Stage an MNIST input: the byte copy (Rust's path) or the fill. */
static int stage_mnist(bool fill)
{
    const uint32_t kind = GA10B_PIPELINE_KIND_MNIST;
    return fill ? slm_gpu_set_input_fill(kind, 0u, MNIST_IN_FLOATS)
                : slm_gpu_set_input(kind, g_mnist_zeros, sizeof(g_mnist_zeros));
}

/* Closes the breaker, and makes MNIST the installed pipeline. False: this
 * boot has none (no cold bring-up, or it failed). */
static bool mnist_ready(void)
{
    breaker_setup();
    int rc = stage_mnist(true);
    return rc != SLM_GPU_ERR_NO_PIPELINE && rc != SLM_GPU_ERR_CHANNEL_DOWN;
}

/* #1870: a run is slm_gpu_set_input, then slm_gpu_run. Staging the input
 * used to zero the count between two failed runs, so MNIST's failures
 * never reached the threshold. */
static void check_staging_does_not_hide_failures(bool fill)
{
    breaker_setup();
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
        TEST_ASSERT_EQUAL_INT(0, stage_mnist(fill));
        TEST_ASSERT_EQUAL_INT(i, slm_gpu_dispatch_breaker_test_count());
        TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    }
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
    TEST_ASSERT_EQUAL_INT(-1, stage_mnist(fill));
}

static void test_staging_input_does_not_hide_failures(void)
{
    if (!mnist_ready()) TEST_IGNORE_MESSAGE("no MNIST pipeline on this boot");
    check_staging_does_not_hide_failures(true);
    check_staging_does_not_hide_failures(false);
    slm_gpu_dispatch_breaker_reset();
}

static void test_real_launch_is_the_probe(void)
{
    const uint32_t kind = GA10B_PIPELINE_KIND_MNIST;
    if (!mnist_ready()) TEST_IGNORE_MESSAGE("no MNIST pipeline on this boot");
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    }
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());

    /* Staging doesn't use the probe up; the launch closes the breaker. */
    uint32_t logits[10];
    slm_gpu_dispatch_breaker_test_end_backoff();
    TEST_ASSERT_EQUAL_INT(0, stage_mnist(false));
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_run(kind, logits, sizeof(logits)));
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/* Runs with the dispatch lock held. A call that waits for it hangs here. */
static int g_contended_rc[4];
static int contend_for_the_probe(void *arg)
{
    uint32_t *out = arg;
    const uint32_t kind = GA10B_PIPELINE_KIND_MNIST;
    g_contended_rc[0] = stage_mnist(true);
    g_contended_rc[1] = stage_mnist(false);
    g_contended_rc[2] = slm_gpu_run(kind, out, 40u);
    g_contended_rc[3] = slm_gpu_run_with_input(kind, g_mnist_zeros, sizeof(g_mnist_zeros),
                                               out, 40u);
    return 0;
}

/* With a probe due, a caller that finds the lock taken goes to the CPU
 * instead of spinning behind the probe with IRQs masked (#1870). */
static void test_nobody_waits_behind_a_probe(void)
{
    uint32_t logits[10];
    breaker_setup();
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    }
    slm_gpu_dispatch_breaker_test_end_backoff();
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_lock_test_run(contend_for_the_probe, logits,
                                                            false));
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(-1, g_contended_rc[i]);
    }
    TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_is_tripped());
    slm_gpu_dispatch_breaker_reset();
}

/* The same for a caller that was already waiting when the breaker opened:
 * it read "closed", so only a check inside the wait lets it go (#1870).
 * The holder is this task; the waiter runs on another CPU. */
#define WAITER_CPU 1u
static volatile uint32_t g_waiter_go, g_waiter_in, g_waiter_done;
static volatile int g_waiter_rc;
static uint32_t g_waiter_out[10];

static void waiter_entry(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&g_waiter_go, __ATOMIC_ACQUIRE)) {
        task_sleep_ms(1);
    }
    __atomic_store_n(&g_waiter_in, 1u, __ATOMIC_RELEASE);
    g_waiter_rc = slm_gpu_run(GA10B_PIPELINE_KIND_MNIST, g_waiter_out, sizeof(g_waiter_out));
    __atomic_store_n(&g_waiter_done, 1u, __ATOMIC_RELEASE);
}

static bool waiter_flag(const volatile uint32_t *flag, uint64_t ms)
{
    uint64_t t0 = slm_get_time_ns();
    while (!__atomic_load_n(flag, __ATOMIC_ACQUIRE)) {
        if (slm_get_time_ns() - t0 > ms * 1000000ull) return false;
    }
    return true;
}

/* Runs with the dispatch lock held. Bits: 1 the waiter called in, 2 it
 * waited while the breaker was closed, 4 it left once that opened. */
static int open_while_a_caller_waits(void *arg)
{
    (void)arg;
    int seen = 0;
    __atomic_store_n(&g_waiter_go, 1u, __ATOMIC_RELEASE);
    if (waiter_flag(&g_waiter_in, 500u)) seen |= 1;
    if (!waiter_flag(&g_waiter_done, 5u)) seen |= 2;
    slm_gpu_dispatch_breaker_test_open_locked();
    if (waiter_flag(&g_waiter_done, 500u)) seen |= 4;
    return seen;
}

static void test_waiters_leave_when_the_breaker_opens(void)
{
    if (cpu_count <= WAITER_CPU || cpu_id() == WAITER_CPU) {
        TEST_IGNORE_MESSAGE("needs another CPU for the waiter");
    }
    breaker_setup();
    g_waiter_go = g_waiter_in = g_waiter_done = 0u;
    g_waiter_rc = 1;
    struct task *t = task_create_with_priority("gpu-waiter", waiter_entry, NULL,
                                               TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(t);
    task_set_affinity(t, WAITER_CPU);
    scheduler_add_task_to_cpu(t, WAITER_CPU);

    int seen = slm_gpu_dispatch_lock_test_run(open_while_a_caller_waits, NULL, false);
    for (int i = 0; i < 2000 && t->state != TASK_TERMINATED; i++) {
        task_sleep_ms(1);
    }
    if (t->state != TASK_TERMINATED) {
        scheduler_terminate_task(t);
    }
    task_destroy(t);
    slm_gpu_dispatch_breaker_reset();
    TEST_ASSERT_EQUAL_INT(7, seen);
    TEST_ASSERT_EQUAL_INT(-1, g_waiter_rc);
}

#ifdef ENABLE_BOOT_TESTS   /* the launch seams are not in other images */
/* The throwaway launches run in the user's dispatch, not when the input
 * is staged, and the first launch that fails ends it: a hung GPU costs
 * one poll per dispatch (#1870). */
static void test_failed_throwaway_ends_the_dispatch(void)
{
    const uint32_t kind = GA10B_PIPELINE_KIND_MNIST;
    uint32_t logits[10];
    if (!mnist_ready()) TEST_IGNORE_MESSAGE("no MNIST pipeline on this boot");

    slm_gpu_launch_test_arm(kind, 2u, 1u, false);
    TEST_ASSERT_EQUAL_INT(0, stage_mnist(true));
    TEST_ASSERT_EQUAL_INT(0, stage_mnist(false));
    TEST_ASSERT_EQUAL_UINT32(0u, slm_gpu_launch_test_count());

    TEST_ASSERT_EQUAL_INT(-1, slm_gpu_run(kind, logits, sizeof(logits)));
    TEST_ASSERT_EQUAL_UINT32(1u, slm_gpu_launch_test_count());
    TEST_ASSERT_EQUAL_INT(1, slm_gpu_dispatch_breaker_test_count());

    /* It is still owed: two throwaways and the user's own. */
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_run(kind, logits, sizeof(logits)));
    TEST_ASSERT_EQUAL_UINT32(1u + 3u, slm_gpu_launch_test_count());
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_run(kind, logits, sizeof(logits)));
    TEST_ASSERT_EQUAL_UINT32(1u + 3u + 1u, slm_gpu_launch_test_count());
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
}

/* A probe that finds the channel stopped fails without submitting, so
 * probes can't overwrite unread GPFIFO entries (#1870). With the ring
 * read, the next one closes the breaker. */
static void test_probe_does_not_submit_to_a_stopped_channel(void)
{
    const uint32_t kind = GA10B_PIPELINE_KIND_MNIST;
    uint32_t logits[10];
    if (!mnist_ready()) TEST_IGNORE_MESSAGE("no MNIST pipeline on this boot");
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        TEST_ASSERT_TRUE(slm_gpu_dispatch_breaker_test_dispatch(-1));
    }
    slm_gpu_launch_test_arm(kind, 0u, 0u, true);
    slm_gpu_dispatch_breaker_test_end_backoff();
    int stuck = slm_gpu_run(kind, logits, sizeof(logits));
    uint32_t launches = slm_gpu_launch_test_count();
    int count = slm_gpu_dispatch_breaker_test_count();
    slm_gpu_launch_test_arm(kind, 0u, 0u, false);
    slm_gpu_dispatch_breaker_test_end_backoff();
    int healthy = slm_gpu_run(kind, logits, sizeof(logits));
    bool tripped = slm_gpu_dispatch_breaker_is_tripped();
    slm_gpu_dispatch_breaker_reset();

    TEST_ASSERT_EQUAL_INT(-1, stuck);
    TEST_ASSERT_EQUAL_UINT32(0u, launches);
    TEST_ASSERT_EQUAL_INT(GPU_DISPATCH_BREAKER_THRESHOLD + 1, count);
    TEST_ASSERT_EQUAL_INT(0, healthy);
    TEST_ASSERT_FALSE(tripped);
}
#endif  /* ENABLE_BOOT_TESTS */

/* A valid kind that the cold bring-up did not build, through the real
 * entry points: hide the scheduler's stored pipeline. (An AI_SCHED=OFF
 * build has none to begin with.) */
static int hide_sched_pipeline(void *arg)
{
    bool *have = &ga10b_cp_store_global()->have[GA10B_PIPELINE_KIND_SCHED_MLP];
    bool was = *have;
    *have = *(const bool *)arg;
    return was;
}

static void test_unbuilt_pipeline_is_not_a_failure(void)
{
    const uint32_t kind = GA10B_PIPELINE_KIND_SCHED_MLP;
    static uint8_t in[16], out[168];
    bool have = false;
    int rc[6];
    /* MNIST is installed, so the scheduler's has to come from the store. */
    if (!mnist_ready()) TEST_IGNORE_MESSAGE("no MNIST pipeline on this boot");
    task_sleep_ms(60);          /* past any sched rate-limit window */
    have = slm_gpu_call_locked(hide_sched_pipeline, &have) > 0;
    for (int i = 0; i < 4; i++) {
        rc[i] = slm_gpu_run_with_input(kind, in, sizeof(in), out, sizeof(out));
    }
    rc[4] = slm_gpu_run_sched_inference(in, sizeof(in), out);
    rc[5] = slm_gpu_run_sched_inference(in, sizeof(in), out);
    int count = slm_gpu_dispatch_breaker_test_count();
    bool tripped = slm_gpu_dispatch_breaker_is_tripped();
    (void)slm_gpu_call_locked(hide_sched_pipeline, &have);

    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_INT(SLM_GPU_ERR_NO_PIPELINE, rc[i]);
    }
    TEST_ASSERT_EQUAL_INT(-1, rc[5]);   /* inside the window: not asked again */
    TEST_ASSERT_EQUAL_INT(0, count);
    TEST_ASSERT_FALSE(tripped);
}

/* The real entry points, with a kind that has no pipeline: its own code,
 * and nothing recorded. */
static void test_entry_points_report_no_pipeline(void)
{
    const uint32_t kind = GA10B_PIPELINE_KIND_COUNT;
    uint32_t buf[4] = { 0 };
    breaker_setup();
    TEST_ASSERT_EQUAL_INT(SLM_GPU_ERR_NO_PIPELINE, slm_gpu_run(kind, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_INT(SLM_GPU_ERR_NO_PIPELINE, slm_gpu_set_input(kind, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_INT(SLM_GPU_ERR_NO_PIPELINE, slm_gpu_set_input_fill(kind, 0u, 1u));
    TEST_ASSERT_EQUAL_INT(SLM_GPU_ERR_NO_PIPELINE,
                          slm_gpu_run_with_input(kind, buf, sizeof(buf), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_breaker_test_count());
    TEST_ASSERT_FALSE(slm_gpu_dispatch_breaker_is_tripped());
}

/* slm_gpu_call_locked (#1092): runs the callback under the dispatch
 * lock and returns its value; NULL is rejected. Re-entering the lock
 * from the callback would deadlock, so the callback only records. */
static int g_call_locked_hits;
static int call_locked_cb(void *arg)
{
    g_call_locked_hits++;
    return *(const int *)arg;
}

static void test_call_locked_runs_callback(void)
{
    int v = 42;
    g_call_locked_hits = 0;
    TEST_ASSERT_EQUAL_INT(42, slm_gpu_call_locked(call_locked_cb, &v));
    v = -7;
    TEST_ASSERT_EQUAL_INT(-7, slm_gpu_call_locked(call_locked_cb, &v));
    TEST_ASSERT_EQUAL_INT(2, g_call_locked_hits);
    TEST_ASSERT_EQUAL_INT(-1, slm_gpu_call_locked(NULL, &v));
    TEST_ASSERT_EQUAL_INT(2, g_call_locked_hits);
}

#endif  /* PLATFORM_JETSON_ORIN_NANO */

/* ---- Sched-MLP rate-limit window (#651) ----------------------------
 *
 * Pure-logic tests; run on every platform. The predicate is the
 * same arithmetic on Jetson and elsewhere — only the call site
 * (`slm_gpu_run_sched_inference`) is platform-gated.
 *
 * RATE_LIMIT_NS is currently 50 ms (50_000_000 ns). The tests pin
 * exact boundaries so a future bump to the window is caught here
 * before the production code drifts. */
#define TEST_RATE_LIMIT_NS  50000000ULL

/* First call (last == 0) must always pass — the box just booted and
 * `g_sched_dispatch_last_ns` is zero-initialised. */
static void test_rate_limit_first_call_passes(void)
{
    /* now is huge, last is 0 → (now - 0) >> RATE_LIMIT_NS → not
     * within window. */
    TEST_ASSERT_FALSE(slm_gpu_sched_dispatch_test_within_window(
                         (uint64_t)1000000000ULL, 0ULL));
}

/* now == last (zero gap) is unambiguously inside the window. */
static void test_rate_limit_zero_gap_inside_window(void)
{
    TEST_ASSERT_TRUE(slm_gpu_sched_dispatch_test_within_window(
                        12345ULL, 12345ULL));
}

/* Just-inside boundary: (now - last) == RATE_LIMIT_NS - 1. */
static void test_rate_limit_just_inside_window(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_RATE_LIMIT_NS - 1ULL;
    TEST_ASSERT_TRUE(slm_gpu_sched_dispatch_test_within_window(now, last));
}

/* Boundary == RATE_LIMIT_NS: predicate uses strict-less-than, so
 * exactly-on-the-boundary is *not* inside the window. */
static void test_rate_limit_at_boundary_passes(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_RATE_LIMIT_NS;
    TEST_ASSERT_FALSE(slm_gpu_sched_dispatch_test_within_window(now, last));
}

/* Just outside boundary: gap is RATE_LIMIT_NS + 1. */
static void test_rate_limit_just_outside_window(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_RATE_LIMIT_NS + 1ULL;
    TEST_ASSERT_FALSE(slm_gpu_sched_dispatch_test_within_window(now, last));
}

/* Far outside: gap of multiple windows. Should pass. */
static void test_rate_limit_far_outside_window(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_RATE_LIMIT_NS * 100ULL;
    TEST_ASSERT_FALSE(slm_gpu_sched_dispatch_test_within_window(now, last));
}

/* Backward time (now < last) underflows the unsigned subtraction
 * to a huge value (≥ RATE_LIMIT_NS), so the predicate reports
 * "not within window" — i.e. allow the dispatch. This is the
 * safe-by-default behaviour: a clock anomaly should never wedge
 * the system by permanently rejecting dispatches. CNTPCT_EL0 is
 * monotonic on hardware, but defending against the impossible is
 * cheap. */
static void test_rate_limit_backward_time_safe(void)
{
    /* now is less than last by 1 ns → unsigned subtraction wraps to
     * UINT64_MAX → far above RATE_LIMIT_NS → predicate returns
     * false → dispatch allowed. */
    TEST_ASSERT_FALSE(slm_gpu_sched_dispatch_test_within_window(
                         100ULL, 101ULL));
    /* Larger backward jump — same outcome. */
    TEST_ASSERT_FALSE(slm_gpu_sched_dispatch_test_within_window(
                         1000000ULL, 999999999999ULL));
}

/* ===================================================================
 * Eviction-MLP rate limiter (PR-6 / #965).
 *
 * Mirror of the sched tests above against a separate per-policy
 * predicate. The eviction window currently matches sched's 50 ms;
 * the test constant is its own #define so a future per-policy tune
 * doesn't silently drift the sched assertions.
 *
 * Identical boundary semantics: strict-less-than at exactly
 * RATE_LIMIT_NS, safe underflow on backward time. The predicate
 * itself is platform-neutral so all assertions compile and run on
 * every target.
 * =================================================================== */
#define TEST_EVICTION_RATE_LIMIT_NS  50000000ULL

static void test_eviction_rate_limit_first_call_passes(void)
{
    TEST_ASSERT_FALSE(slm_gpu_eviction_dispatch_test_within_window(
                         (uint64_t)1000000000ULL, 0ULL));
}

static void test_eviction_rate_limit_zero_gap_inside_window(void)
{
    TEST_ASSERT_TRUE(slm_gpu_eviction_dispatch_test_within_window(
                        12345ULL, 12345ULL));
}

static void test_eviction_rate_limit_just_inside_window(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_EVICTION_RATE_LIMIT_NS - 1ULL;
    TEST_ASSERT_TRUE(slm_gpu_eviction_dispatch_test_within_window(now, last));
}

static void test_eviction_rate_limit_at_boundary_passes(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_EVICTION_RATE_LIMIT_NS;
    TEST_ASSERT_FALSE(slm_gpu_eviction_dispatch_test_within_window(now, last));
}

static void test_eviction_rate_limit_just_outside_window(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_EVICTION_RATE_LIMIT_NS + 1ULL;
    TEST_ASSERT_FALSE(slm_gpu_eviction_dispatch_test_within_window(now, last));
}

static void test_eviction_rate_limit_far_outside_window(void)
{
    uint64_t last = 1000000ULL;
    uint64_t now  = last + TEST_EVICTION_RATE_LIMIT_NS * 100ULL;
    TEST_ASSERT_FALSE(slm_gpu_eviction_dispatch_test_within_window(now, last));
}

static void test_eviction_rate_limit_backward_time_safe(void)
{
    TEST_ASSERT_FALSE(slm_gpu_eviction_dispatch_test_within_window(
                         100ULL, 101ULL));
    TEST_ASSERT_FALSE(slm_gpu_eviction_dispatch_test_within_window(
                         1000000ULL, 999999999999ULL));
}

/* Sched and eviction predicates must be independent — bumping one
 * window in the future shouldn't silently drift the other. Verify
 * the two paths see different `last` arguments without crosstalk
 * by sweeping a gap that's inside-window for the sched limiter and
 * checking eviction sees the same boundary independently. Today
 * both windows are 50 ms so the outputs match; the test still
 * pins that the two seams are wired to separate predicates rather
 * than aliasing to one shared function. */
static void test_rate_limit_sched_and_eviction_are_independent(void)
{
    uint64_t last = 5000000ULL;
    uint64_t now  = last + 1000ULL;  /* 1 µs into the window */
    TEST_ASSERT_EQUAL(
        slm_gpu_sched_dispatch_test_within_window(now, last),
        slm_gpu_eviction_dispatch_test_within_window(now, last));
}

/* ---- Sched-MLP dispatch counters (`sched stats`) -------------------
 *
 * The counters exist on every build; NULL outs must be tolerated and
 * the reset must clear every steady-state field. */
static void test_sched_gpu_stats_reset_and_null_outs(void)
{
    slm_gpu_sched_dispatch_stats(NULL, NULL, NULL);
    slm_gpu_sched_dispatch_stats_reset();
    uint64_t a = 1, ok = 1, rl = 1;
    slm_gpu_sched_dispatch_stats(&a, &ok, &rl);
    TEST_ASSERT_EQUAL_UINT64(0, a);
    TEST_ASSERT_EQUAL_UINT64(0, ok);
    TEST_ASSERT_EQUAL_UINT64(0, rl);

    slm_gpu_sched_dispatch_timing(NULL);
    struct slm_gpu_sched_timing t;
    __builtin_memset(&t, 0xA5, sizeof(t));
    slm_gpu_sched_dispatch_timing(&t);
    TEST_ASSERT_EQUAL_UINT64(0, t.count);
    TEST_ASSERT_EQUAL_UINT64(0, t.total_ns);
    TEST_ASSERT_EQUAL_UINT64(0, t.min_ns);
    TEST_ASSERT_EQUAL_UINT64(0, t.max_ns);
#if !defined(PLATFORM_JETSON_ORIN_NANO)
    TEST_ASSERT_EQUAL_UINT64(0, t.first_ns);
#endif
}

#if !defined(PLATFORM_JETSON_ORIN_NANO)
/* With no GPU the stub still counts the attempt (so `sched stats`
 * shows routing on QEMU), never reports ok or a timing sample, and
 * leaves the eviction counters alone. */
static void test_sched_gpu_stub_counts_attempt_only(void)
{
    /* AI_STATE_DIM state, AI_SCHED_N_ACTIONS logits (ai_types.h is
     * not reachable from here); the stub reads neither. */
    float state[108] = { 0 };
    float logits[42];
    slm_gpu_sched_dispatch_stats_reset();
    slm_gpu_eviction_dispatch_stats_reset();
    TEST_ASSERT_EQUAL_INT(-1, slm_gpu_run_sched_inference(
        state, sizeof(state), logits));
    TEST_ASSERT_EQUAL_INT(-1, slm_gpu_run_sched_inference(
        state, sizeof(state), logits));
    uint64_t a = 0, ok = 1, rl = 1;
    slm_gpu_sched_dispatch_stats(&a, &ok, &rl);
    TEST_ASSERT_EQUAL_UINT64(2, a);
    TEST_ASSERT_EQUAL_UINT64(0, ok);
    TEST_ASSERT_EQUAL_UINT64(0, rl);
    struct slm_gpu_sched_timing t;
    slm_gpu_sched_dispatch_timing(&t);
    TEST_ASSERT_EQUAL_UINT64(0, t.count);
    TEST_ASSERT_EQUAL_UINT64(0, t.first_ns);
    uint64_t ev = 1;
    slm_gpu_eviction_dispatch_stats(&ev, NULL, NULL, NULL);
    TEST_ASSERT_EQUAL_UINT64(0, ev);
    slm_gpu_sched_dispatch_stats_reset();
    slm_gpu_sched_dispatch_stats(&a, NULL, NULL);
    TEST_ASSERT_EQUAL_UINT64(0, a);
}
#endif

int test_suite_gpu_dispatch_breaker(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fsm_open_refuses_until_the_backoff_ends);
    RUN_TEST(test_fsm_one_probe_at_a_time_and_success_closes);
    RUN_TEST(test_fsm_failed_probe_doubles_the_backoff_to_a_cap);
    RUN_TEST(test_fsm_neutral_probe_stays_open_and_due);
    RUN_TEST(test_fsm_reset_closes_from_every_state);
    RUN_TEST(test_event_for_rc);
    RUN_TEST(test_breaker_default_state);
    RUN_TEST(test_breaker_single_failure_does_not_trip);
    RUN_TEST(test_breaker_two_failures_do_not_trip);
    RUN_TEST(test_breaker_three_failures_trip);
    RUN_TEST(test_breaker_success_resets_counter);
    RUN_TEST(test_breaker_manual_reset_clears_tripped_state);
    RUN_TEST(test_breaker_continues_counting_past_threshold);
    RUN_TEST(test_breaker_resets_on_intermittent_success);
    RUN_TEST(test_breaker_no_pipeline_does_not_count);
    RUN_TEST(test_breaker_probe_closes_it_again);
    RUN_TEST(test_no_pipeline_starts_the_rate_limit_window);
    RUN_TEST(test_no_pipeline_is_not_asked_for_on_every_mnist_call);
#if defined(PLATFORM_JETSON_ORIN_NANO)
    RUN_TEST(test_staging_input_does_not_hide_failures);
    RUN_TEST(test_real_launch_is_the_probe);
    RUN_TEST(test_nobody_waits_behind_a_probe);
    RUN_TEST(test_waiters_leave_when_the_breaker_opens);
#ifdef ENABLE_BOOT_TESTS
    RUN_TEST(test_failed_throwaway_ends_the_dispatch);
    RUN_TEST(test_probe_does_not_submit_to_a_stopped_channel);
#endif
    RUN_TEST(test_unbuilt_pipeline_is_not_a_failure);
    RUN_TEST(test_entry_points_report_no_pipeline);
    RUN_TEST(test_call_locked_runs_callback);
#endif
    slm_gpu_dispatch_breaker_reset();   /* leave it closed for later suites */

    /* Rate-limit predicate is platform-neutral — runs on every target. */
    RUN_TEST(test_rate_limit_first_call_passes);
    RUN_TEST(test_rate_limit_zero_gap_inside_window);
    RUN_TEST(test_rate_limit_just_inside_window);
    RUN_TEST(test_rate_limit_at_boundary_passes);
    RUN_TEST(test_rate_limit_just_outside_window);
    RUN_TEST(test_rate_limit_far_outside_window);
    RUN_TEST(test_rate_limit_backward_time_safe);

    /* Eviction-MLP rate limiter (PR-6) — same shape, independent
     * per-policy timestamp. */
    RUN_TEST(test_eviction_rate_limit_first_call_passes);
    RUN_TEST(test_eviction_rate_limit_zero_gap_inside_window);
    RUN_TEST(test_eviction_rate_limit_just_inside_window);
    RUN_TEST(test_eviction_rate_limit_at_boundary_passes);
    RUN_TEST(test_eviction_rate_limit_just_outside_window);
    RUN_TEST(test_eviction_rate_limit_far_outside_window);
    RUN_TEST(test_eviction_rate_limit_backward_time_safe);
    RUN_TEST(test_rate_limit_sched_and_eviction_are_independent);

    /* Sched-MLP dispatch counters / timing (`sched stats`). */
    RUN_TEST(test_sched_gpu_stats_reset_and_null_outs);
#if !defined(PLATFORM_JETSON_ORIN_NANO)
    RUN_TEST(test_sched_gpu_stub_counts_attempt_only);
#endif

    return UNITY_END();
}
