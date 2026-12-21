/*
 * test_input_wait.c - a shell reader with no input lets its CPU idle (#1543)
 *
 * The Jetson console and every open telnet session polled for input with a
 * bare yield(), so CPU 0 never reached its idle loop's WFI. Both now pause
 * through input_wait_pause() (input_wait.h). Each test here runs a reader in
 * its own task, on CPU 1 where there is one, and plays the other side:
 *
 *   - a console-shaped reader, the loop of uart_getc() in uart_tegra.c with a
 *     variable in place of the mailbox (that driver is not in a QEMU image);
 *   - the real tcp_read_buf(), on a session without a pcb.
 *
 * The bounds on schedule() and idle passes are counts, not times, so a slow
 * host does not change them.
 */

#include "unity.h"
#include "test_harness.h"

#if defined(ENABLE_BOOT_TESTS)

#include "test_wait.h"
#include "input_wait.h"
#include "sched.h"
#include "sched_diag.h"
#include "smp.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#if defined(ENABLE_NETWORKING)
#include "shell_io_tcp.h"
#endif
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* A bare yield() loop makes tens of thousands of schedule() calls in the
 * window (the failing run prints the count). A sleeping reader wakes at most
 * once per INPUT_WAIT_SLEEP_MS, with a few calls per wake. */
#define QUIET_MS             500u
#define QUIET_SCHEDULE_MAX   2000u
#define QUIET_IDLE_MIN       5u

#define SESSION_ID           0x1543u

/* ---- The decision ---- */

static void test_input_wait_grace_decision(void)
{
    const uint64_t f = 1000000u;    /* 1 count per us */

    TEST_ASSERT_TRUE(input_wait_in_grace(500u, 500u, f, 20u));
    TEST_ASSERT_TRUE(input_wait_in_grace(500u + 19999u, 500u, f, 20u));
    TEST_ASSERT_FALSE(input_wait_in_grace(500u + 20000u, 500u, f, 20u));
    /* A session quiet for a year: no overflow back into the grace. */
    TEST_ASSERT_FALSE(input_wait_in_grace(31536000ull * 3000000000ull, 0u,
                                          3000000000ull, 20u));
    /* The counter wraps during the wait. */
    TEST_ASSERT_TRUE(input_wait_in_grace(9999u, UINT64_MAX - 9999u, f, 20u));
    TEST_ASSERT_FALSE(input_wait_in_grace(10000u, UINT64_MAX - 9999u, f, 20u));
    /* No grace: sleep at once. */
    TEST_ASSERT_FALSE(input_wait_in_grace(500u, 500u, f, 0u));
    /* Timer not set up: a sleep would return at once, so yield. */
    TEST_ASSERT_TRUE(input_wait_in_grace(UINT64_MAX, 0u, 0u, 20u));

    /* What the latency bound in input_wait.h rests on. */
    TEST_ASSERT_TRUE(INPUT_WAIT_SLEEP_MS > 0u);
    TEST_ASSERT_TRUE(INPUT_WAIT_SLEEP_MS < TIME_SLICE_MS);
    TEST_ASSERT_TRUE(INPUT_WAIT_GRACE_MS > TIME_SLICE_MS);
}

/* ---- The reader under test ---- */

static struct {
    struct shell_io *io;            /* NULL: the console-shaped reader */
    uint32_t want;                  /* bytes to read, then exit */
    volatile uint32_t mbox;         /* console: 0 empty, else the byte */
    volatile uint32_t got;
    volatile bool started;
    volatile bool done;
    volatile int rc;                /* last read_buf result */
    volatile uint8_t mark_after;    /* input_wait after the last read */
    char buf[512];
    struct task *task;
    uint32_t generation;
} rd;

