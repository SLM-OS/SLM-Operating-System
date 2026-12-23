/*
 * test_wait.h - wall-clock bounded waits for kernel tests
 *
 * A test that waits for another task to set a flag must bound the wait by
 * time, not by a count of yield() calls or loop iterations. A yield that
 * finds nothing else to run costs about 2.3 us on Pi 5 with the NC axis and
 * about 0.1 us without it (#1193), so the same count expires 20 times sooner
 * in wall time once a context switch gets faster, while the work the test
 * waits for takes as long as before (#1202, #1205). These helpers yield
 * until the condition holds or the timeout passes on the hardware counter
 * (timer_get_count()), and return the elapsed time.
 *
 * On a timeout each helper keeps yielding for 1 s and logs whether the
 * condition holds 1, 10, 100 and 1000 ms after the bound and when it first
 * held, so a failure log separates "too slow" (it holds late) from "never
 * happened" (it never holds). A pass that used more than a quarter of the
 * bound is logged too, so a bound that is getting tight shows up before it
 * fails.
 *
 * Choosing a bound: at least what the old count took on the slowest kernel
 * measured, Pi 5 with the NC axis (2.3 us per bare yield, C1 run 2), rounded
 * up, and never less than 1 s unless measured, because a yield inside a
 * wait loop can run other tasks for milliseconds (C1 run 2 measured
 * 1.16 to 5.3 ms per yield in test_component_cleanup_ctx_is_per_task). A
 * pass returns as soon as the condition holds, so a generous bound costs
 * nothing on success.
 */

#ifndef TEST_WAIT_H
#define TEST_WAIT_H

#include <stdbool.h>
#include <stdint.h>
#include "../include/spinlock.h"   /* irq_flags_t */

struct task;

/* Condition: true when the wait is over. Called with the ctx given to the
 * wait, from the waiting task, once per poll. */
typedef bool (*test_wait_cond_t)(void *ctx);

/* Optional value to log at the bound and at each re-poll (for example a
 * free-page count), or NULL. */
typedef long long (*test_wait_val_t)(void *ctx);

/* Bounds in microseconds, written readably. */
#define TEST_WAIT_MS(ms) ((uint64_t)(ms) * 1000u)
#define TEST_WAIT_S(s)   ((uint64_t)(s) * 1000000u)

/*
 * Yield until cond(ctx) is true or timeout_us of wall clock has passed.
 * Returns the elapsed microseconds when the condition held (0 if it held on
 * entry), or -1 on a timeout, after the 1 s of re-polls and the log line.
 * `what` names the wait in the log.
 */
long long test_wait_until(const char *what, test_wait_cond_t cond, void *ctx,
                          uint64_t timeout_us);

/* As test_wait_until, also logging val(ctx) at the bound and each re-poll. */
long long test_wait_until_v(const char *what, test_wait_cond_t cond,
                            test_wait_val_t val, void *ctx,
                            uint64_t timeout_us);

/* Wait for *flag to be true (load-acquire). */
long long test_wait_flag(const char *what, volatile bool *flag,
                         uint64_t timeout_us);

/* Wait for *v >= target (load-acquire). */
long long test_wait_int_at_least(const char *what, volatile int *v, int target,
                                 uint64_t timeout_us);

/* Wait for *v != 0 (load-acquire). */
long long test_wait_u32_nonzero(const char *what, volatile uint32_t *v,
                                uint64_t timeout_us);

/* Wait for t->state == TASK_TERMINATED. */
long long test_wait_task_terminated(const char *what, struct task *t,
                                    uint64_t timeout_us);

/* Microseconds between two timer_get_count() stamps (b >= a). */
long long test_wait_us_between(uint64_t a, uint64_t b);

/*
 * CPU fence (#1233): hold every CPU except the caller's out of the
 * scheduler for a short window, so that no other CPU can steal, run or
 * move a task the caller queues inside the window.
 *
 * Under WORK_STEALING an unpinned task added to a CPU's queue is also
 * published to that CPU's steal deque, and any idle CPU may take it and
 * change its assigned_cpu before the caller looks. A test that checks
 * where the scheduler placed an unpinned task must therefore look while no
 * other CPU can run sched_try_steal(). The fence gives that guarantee:
 *
 *   test_cpu_fence_begin() creates one spinner task per CPU while the
 *   caller's IRQs are still enabled (task_create allocates and may wait),
 *   then masks IRQs on the caller (so it can neither be preempted nor
 *   moved, and its own tick cannot run the rebalancer) and queues on
 *   every other CPU the spinner pinned to that CPU, which masks IRQs and
 *   spins until released (the one created for the caller's CPU is never
 *   queued and is destroyed at the release). It returns true only after each of those
 *   spinners has reported, from its own CPU, that it is spinning. A CPU
 *   that runs a spinner with IRQs masked does not enter schedule() (so
 *   it neither steals nor picks a queued task) until the release; and
 *   the schedule() that switched it to the spinner had already finished
 *   any steal it was doing, because a steal completes before the switch.
 *   So between a true return and test_cpu_fence_end() only the caller's
 *   CPU runs scheduler code.
 *
 *   test_cpu_fence_end() releases the spinners, restores the caller's IRQ
 *   state and reaps them.
 *
 * Inside the window: no TEST_ASSERT (an assert returns from the test and
 * would leave the other CPUs spinning with IRQs masked), no yield or sleep
 * and no wait on another CPU. Record what is to be checked and assert
 * after test_cpu_fence_end().
 *
 * On a false return (a spinner did not report within timeout_us) begin
 * has already logged each CPU's state, released whatever spinners
 * started and restored IRQs; the caller must not call end and should fail
 * the test.
 *
 * Spinners left alive: begin (on failure) and end reap each spinner that
 * exits within 1 s of the release. One that does not (its CPU never ran it,
 * or never ran it again) is logged ("left alive") and not destroyed, so its
 * task slot and stack leak. It cannot disturb a later fence: every fence
 * has an epoch, each spinner carries the epoch of the fence that created
 * it, a release marks that epoch released, and a spinner whose epoch is
 * released exits without reporting or spinning when it finally runs; begin
 * counts only reports tagged with its own epoch.
 *
 * Platforms: used by the scheduler and integration suites, which are built
 * for ARM64 only. It compiles on x86-64 (the spin hint is `pause`) but no
 * x86-64 test calls it, so it is untested there.
 */
bool test_cpu_fence_begin(const char *what, uint64_t timeout_us,
                          irq_flags_t *flags);
/* Returns false if a spinner did not finish within 1 s of the release
 * (it is logged and left alive, not destroyed). */
bool test_cpu_fence_end(irq_flags_t flags);

#endif /* TEST_WAIT_H */
