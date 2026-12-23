/*
 * test_bench_kernel.c - Tests of the bench context/irq/ipc/shared
 * measurement core (#1394).
 *
 * Each verb used to measure something other than its name. These tests
 * fail if a run sees no task-to-task switch, no timer tick, no two-task
 * round trip, or counts bytes it did not touch.
 */

#include "unity.h"
#include "../include/bench_kernel.h"
#include "../include/config.h"
#include "../include/sched_diag.h"
#include "../include/smp.h"
#include <stdint.h>

static uint32_t bench_cpu(void)
{
    return cpu_count > 1 ? 1u : 0u;
}

/* ---- statistics ---- */

static void test_lat_stats_sorts_and_picks_percentiles(void)
{
    uint64_t s[10] = {90, 10, 50, 30, 70, 20, 100, 40, 80, 60};
    struct bench_lat_stats st;
    bench_lat_stats_compute(s, 10, &st);
    TEST_ASSERT_EQUAL_UINT32(10, st.n);
    TEST_ASSERT_EQUAL_UINT64(10, st.min_ns);
    TEST_ASSERT_EQUAL_UINT64(100, st.max_ns);
    TEST_ASSERT_EQUAL_UINT64(55, st.mean_ns);
    TEST_ASSERT_EQUAL_UINT64(60, st.p50_ns);    /* s[5] */
    TEST_ASSERT_EQUAL_UINT64(100, st.p95_ns);   /* s[9] */
    TEST_ASSERT_EQUAL_UINT64(100, st.p99_ns);
    for (int i = 1; i < 10; i++) {
        TEST_ASSERT_TRUE(s[i - 1] <= s[i]);
    }
}

static void test_lat_stats_sorts_a_large_reversed_set(void)
{
    static uint64_t s[BENCH_MAX_SAMPLES];
    for (uint32_t i = 0; i < BENCH_MAX_SAMPLES; i++) {
        s[i] = BENCH_MAX_SAMPLES - i;
    }
    struct bench_lat_stats st;
    bench_lat_stats_compute(s, BENCH_MAX_SAMPLES, &st);
    for (uint32_t i = 0; i < BENCH_MAX_SAMPLES; i++) {
        TEST_ASSERT_EQUAL_UINT64(i + 1, s[i]);
    }
    TEST_ASSERT_EQUAL_UINT64(BENCH_MAX_SAMPLES / 2 + 1, st.p50_ns);
}

static void test_lat_stats_empty_is_zero(void)
{
    struct bench_lat_stats st = { .n = 7, .mean_ns = 7 };
    bench_lat_stats_compute(NULL, 0, &st);
    TEST_ASSERT_EQUAL_UINT32(0, st.n);
    TEST_ASSERT_EQUAL_UINT64(0, st.mean_ns);
}

static void test_mib_per_s(void)
{
    /* 1 MiB in 1 ms = 1000 MiB/s; 0 ns gives 0, not a division fault. */
    TEST_ASSERT_EQUAL_UINT64(1000, bench_mib_per_s(1024u * 1024u, 1000000u));
    TEST_ASSERT_EQUAL_UINT64(0, bench_mib_per_s(4096, 0));
    /* Large byte counts must not overflow: 64 GiB in 1 s. */
    TEST_ASSERT_EQUAL_UINT64(65536,
        bench_mib_per_s(64ULL * 1024 * 1024 * 1024, 1000000000ULL));
}

/* ---- context ---- */