/* uart_getc() of uart_tegra.c, with rd.mbox for the mailbox. */
static int console_read(void)
{
    struct input_wait wait = INPUT_WAIT_INIT;
    uint8_t prev = task_input_wait_begin();
    uint32_t v;
    for (;;) {
        v = __atomic_load_n(&rd.mbox, __ATOMIC_ACQUIRE);
        if (v != 0u) {
            break;
        }
        input_wait_pause(&wait);
    }
    __atomic_store_n(&rd.mbox, 0u, __ATOMIC_RELEASE);
    task_input_wait_end(prev);
    return (int)v;
}

static void reader_entry(void *arg)
{
    (void)arg;
    rd.started = true;
    while (rd.got < rd.want) {
        int n = 1;
#if defined(ENABLE_NETWORKING)
        if (rd.io != NULL) {
            n = rd.io->read_buf(rd.io, &rd.buf[rd.got], (int)(rd.want - rd.got));
        } else
#endif
        {
            rd.buf[rd.got] = (char)console_read();
        }
        rd.mark_after = task_current()->input_wait;
        rd.rc = n;
        if (n < 0) {
            break;
        }
        __atomic_store_n(&rd.got, rd.got + (uint32_t)n, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&rd.done, true, __ATOMIC_RELEASE);
}

static uint32_t reader_cpu(void)
{
    return cpu_count > 1u ? 1u : 0u;
}

static void start_reader(uint32_t want)
{
    rd.want = want;
    rd.mbox = 0;
    rd.got = 0;
    rd.started = false;
    rd.done = false;
    rd.rc = 0;
    rd.mark_after = 0xFF;
    memset(rd.buf, 0, sizeof(rd.buf));
    rd.task = task_create("input_wait", reader_entry, NULL);
    TEST_ASSERT_NOT_NULL(rd.task);
    rd.generation = rd.task->generation;
    task_set_affinity(rd.task, reader_cpu());
    scheduler_add_task(rd.task);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("reader started", &rd.started,
                                            TEST_WAIT_S(3)) >= 0,
                             "the reader did not start");
}

/* Also run before each test: a failed assert leaves its test early. */
static void drop_reader(void)
{
    if (rd.task != NULL && !rd.done && rd.task->generation == rd.generation) {
        (void)task_kill(rd.task, rd.generation);
    }
    rd.task = NULL;
#if defined(ENABLE_NETWORKING)
    if (rd.io != NULL) {
        shell_io_tcp_test_free(rd.io);
    }
#endif
    rd.io = NULL;
}

static bool reader_has(void *ctx)
{
    return __atomic_load_n(&rd.got, __ATOMIC_ACQUIRE) >= *(const uint32_t *)ctx;
}

static bool reader_asleep(void *ctx)
{
    (void)ctx;
    return __atomic_load_n(&rd.task->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED;
}

/* ---- Quiet: the CPU idles ---- */

static void expect_quiet_reader_idles(const char *what)
{
    const uint32_t cpu = reader_cpu();

    task_sleep_ms(INPUT_WAIT_GRACE_MS * 5u);        /* past the grace */
    uint32_t s0 = sched_diag[cpu].schedule;
    uint32_t i0 = sched_diag[cpu].idle_loops;
    task_sleep_ms(QUIET_MS);
    uint32_t sched = sched_diag[cpu].schedule - s0;
    uint32_t idle = sched_diag[cpu].idle_loops - i0;

    uart_printf("  %s: %u schedule() calls, %u idle passes in %u ms on CPU %u\n",
                what, (unsigned)sched, (unsigned)idle, (unsigned)QUIET_MS,
                (unsigned)cpu);
    TEST_ASSERT_FALSE(rd.done);
    /* Still marked as waiting for input (#1047), asleep or not. */
    TEST_ASSERT_EQUAL_UINT8(1, rd.task->input_wait);
    TEST_ASSERT_TRUE_MESSAGE(sched <= QUIET_SCHEDULE_MAX,
                             "a reader with no input keeps calling schedule()");
    TEST_ASSERT_TRUE_MESSAGE(idle >= QUIET_IDLE_MIN,
                             "a reader with no input keeps its CPU from idling");
}

static void test_quiet_console_reader_idles(void)
{
    drop_reader();
    start_reader(1u);
    expect_quiet_reader_idles("console reader");

    __atomic_store_n(&rd.mbox, (uint32_t)'k', __ATOMIC_RELEASE);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("console byte", &rd.done,
                                            TEST_WAIT_S(3)) >= 0,
                             "the byte did not end the wait");
    TEST_ASSERT_EQUAL_INT('k', rd.buf[0]);
    TEST_ASSERT_EQUAL_UINT8(0, rd.mark_after);
    drop_reader();
}

