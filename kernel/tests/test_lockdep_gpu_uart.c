/*
 * test_lockdep_gpu_uart.c - LOCKDEP: UART output under g_gpu_dispatch_lock
 * (#1365 L4, kernel/include/lockdep_gpu_uart.h).
 *
 * slm_gpu_dispatch_lock_test_run takes the real g_gpu_dispatch_lock (with
 * IRQs masked, through the same dispatch_lock_take/_release a dispatch
 * uses) on every platform and runs a callback under it. The callbacks
 * here print on purpose; the static check does not follow the seam's
 * function pointer, so they are not allowlisted.
 *
 * With CONFIG_LOCKDEP (test kernels by default):
 *   - a hold without prints adds nothing and prints no report; this is
 *     also the test that fails if a print is added to the lock's own
 *     take/release path;
 *   - prints under the lock are counted, and one report line with the
 *     first print's site and text comes out after the release;
 *   - prints outside the lock are not counted;
 *   - the try-lock release keeps the record for the next blocking
 *     release, which reports the counts added up.
 * Without it (make test LOCKDEP=OFF) the seam still runs the callback and
 * nothing is counted.
 */

#include "unity.h"
#include "../include/lockdep_gpu_uart.h"
#include "../include/slm_ffi_test.h"
#include "../include/kprintf.h"
#include "../include/smp.h"
#include "../include/string.h"

#include <stdbool.h>
#include <stdint.h>

static int g_cb_runs;

static int quiet_cb(void *arg)
{
    (void)arg;
    g_cb_runs++;
    return 7;
}

/* Two prints under the lock: the first one is the recorded site.
 * Deliberate: these lines go out under the real g_gpu_dispatch_lock with
 * IRQs masked (a few ms each at 115200 baud on hardware). That is what
 * the check has to see, so don't move them out of the callback. */
static int seed_print_cb(void *arg)
{
    (void)arg;
    g_cb_runs++;
    uart_printf("lockdep-seed: uart_printf under g_gpu_dispatch_lock (expected)\n");
    uart_puts("lockdep-seed: uart_puts under g_gpu_dispatch_lock (expected)\n");
    return 0;
}

static void test_seam_runs_callback(void)
{
    g_cb_runs = 0;
    TEST_ASSERT_EQUAL_INT(7, slm_gpu_dispatch_lock_test_run(quiet_cb, NULL, false));
    TEST_ASSERT_EQUAL_INT(7, slm_gpu_dispatch_lock_test_run(quiet_cb, NULL, true));
    TEST_ASSERT_EQUAL_INT(2, g_cb_runs);
    TEST_ASSERT_EQUAL_INT(-1, slm_gpu_dispatch_lock_test_run(NULL, NULL, false));
}

#ifdef CONFIG_LOCKDEP

static void test_quiet_hold_reports_nothing(void)
{
    uint32_t total = lockdep_gpu_uart_total();
    uint32_t reports = lockdep_gpu_uart_reports();
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL_INT(7, slm_gpu_dispatch_lock_test_run(quiet_cb, NULL, false));
    }
    TEST_ASSERT_EQUAL_UINT32(total, lockdep_gpu_uart_total());
    TEST_ASSERT_EQUAL_UINT32(reports, lockdep_gpu_uart_reports());
}

static void test_print_under_lock_is_reported_after_release(void)
{
    uint32_t total = lockdep_gpu_uart_total();
    uint32_t reports = lockdep_gpu_uart_reports();
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_lock_test_run(seed_print_cb, NULL, false));
    TEST_ASSERT_EQUAL_UINT32(total + 2u, lockdep_gpu_uart_total());
    TEST_ASSERT_EQUAL_UINT32(reports + 1u, lockdep_gpu_uart_reports());

    struct lockdep_gpu_uart_report r;
    TEST_ASSERT_TRUE(lockdep_gpu_uart_last(&r));
    TEST_ASSERT_EQUAL_UINT32(2u, r.prints);
    TEST_ASSERT_EQUAL_UINT32(total + 2u, r.total);
    TEST_ASSERT_EQUAL_UINT32(cpu_id(), r.cpu);
    TEST_ASSERT_EQUAL_INT(0, strncmp(r.text, "lockdep-seed: uart_printf under", 31));
    /* The site is the uart_printf call's return address in seed_print_cb. */
    TEST_ASSERT_TRUE(r.site > (uintptr_t)seed_print_cb);
    TEST_ASSERT_TRUE(r.site < (uintptr_t)seed_print_cb + 256u);
}

static void test_print_outside_lock_is_not_counted(void)
{
    uint32_t total = lockdep_gpu_uart_total();
    uint32_t reports = lockdep_gpu_uart_reports();
    uart_printf("lockdep-seed: print with the lock free (not counted)\n");
    uart_puts("lockdep-seed: puts with the lock free (not counted)\n");
    TEST_ASSERT_EQUAL_UINT32(total, lockdep_gpu_uart_total());
    TEST_ASSERT_EQUAL_UINT32(reports, lockdep_gpu_uart_reports());
}

static void test_try_lock_release_defers_to_next_release(void)
{
    uint32_t total = lockdep_gpu_uart_total();
    uint32_t reports = lockdep_gpu_uart_reports();
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_lock_test_run(seed_print_cb, NULL, true));
    TEST_ASSERT_EQUAL_UINT32(total + 2u, lockdep_gpu_uart_total());
    TEST_ASSERT_EQUAL_UINT32(reports, lockdep_gpu_uart_reports());   /* kept */
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_lock_test_run(seed_print_cb, NULL, true));
    TEST_ASSERT_EQUAL_UINT32(reports, lockdep_gpu_uart_reports());
    /* The next blocking release reports both try-lock holds at once. */
    TEST_ASSERT_EQUAL_INT(7, slm_gpu_dispatch_lock_test_run(quiet_cb, NULL, false));
    TEST_ASSERT_EQUAL_UINT32(reports + 1u, lockdep_gpu_uart_reports());
    struct lockdep_gpu_uart_report r;
    TEST_ASSERT_TRUE(lockdep_gpu_uart_last(&r));
    TEST_ASSERT_EQUAL_UINT32(4u, r.prints);
    TEST_ASSERT_EQUAL_UINT32(total + 4u, r.total);
}

#else /* !CONFIG_LOCKDEP */

static void test_lockdep_off_counts_nothing(void)
{
    TEST_ASSERT_EQUAL_INT(0, slm_gpu_dispatch_lock_test_run(seed_print_cb, NULL, false));
    TEST_ASSERT_EQUAL_UINT32(0u, lockdep_gpu_uart_total());
    TEST_ASSERT_EQUAL_UINT32(0u, lockdep_gpu_uart_reports());
    struct lockdep_gpu_uart_report r;
    TEST_ASSERT_FALSE(lockdep_gpu_uart_last(&r));
}

#endif /* CONFIG_LOCKDEP */

int test_suite_lockdep_gpu_uart(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_seam_runs_callback);
#ifdef CONFIG_LOCKDEP
    uart_printf("[lockdep] CONFIG_LOCKDEP=1: UART-under-g_gpu_dispatch_lock check on\n");
    RUN_TEST(test_quiet_hold_reports_nothing);
    RUN_TEST(test_print_under_lock_is_reported_after_release);
    RUN_TEST(test_print_outside_lock_is_not_counted);
    RUN_TEST(test_try_lock_release_defers_to_next_release);
#else
    uart_printf("[lockdep] CONFIG_LOCKDEP off: UART-under-g_gpu_dispatch_lock check compiled out\n");
    RUN_TEST(test_lockdep_off_counts_nothing);
#endif
    return UNITY_END();
}