static void test_ctx_run_times_real_switches(void)
{
    struct bench_ctx_result r;
    int rc = bench_ctx_run(bench_cpu(), 200, 5000, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(200, r.samples);
    /* Every timed sample is a switch from one bench task to the other, so
     * the pair was switched in at least once per sample... */
    TEST_ASSERT_TRUE_MESSAGE(r.pair_switches >= r.samples,
                             "fewer switch-ins than timed switches");
    /* ...and the CPU's own switch_to count saw at least those. The old
     * bench (#1394) did no switch at all: this is the check it fails. */
    TEST_ASSERT_TRUE_MESSAGE(r.cpu_switches >= r.pair_switches,
                             "CPU switch_to count below the pair's");
    TEST_ASSERT_TRUE(r.lat.min_ns <= r.lat.p50_ns);
    TEST_ASSERT_TRUE(r.lat.p50_ns <= r.lat.max_ns);
    TEST_ASSERT_TRUE(r.lat.mean_ns > 0);
}

static void test_ctx_run_rejects_bad_args(void)
{
    struct bench_ctx_result r;
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_ctx_run(cpu_count, 10, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_ctx_run(0, 0, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG,
                          bench_ctx_run(0, BENCH_MAX_SAMPLES + 1, 100, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_ctx_run(0, 10, 100, NULL));
}

/* #1692: at once and with a reason, not a timeout; and usable afterwards. */
static void test_benches_refuse_cpu_that_is_not_running(void)
{
    const uint32_t cpu = cpu_last_online();
    if (cpu == 0) {
        TEST_IGNORE_MESSAGE("needs a secondary CPU");
        return;
    }
    struct bench_ctx_result c;
    struct bench_ipc_result p;
    smp_set_cpu_online(cpu, false);
    int ctx = bench_ctx_run(cpu, 10, 100, &c);
    int ipc_a = bench_ipc_run(cpu, 0, 10, 100, &p);
    int ipc_b = bench_ipc_run(0, cpu, 10, 100, &p);
    uint32_t mhz = bench_cpu_mhz(cpu);
    smp_set_cpu_online(cpu, true);
    int again = bench_ctx_run(cpu, 10, 2000, &c);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_OFFLINE, ctx);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_OFFLINE, ipc_a);
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_OFFLINE, ipc_b);
    TEST_ASSERT_EQUAL_UINT32(0, mhz);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, again);
}

/* ---- irq ---- */

static void check_irq_on(uint32_t cpu)
{
    struct bench_irq_result r;
    int rc = bench_irq_run(cpu, 10, 2000, &r);
    TEST_ASSERT_MESSAGE(rc == BENCH_OK, "no timer ticks timed");
    TEST_ASSERT_EQUAL_UINT32(10, r.samples);
    TEST_ASSERT_TRUE(r.counter_hz > 0);
    /* A tick handled a whole period late would have been merged with the
     * next one; the mean lateness is far below a period. */
    TEST_ASSERT_TRUE(r.lat.mean_ns < 1000000000ULL / TIMER_HZ);
    /* A hook moved after the deadline reload, or reading the wrong
     * counter, clamps every sample to 0: some tick must read late. */
    TEST_ASSERT_MESSAGE(r.lat.max_ns > 0, "every tick read 0 ns late");
    TEST_ASSERT_EQUAL_HEX32(BENCH_TICK_OFF, bench_tick_cpu);
}

static void test_irq_run_times_ticks_on_cpu0(void)
{
    check_irq_on(0);
}

static void test_irq_run_times_ticks_on_last_cpu(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("one CPU");
    }
    check_irq_on(cpu_count - 1);
}

static void test_irq_run_rejects_bad_args(void)
{
    struct bench_irq_result r;
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_irq_run(0, 0, 10, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_irq_run(cpu_count, 1, 10, &r));
}

/* ---- ipc ---- */

static void test_ipc_same_cpu_round_trips(void)
{
    struct bench_ipc_result r;
    uint32_t c = bench_cpu();
    int rc = bench_ipc_run(c, c, 50, 5000, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(50, r.round_trips);
    /* B received every request and the stop message: two tasks took
     * part, not one task talking to itself. */
    TEST_ASSERT_EQUAL_UINT32(51, r.b_received);
    TEST_ASSERT_TRUE(r.lat.mean_ns > 0);
}

static void test_ipc_cross_cpu_round_trips(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs 3 CPUs");
    }
    struct bench_ipc_result r;
    int rc = bench_ipc_run(1, 2, 10, 5000, &r);
    TEST_ASSERT_EQUAL_INT(BENCH_OK, rc);
    TEST_ASSERT_EQUAL_UINT32(10, r.round_trips);
    TEST_ASSERT_EQUAL_UINT32(11, r.b_received);
}