#if defined(ENABLE_NETWORKING)

static void open_session(void)
{
    drop_reader();
    rd.io = shell_io_tcp_test_open(SESSION_ID);
    TEST_ASSERT_NOT_NULL(rd.io);
}

static void test_quiet_telnet_reader_idles(void)
{
    open_session();
    start_reader(1u);
    expect_quiet_reader_idles("telnet reader");

    shell_io_tcp_test_rx(rd.io, "k", 1u);
    TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("telnet byte", &rd.done,
                                            TEST_WAIT_S(3)) >= 0,
                             "the byte did not end the wait");
    TEST_ASSERT_EQUAL_INT('k', rd.buf[0]);
    TEST_ASSERT_EQUAL_UINT8(0, rd.mark_after);
    drop_reader();
}

/* ---- Data after a quiet spell: in order, within a tick or two ---- */

static void test_telnet_data_after_quiet(void)
{
    enum { ROUNDS = 8, PER_ROUND = 5 };
    static const char src[] = "abcdefghijklmnopqrstuvwxyz0123456789ABCD";
    _Static_assert(sizeof(src) - 1u == ROUNDS * PER_ROUND, "pattern length");
    long long best = -1;
    long long worst = 0;

    open_session();
    start_reader(ROUNDS * PER_ROUND);
    for (uint32_t r = 0; r < ROUNDS; r++) {
        task_sleep_ms(INPUT_WAIT_GRACE_MS * 3u);
        uint32_t upto = (r + 1u) * PER_ROUND;
        shell_io_tcp_test_rx(rd.io, &src[r * PER_ROUND], PER_ROUND);
        long long us = test_wait_until("telnet data after quiet", reader_has,
                                       &upto, TEST_WAIT_S(3));
        TEST_ASSERT_TRUE_MESSAGE(us >= 0, "data did not reach a quiet reader");
        if (best < 0 || us < best) {
            best = us;
        }
        if (us > worst) {
            worst = us;
        }
    }
    uart_printf("  telnet data after quiet: %lld to %lld us\n", best, worst);
    TEST_ASSERT_EQUAL_INT(0, memcmp(rd.buf, src, sizeof(src) - 1u));
    /* The best of the rounds: a loaded host can delay any one of them. */
    TEST_ASSERT_TRUE_MESSAGE(best <= 3 * (long long)TIME_SLICE_MS * 1000,
                             "a quiet reader sleeps longer than a tick or two");
    drop_reader();
}

/* ---- #597: short waits do not sleep ---- */

/* Each byte is sent once the reader has taken the one before, so the reader
 * meets an empty ring every time. A reader that sleeps in those waits needs
 * at least INPUT_WAIT_SLEEP_MS per byte: 2.4 s here. */
static void test_telnet_short_waits_do_not_sleep(void)
{
    enum { BYTES = 300 };
    open_session();
    start_reader(BYTES);
    uint64_t t0 = timer_get_count();
    for (uint32_t i = 0; i < BYTES; i++) {
        char c = (char)('!' + (i % 90u));
        uint32_t upto = i + 1u;
        shell_io_tcp_test_rx(rd.io, &c, 1u);
        TEST_ASSERT_TRUE(test_wait_until("telnet byte in a burst", reader_has,
                                         &upto, TEST_WAIT_S(3)) >= 0);
    }
    long long us = test_wait_us_between(t0, timer_get_count());
    uart_printf("  telnet burst: %u one-byte waits in %lld us\n",
                (unsigned)BYTES, us);
    for (uint32_t i = 0; i < BYTES; i++) {
        TEST_ASSERT_EQUAL_INT('!' + (int)(i % 90u), rd.buf[i]);
    }
    TEST_ASSERT_TRUE_MESSAGE(us < (long long)BYTES * INPUT_WAIT_SLEEP_MS * 1000 / 2,
                             "a reader sleeps in the short waits of an upload (#597)");
    drop_reader();
}

