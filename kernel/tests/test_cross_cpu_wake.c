/*
 * test_cross_cpu_wake.c - Cross-CPU wake latency (#1396).
 *
 * A task blocked on another CPU is woken (msg_send -> task_unblock ->
 * scheduler_add_task_to_cpu -> smp_notify_cpu) while that CPU idles, and
 * must start well under one timer tick. With smp_notify_cpu() as SEV
 * only, a CPU idle in WFI (QEMU virt, default Pi 5 and Jetson builds)
 * did not wake until its next tick: the wake then took 0 to 10 ms,
 * spread over the tick period, so about 90% of wakes missed a 1 ms
 * bound. With SGI_RESCHED (ARM64) or the LAPIC IPI (x86-64) it is a few
 * microseconds on hardware and about 100 us under QEMU TCG.
 *
 * Method: a worker pinned to the last CPU loops on msg_recv. The test
 * task, on another CPU, waits a pseudo-random 200 us to 10.2 ms (busy,
 * so the send lands at a random phase of the worker CPU's tick and that
 * CPU is back in its idle wait), records whether the worker's CPU is
 * running its idle task and that CPU's tick count, stamps the counter
 * and sends the stamp; the worker reads the counter as soon as msg_recv
 * returns, records the difference and the tick count, and replies.
 *
 * Each send to an idle CPU is one attempt; it is slow when the wake took
 * WAKE_BOUND_US or more. A send that found the worker's CPU running
 * another task is not a wake of an idle CPU (the worker then waits for
 * that task, which no wake mechanism shortens); it is counted and
 * printed (`busy=`) but not graded.
 *
 * One `xwake` line per run (attempts, idle attempts, failures, min, p50,
 * p99, max in ns) and one `xwake-slow` line per failing attempt (its
 * latency and how many of the target's ticks passed during it: 0 means
 * the wake did not come from the target's tick) go to the console for
 * the evidence logs. TEST_REPEAT multiplies the attempts.
 *
 * Grading. Under deterministic virtual time (QEMU -icount shift=0,
 * sleep=off) no attempt may be slow: the SGI wake measures 4 us there,
 * and the SEV-only notify was slow on about 90% of attempts. Under the
 * normal `make test` QEMU (MTTCG, real time) a vCPU thread can be kept
 * off a host core for milliseconds when the host is loaded: on a loaded
 * 8-core host (load average 11 to 13) 1 to 9 of 200 attempts took 1.0
 * to 4.3 ms, 47 of the 50 slow ones in ten runs with no tick of the
 * target in between (`xwake-slow ... target_ticks_during=0`), so the
 * host, not the tick, ended them. So the run fails when more than
 * WAKE_SLOW_BUDGET_PCT of its idle attempts are slow: still nine times
 * fewer than the 89 to 94% the tick-bound wake produced per run.
 */

#include "unity.h"
#include "../include/ipc.h"
#include "../include/task.h"
#include "../include/sched.h"
#include "../include/sched_diag.h"
#include "../include/smp.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include "../include/config.h"
#include <stdint.h>
#include <stdbool.h>

#define WAKE_ATTEMPTS   200u
#define WAKE_BOUND_US   1000u          /* one tenth of the 10 ms tick */
#define WAKE_STOP       0ULL
#define WAKE_SLOW_BUDGET_PCT 10u       /* see "Grading" above */

static struct {
    struct msg_queue *req;
    struct msg_queue *rep;
    uint32_t target;
    uint64_t lat_ns[WAKE_ATTEMPTS];
    uint32_t tick_wake[WAKE_ATTEMPTS];  /* target's tick count at wake */
    volatile uint32_t n;
    volatile uint32_t done;
} xw;

static uint64_t ticks_to_ns(uint64_t ticks)
{
    uint64_t f = timer_get_frequency();
    return f ? ticks * 1000000000ULL / f : 0;
}