/* ---- CPU clock ---- */

/* On the CPU asked for, against QEMU's cycle counter, which counts 1 GHz. */
static void test_cpu_mhz_is_measured_on_each_cpu(void)
{
#if defined(PLATFORM_X86_64)
    TEST_ASSERT_EQUAL_UINT32(0u, bench_cpu_mhz(0));
#else
    for (uint32_t c = 0; c < cpu_count; c++) {
        const uint32_t switches = sched_diag[c].switches;
        const uint32_t mhz = bench_cpu_mhz(c);
        TEST_ASSERT_TRUE_MESSAGE(mhz != 0u, "not measured");
        TEST_ASSERT_TRUE(sched_diag[c].switches != switches);
#if defined(PLATFORM_QEMU_VIRT)
        TEST_ASSERT_TRUE_MESSAGE(mhz >= 900u && mhz <= 1100u, "not 1 GHz");
#endif
    }
#endif
    TEST_ASSERT_EQUAL_UINT32(0u, bench_cpu_mhz(cpu_count));
}

/* ---- shared ---- */

static void test_shared_counts_every_byte_touched(void)
{
    struct bench_shared_result r;
    const uint32_t size = 4096, iters = 3, words = size / 8;
    TEST_ASSERT_EQUAL_INT(BENCH_OK, bench_shared_run(size, iters, &r));
    TEST_ASSERT_EQUAL_UINT64((uint64_t)size * iters, r.bytes_written);
    TEST_ASSERT_EQUAL_UINT64((uint64_t)size * iters, r.bytes_read);
    /* The last pass wrote it + w to word w (it = iters - 1); every read
     * pass sums all words, so the checksum proves every word was read. */
    uint64_t pass = 0;
    for (uint32_t w = 0; w < words; w++) {
        pass += (uint64_t)(iters - 1) + w;
    }
    TEST_ASSERT_EQUAL_UINT64(pass * iters, r.checksum);
}

static void test_shared_rejects_bad_sizes(void)
{
    struct bench_shared_result r;
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_shared_run(4095, 1, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_shared_run(0, 1, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG, bench_shared_run(4096, 0, &r));
    TEST_ASSERT_EQUAL_INT(BENCH_ERR_ARG,
                          bench_shared_run((1u << 20) + 8, 1, &r));
}

int test_suite_bench_kernel(void)
{
    UnityBegin("Kernel bench measurement core (#1394)");

    RUN_TEST(test_lat_stats_sorts_and_picks_percentiles);
    RUN_TEST(test_lat_stats_sorts_a_large_reversed_set);
    RUN_TEST(test_lat_stats_empty_is_zero);
    RUN_TEST(test_mib_per_s);

    RUN_TEST(test_ctx_run_times_real_switches);
    RUN_TEST(test_ctx_run_rejects_bad_args);
    RUN_TEST(test_benches_refuse_cpu_that_is_not_running);

    RUN_TEST(test_irq_run_times_ticks_on_cpu0);
    RUN_TEST(test_irq_run_times_ticks_on_last_cpu);
    RUN_TEST(test_irq_run_rejects_bad_args);

    RUN_TEST(test_ipc_same_cpu_round_trips);
    RUN_TEST(test_ipc_cross_cpu_round_trips);

    RUN_TEST(test_cpu_mhz_is_measured_on_each_cpu);

    RUN_TEST(test_shared_counts_every_byte_touched);
    RUN_TEST(test_shared_rejects_bad_sizes);

    return UnityEnd();
}