/* ---- Close, kick and kill while the reader sleeps ---- */

static void wait_asleep(void)
{
    TEST_ASSERT_TRUE_MESSAGE(test_wait_until("reader asleep", reader_asleep,
                                             NULL, TEST_WAIT_S(3)) >= 0,
                             "a reader with no input never sleeps");
}

static void test_telnet_close_ends_the_wait(void)
{
    for (int kick = 0; kick <= 1; kick++) {
        open_session();
        start_reader(4u);
        wait_asleep();
        if (kick) {
            TEST_ASSERT_TRUE(shell_io_tcp_kick(SESSION_ID));
        } else {
            /* Bytes that came before the FIN are still delivered. */
            shell_io_tcp_test_rx(rd.io, "ab", 2u);
            shell_io_tcp_test_close(rd.io);
        }
        TEST_ASSERT_TRUE_MESSAGE(test_wait_flag("reader ended", &rd.done,
                                                TEST_WAIT_S(3)) >= 0,
                                 "a closed session left its reader waiting");
        TEST_ASSERT_EQUAL_INT(-1, rd.rc);
        TEST_ASSERT_EQUAL_UINT32(kick ? 0u : 2u, rd.got);
        TEST_ASSERT_EQUAL_UINT8(0, rd.mark_after);
        drop_reader();
    }
}

static void test_telnet_kill_during_the_wait(void)
{
    open_session();
    start_reader(4u);
    wait_asleep();
    TEST_ASSERT_EQUAL_INT(TASK_KILL_OK, task_kill(rd.task, rd.generation));
    TEST_ASSERT_FALSE(rd.done);

    /* The session holds nothing of the dead reader: bytes arrive as before
     * and another task reads them. */
    shell_io_tcp_test_rx(rd.io, "wxyz", 4u);
    start_reader(4u);
    TEST_ASSERT_TRUE(test_wait_flag("second reader", &rd.done, TEST_WAIT_S(3)) >= 0);
    TEST_ASSERT_EQUAL_INT(0, memcmp(rd.buf, "wxyz", 4u));
    drop_reader();
}

#endif /* ENABLE_NETWORKING */

/* ---- The counter that shows it ---- */

/* scheduler_start() stored a debug marker (0xAAAA) in idle_loops, so `cpu`
 * showed 43690 idle passes for a CPU that had made none. */
static void test_idle_loops_starts_at_zero(void)
{
    uint32_t seen = 0;
    for (uint32_t c = 0; c < cpu_count; c++) {
        if (sched_start_seen[c].switched != 0) {
            seen++;
            TEST_ASSERT_EQUAL_UINT32(0, sched_start_seen[c].idle_loops);
        }
    }
    TEST_ASSERT_TRUE(seen > 0);
}

int test_suite_input_wait(void)
{
    UnityBegin("Shell input wait (#1543)");

    RUN_TEST(test_idle_loops_starts_at_zero);
    RUN_TEST(test_input_wait_grace_decision);
    RUN_TEST(test_quiet_console_reader_idles);
#if defined(ENABLE_NETWORKING)
    RUN_TEST(test_quiet_telnet_reader_idles);
    RUN_TEST(test_telnet_data_after_quiet);
    RUN_TEST(test_telnet_short_waits_do_not_sleep);
    RUN_TEST(test_telnet_close_ends_the_wait);
    RUN_TEST(test_telnet_kill_during_the_wait);
#endif
    drop_reader();
    return (int)UnityEnd();
}

#endif /* ENABLE_BOOT_TESTS */
