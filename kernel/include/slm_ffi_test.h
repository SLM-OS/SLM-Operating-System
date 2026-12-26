/*
 * slm_ffi_test.h — test-only seams into slm_ffi internals.
 *
 * These declarations exist so unit tests can drive internal state
 * machines (the GPU dispatch circuit breaker in
 * `kernel/tests/test_gpu_dispatch_breaker.c`, the GPU consumer
 * toggles in `kernel/tests/test_eviction.c`) without going through
 * a real GPU dispatch. They are deliberately separated from the
 * public `slm_ffi.h` so production translation units that include
 * the FFI header can't reach the seams by accident — only test
 * sources that explicitly include this header pick them up.
 *
 * Production code must not include this header. There is no runtime
 * check enforcing that, but the `_test_` prefix on each symbol plus
 * the segregation here makes the intent clear during code review.
 *
 * The breaker behind these seams is the real one on every platform;
 * only Jetson dispatches feed it outside the tests.
 */
#ifndef SLM_FFI_TEST_H
#define SLM_FFI_TEST_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Record a dispatch result without a real GPU dispatch and without
 * asking for admission: a GPU failure (rc < 0, not one of the
 * SLM_GPU_ERR_* codes) increments the consecutive-failure count and
 * opens the breaker at the threshold, `rc >= 0` closes it. */
void slm_gpu_dispatch_breaker_test_record(int rc);

/* The breaker's part of a whole dispatch that ends with `rc`: ask for
 * admission as the entry points do, then record. False: refused, nothing
 * recorded (the entry point would have returned -1). */
bool slm_gpu_dispatch_breaker_test_dispatch(int rc);

/* Open the breaker, unreported. The caller holds the dispatch lock
 * (slm_gpu_dispatch_lock_test_run). */
void slm_gpu_dispatch_breaker_test_open_locked(void);

/* Jetson test kernels only (ENABLE_BOOT_TESTS). Count the pipeline
 * launches from now on; `kind` owes `throwaways` before its next user
 * launch; the next `fail_next` launches fail without reaching the GPU;
 * with `ring_stuck` a probe finds unread GPFIFO entries. */
void slm_gpu_launch_test_arm(uint32_t kind, uint32_t throwaways, uint32_t fail_next,
                             bool ring_stuck);
uint32_t slm_gpu_launch_test_count(void);

/* Let an open breaker's back-off end now. */
void slm_gpu_dispatch_breaker_test_end_backoff(void);

/* Read the consecutive-failure count. */
int  slm_gpu_dispatch_breaker_test_count(void);

/* Whether a sched or eviction dispatch that returned `rc` starts that
 * consumer's 50 ms window (#1870). */
bool slm_gpu_dispatch_test_starts_window(int rc);

/* Whether the MNIST call after one that returned `rc` is answered with
 * SLM_GPU_ERR_NO_PIPELINE without taking the dispatch lock (#1870). */
bool slm_gpu_mnist_test_skips_after(int rc);

/* Sched-MLP dispatch rate-limit predicate (#651).
 *
 * Returns true iff `now - last < RATE_LIMIT_NS`, i.e. the next
 * dispatch should be rejected because the previous one finished
 * inside the window. Available on every platform — the predicate
 * itself is pure arithmetic — so the test runs cross-platform even
 * though the call site (`slm_gpu_run_sched_inference`) is gated to
 * Jetson. */
bool slm_gpu_sched_dispatch_test_within_window(uint64_t now, uint64_t last);

/* Eviction-MLP dispatch rate-limit predicate (PR-6 / #965).
 *
 * Same shape and rationale as the sched variant above, but for the
 * eviction path. Predicates are per-policy because a burst of one
 * shouldn't suppress dispatches of the other (they have independent
 * triggers: task_create for sched, alloc_weights eviction for the
 * eviction MLP). Per-policy limits keep the worst-case combined
 * IRQ-off load bounded at the sum, ~18% of one CPU, which is still
 * comfortable under the timer / RX-stall watchdog deadlines that
 * #651 originally tripped. */
bool slm_gpu_eviction_dispatch_test_within_window(uint64_t now, uint64_t last);

/* Force a `gpu_consumer` toggle (`enum gpu_consumer` value) without
 * `gpu_consumer_set`'s validation (#965 toggle-matrix tests).
 *
 * `gpu_consumer_set(c, true)` returns NODEV when `slm_gpu_available()`
 * is 0, so on a build with no GPU driver no toggle can be switched on
 * through the public API. This seam stores the flag directly so tests
 * can exercise the eviction-MLP routing gate on every platform. Defined in
 * `kernel/src/gpu_consumer.c`. Out-of-range `consumer` is ignored.
 * Tests must restore the prior state before returning. */
void gpu_consumer_test_force(int consumer, bool enabled);

#ifdef __cplusplus
}
#endif

/* Run fn(arg) with g_gpu_dispatch_lock held and IRQs masked, on every
 * platform (#1365 L4, LOCKDEP UART check). keep: release like the
 * try-lock dispatch path (the LOCKDEP record waits for the next blocking
 * release). Returns fn's value, or -1 for a NULL fn. Re-entering the
 * dispatch lock from fn deadlocks. */
int slm_gpu_dispatch_lock_test_run(int (*fn)(void *), void *arg, bool keep);

/* End of a boot-test run: flush any kept LOCKDEP record and print
 * "LOCKDEP-SUMMARY: uart-under-gpu-dispatch-lock total=T reports=R".
 * Nothing without CONFIG_LOCKDEP. */
void slm_gpu_dispatch_lock_lockdep_summary(void);

#endif /* SLM_FFI_TEST_H */