static void wake_worker(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t t0 = 0;
        if (msg_recv(xw.req, &t0, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
        uint64_t now = timer_get_count();
        uint32_t tk = sched_diag[xw.target].tick;
        if (t0 == WAKE_STOP) {
            break;
        }
        uint32_t i = xw.n;
        if (i < WAKE_ATTEMPTS) {
            xw.lat_ns[i] = ticks_to_ns(now - t0);
            xw.tick_wake[i] = tk;
            xw.n = i + 1;
        }
        uint64_t ack = 1;
        if (msg_send(xw.rep, &ack, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
    }
    __atomic_store_n(&xw.done, 1, __ATOMIC_RELEASE);
}

static uint32_t xorshift32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void sort_u64(uint64_t *a, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++) {
        uint64_t v = a[i];
        uint32_t j = i;
        while (j > 0 && a[j - 1] > v) {
            a[j] = a[j - 1];
            j--;
        }
        a[j] = v;
    }
}

static void test_wake_of_idle_cpu_is_well_under_a_tick(void)
{
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    uint32_t target = cpu_count - 1;
    if (target == cpu_id()) {
        target = 1;   /* not reached on today's harness (CPU 0) */
    }
    static bool idle_at_send[WAKE_ATTEMPTS];
    static uint32_t tick_send[WAKE_ATTEMPTS];
    static uint64_t idle_lat[WAKE_ATTEMPTS];

    xw.req = msg_queue_create(2, sizeof(uint64_t));
    xw.rep = msg_queue_create(2, sizeof(uint64_t));
    TEST_ASSERT_NOT_NULL(xw.req);
    TEST_ASSERT_NOT_NULL(xw.rep);
    xw.target = target;
    xw.n = 0;
    xw.done = 0;

    struct task *w = task_create_with_priority("xwake_worker", wake_worker,
                                               NULL, TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(w);
    task_set_affinity(w, target);
    scheduler_add_task_to_cpu(w, target);

    struct task *target_idle = sched_cpu_rq(target)->idle_task;
    static uint32_t seed = 0x1396u;
    bool replies_ok = true;
    for (uint32_t i = 0; i < WAKE_ATTEMPTS; i++) {
        /* Random phase against the worker CPU's tick; at least 200 us so
         * the worker has blocked and its CPU is back in WFI/WFE/HLT. */
        timer_busy_wait_us(200u + xorshift32(&seed) % 10000u);
        idle_at_send[i] = task_current_on_cpu(target) == target_idle;
        tick_send[i] = sched_diag[target].tick;
        uint64_t t0 = timer_get_count();
        if (t0 == WAKE_STOP) {
            t0 = 1;
        }
        if (msg_send(xw.req, &t0, MSG_WAIT_FOREVER) != IPC_OK) {
            replies_ok = false;
            break;
        }
        uint64_t ack = 0;
        if (msg_recv(xw.rep, &ack, 1000) != IPC_OK) {
            replies_ok = false;
            break;
        }
    }
    uint64_t stop = WAKE_STOP;
    (void)msg_send(xw.req, &stop, 1000);
    for (uint32_t ms = 0; ms < 1000 && !xw.done; ms++) {
        task_sleep_ms(1);
    }
    bool worker_done = __atomic_load_n(&xw.done, __ATOMIC_ACQUIRE) != 0;
    if (!worker_done) {
        scheduler_terminate_task(w);
        task_destroy(w);
    }

    uint32_t n = xw.n;
    uint32_t n_idle = 0, over = 0, busy_over = 0;
    const uint64_t bound_ns = (uint64_t)WAKE_BOUND_US * 1000ULL;
    for (uint32_t i = 0; i < n; i++) {
        bool slow = xw.lat_ns[i] >= bound_ns;
        if (!idle_at_send[i]) {
            busy_over += slow ? 1u : 0u;
            continue;
        }
        idle_lat[n_idle++] = xw.lat_ns[i];
        if (slow) {
            over++;
            uart_printf("  xwake-slow attempt=%lu lat_ns=%lu target_ticks_during=%lu\n",
                        (unsigned long)i, (unsigned long)xw.lat_ns[i],
                        (unsigned long)(xw.tick_wake[i] - tick_send[i]));
        }
    }
    sort_u64(idle_lat, n_idle);
    if (n_idle > 0) {
        uart_printf("  xwake cpu=%lu->%lu attempts=%lu idle=%lu busy=%lu"
                    " busy_over=%lu over_%luus=%lu min_ns=%lu p50_ns=%lu"
                    " p99_ns=%lu max_ns=%lu\n",
                    (unsigned long)cpu_id(), (unsigned long)target,
                    (unsigned long)n, (unsigned long)n_idle,
                    (unsigned long)(n - n_idle), (unsigned long)busy_over,
                    (unsigned long)WAKE_BOUND_US, (unsigned long)over,
                    (unsigned long)idle_lat[0],
                    (unsigned long)idle_lat[n_idle / 2],
                    (unsigned long)idle_lat[(n_idle * 99u) / 100u],
                    (unsigned long)idle_lat[n_idle - 1]);
    }
    if (worker_done) {
        msg_queue_destroy(xw.rep);
        msg_queue_destroy(xw.req);
    }
    /* Otherwise the reaped worker may still sit on a queue's wait list:
     * leak the two queues rather than free memory it points into. */

    TEST_ASSERT_TRUE_MESSAGE(replies_ok, "worker stopped replying");
    TEST_ASSERT_TRUE(worker_done);
    TEST_ASSERT_EQUAL_UINT32(WAKE_ATTEMPTS, n);
    /* Most sends must find the target idle, or the test measured nothing. */
    TEST_ASSERT_TRUE_MESSAGE(n_idle >= (WAKE_ATTEMPTS * 9u) / 10u,
                             "worker CPU was busy at most sends");
    TEST_ASSERT_TRUE_MESSAGE(over * 100u <= n_idle * WAKE_SLOW_BUDGET_PCT,
        "over 10% of wakes of an idle CPU took >= 1 ms (tick-bound wake, #1396)");
}

int test_suite_cross_cpu_wake(void)
{
    UnityBegin("Cross-CPU wake of an idle CPU (#1396)");
    RUN_TEST(test_wake_of_idle_cpu_is_well_under_a_tick);
    return UnityEnd();
}
