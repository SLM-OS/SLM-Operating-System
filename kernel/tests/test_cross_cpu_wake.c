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
 * Grading (xwake_grade). Strict, no slow attempt allowed: on Pi 5 and
 * Jetson hardware, and in a test kernel built with XWAKE_STRICT=ON for
 * runs under deterministic virtual time (QEMU -icount shift=0,sleep=off;
 * `make test-sched-wake` builds and runs it). It is a build option, not a
 * kernel command-line switch: `make test-sched-wake` passes QEMU no
 * -append (since #1788 the kernel does read QEMU's DTB, so /chosen/bootargs
 * would reach it). The SGI wake measures about 2 us on hardware and 4 us
 * under icount, the SEV-only notify was slow on about 90% of attempts.
 * Under the normal `make test` QEMU (MTTCG, real time) wake latency
 * measures the host as much as the kernel: a vCPU thread is kept off a
 * host core for milliseconds when the host is busy, and then a wake can
 * also span a target tick. Per graded run (one test call), with six busy
 * loops on the 8-core build host (sched-1 S0 r2): at load average 10 to
 * 13 the idle test was up to 46.5% slow on the fixed tree and 57.5% on
 * the tree before the lost-wake fix (ping-pong up to 35.9% and 32.3%);
 * at load 6.5 to 7.7 the fixed tree was up to 10% and 6.3%. With the
 * wake reverted to the SEV-only notify every run was 88% to 100% slow
 * (30 real-time runs, quiet and loaded), and the forced pre-WFI window
 * before the lost-wake fix 100% (11 runs). So in that kernel the latency
 * tests check that every wake is delivered and fail on latency only when
 * more than WAKE_SLOW_BUDGET_PCT (75%) of the graded wakes are slow: 13
 * points under the fastest reverted run, 28.5 over the slowest run of the
 * fixed tree. It catches a wake that never ends WFI, not a rare lost one;
 * `make test-sched-wake` and hardware do that. In strict builds the
 * forced pre-WFI test also fails on any in-window wake that waited for a
 * target tick.
 *
 * A Debug kernel in real-time QEMU checks only that the ping-pong
 * finishes, not its latency (#1618). scheduler_add_task_to_cpu() prints a
 * console line there (DEBUG_PRINT) for every wake, two per round trip. The
 * median round trip took about 1.7 ms on x86-64 and 1.6 ms on ARM64, and 97%
 * to 99.6% were "slow". With only that line removed the x86-64 median was
 * 0.19 ms and up to 2.8% were slow. The idle test, one wake per attempt, is
 * graded in a Debug kernel too: on x86-64 up to 19% slow (eight runs), and
 * 89.5% to 94.5% (three runs) with the wake IPI removed.
 *
 * The tests:
 *   - test_wake_of_idle_cpu_is_well_under_a_tick: the above, CPU 0 to
 *     the last CPU after at least 200 us of quiet.
 *   - test_wake_ping_pong_between_secondaries: two tasks on CPUs 1 and
 *     2 bounce a message, both directions, so every wake lands on a CPU
 *     that has just blocked and is on its way into idle (the path of
 *     `bench ipc cross`). A round trip is two wakes.
 *   - test_wake_in_idle_pre_wfi_window (RACE_INJECT=ON kernels): forces
 *     a wake into the idle loop's stretch between yield() and its
 *     masked pre-WFI check, where an SGI taken and only counted left
 *     the CPU to WFI until its next tick (lost wake, #1396 round 2).
 *   - test_wake_in_switch_window (SWITCH_WINDOW_TEST=ON kernels): forces
 *     a wake into the switch window of a CPU going idle. On x86-64 the
 *     IPI handler must drop it there (#1236), and the idle loop halted
 *     until its next tick unless it tests the drop record (round 3).
 *   - test_tick_wake_in_own_switch_window and
 *     test_irq_wake_in_own_switch_window (SWITCH_WINDOW_TEST=ON kernels):
 *     the wake in the window is made by the CPU itself, so no reschedule
 *     interrupt is sent (#1558).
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
#include "../include/race_inject.h"
#include "../include/switch_check.h"
#include "../include/slm_ffi.h"
#if defined(PLATFORM_X86_64)
#include "../arch/x86_64/x86_smp.h"     /* smp_resched_ipi_count, _drop_count */
#endif
#include <stdint.h>
#include <stdbool.h>

#define WAKE_ATTEMPTS   200u
#define WAKE_BOUND_US   1000u          /* one tenth of the 10 ms tick */
#define WAKE_STOP       0ULL
#define WAKE_SLOW_BUDGET_PCT 75u       /* see "Grading" above */

/* Strict grading (header): hardware, or an XWAKE_STRICT=ON test kernel
 * (the icount runs). */
static bool xwake_strict(void)
{
#if defined(PLATFORM_RASPI5) || defined(PLATFORM_JETSON_ORIN_NANO) || \
    defined(XWAKE_STRICT)
    return true;
#else
    return false;
#endif
}

/* Fail the test when `over` of `graded` attempts is too many slow ones. */
static void xwake_grade(uint32_t over, uint32_t graded, const char *what)
{
    bool strict = xwake_strict();
    uart_printf("  xwake-grade %s strict=%u over=%lu graded=%lu\n", what,
                strict ? 1u : 0u, (unsigned long)over, (unsigned long)graded);
    if (strict) {
        TEST_ASSERT_TRUE_MESSAGE(over == 0,
            "a wake took >= the bound under strict grading (#1396)");
    } else {
        TEST_ASSERT_TRUE_MESSAGE(over * 100u <= graded * WAKE_SLOW_BUDGET_PCT,
            "over 3/4 of the wakes took >= the bound (tick-bound wake, #1396)");
    }
}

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
    xwake_grade(over, n_idle, "idle");
}

/* ---- Ping-pong between two secondaries ---------------------------------- */

#define PP_ROUND_TRIPS  500u           /* per direction */
#define PP_STOP         UINT64_MAX

/* Resched IPIs @cpu has dropped in its switch window (x86-64 only). */
static uint64_t xwake_irqs_dropped(uint32_t cpu)
{
#if defined(PLATFORM_X86_64)
    return smp_resched_ipi_drop_count[cpu].v;
#else
    (void)cpu;
    return 0;
#endif
}

/* What each CPU did during one round trip, for the slow ones' lines: a
 * lost wake leaves the waiting CPU halted until its own tick, so a slow
 * trip with no tick on either CPU is not one. */
struct pp_marks {
    uint32_t tick_a, tick_b;
    uint64_t drop_a, drop_b;
};

static struct {
    struct msg_queue *req;
    struct msg_queue *rep;
    uint64_t rtt_ns[PP_ROUND_TRIPS];
    struct pp_marks during[PP_ROUND_TRIPS];
    uint32_t cpu_a, cpu_b;
    volatile uint32_t n;
    volatile uint32_t done_a;
    volatile uint32_t done_b;
} pp;

static void pp_mark(struct pp_marks *m)
{
    m->tick_a = sched_diag[pp.cpu_a].tick;
    m->tick_b = sched_diag[pp.cpu_b].tick;
    m->drop_a = xwake_irqs_dropped(pp.cpu_a);
    m->drop_b = xwake_irqs_dropped(pp.cpu_b);
}

/* A: send, then block on the reply at once, so B's reply wakes a CPU
 * that has only just left A (no quiet period, unlike the test above). */
static void pp_task_a(void *arg)
{
    (void)arg;
    for (uint64_t i = 0; i < PP_ROUND_TRIPS; i++) {
        uint64_t r = 0;
        struct pp_marks m0, m1;
        pp_mark(&m0);
        uint64_t t0 = timer_get_count();
        if (msg_send(pp.req, &i, MSG_WAIT_FOREVER) != IPC_OK ||
            msg_recv(pp.rep, &r, MSG_WAIT_FOREVER) != IPC_OK || r != i) {
            break;
        }
        uint64_t t1 = timer_get_count();
        pp_mark(&m1);
        pp.rtt_ns[pp.n] = ticks_to_ns(t1 - t0);
        pp.during[pp.n] = (struct pp_marks){
            .tick_a = m1.tick_a - m0.tick_a, .tick_b = m1.tick_b - m0.tick_b,
            .drop_a = m1.drop_a - m0.drop_a, .drop_b = m1.drop_b - m0.drop_b,
        };
        pp.n = pp.n + 1;
    }
    uint64_t stop = PP_STOP;
    (void)msg_send(pp.req, &stop, MSG_NO_WAIT);
    __atomic_store_n(&pp.done_a, 1, __ATOMIC_RELEASE);
}

static void pp_task_b(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t m = 0;
        if (msg_recv(pp.req, &m, MSG_WAIT_FOREVER) != IPC_OK ||
            m == PP_STOP ||
            msg_send(pp.rep, &m, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
    }
    __atomic_store_n(&pp.done_b, 1, __ATOMIC_RELEASE);
}

/* One direction: A on cpu_a, B on cpu_b. Adds the slow round trips
 * (>= WAKE_BOUND_US) to *over and the completed ones to *done. */
static void pp_run(uint32_t cpu_a, uint32_t cpu_b, uint32_t *over_out,
                   uint32_t *done)
{
    static uint64_t sorted[PP_ROUND_TRIPS];
    pp.req = msg_queue_create(2, sizeof(uint64_t));
    pp.rep = msg_queue_create(2, sizeof(uint64_t));
    TEST_ASSERT_NOT_NULL(pp.req);
    TEST_ASSERT_NOT_NULL(pp.rep);
    pp.n = 0;
    pp.cpu_a = cpu_a;
    pp.cpu_b = cpu_b;
    pp.done_a = pp.done_b = 0;

    struct task *b = task_create_with_priority("xwake_pp_b", pp_task_b, NULL,
                                               TASK_PRIORITY_HIGH);
    struct task *a = task_create_with_priority("xwake_pp_a", pp_task_a, NULL,
                                               TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    task_set_affinity(b, cpu_b);
    task_set_affinity(a, cpu_a);
    scheduler_add_task_to_cpu(b, cpu_b);
    scheduler_add_task_to_cpu(a, cpu_a);

    /* 500 round trips take a few ms awake; 10 s covers 500 tick-bound
     * ones (10 ms each, twice) with room. */
    for (uint32_t ms = 0; ms < 10000 && !(pp.done_a && pp.done_b); ms++) {
        task_sleep_ms(1);
    }
    bool ok = __atomic_load_n(&pp.done_a, __ATOMIC_ACQUIRE) &&
              __atomic_load_n(&pp.done_b, __ATOMIC_ACQUIRE);
    if (!ok) {
        uint64_t stop = PP_STOP;
        (void)msg_send(pp.rep, &stop, MSG_NO_WAIT);
        (void)msg_send(pp.req, &stop, MSG_NO_WAIT);
        for (uint32_t ms = 0; ms < 100 && !(pp.done_a && pp.done_b); ms++) {
            task_sleep_ms(1);
        }
        if (!pp.done_a) {
            scheduler_terminate_task(a);
            task_destroy(a);
        }
        if (!pp.done_b) {
            scheduler_terminate_task(b);
            task_destroy(b);
        }
    } else {
        msg_queue_destroy(pp.rep);
        msg_queue_destroy(pp.req);
    }
    /* Not ok: a reaped task may still be on a queue's wait list, so the
     * queues are leaked rather than freed. */

    uint32_t n = pp.n;
    uint32_t over = 0;
    const uint64_t bound_ns = (uint64_t)WAKE_BOUND_US * 1000ULL;
    for (uint32_t i = 0; i < n; i++) {
        sorted[i] = pp.rtt_ns[i];
        if (pp.rtt_ns[i] >= bound_ns) {
            over++;
            const struct pp_marks *m = &pp.during[i];
            uart_printf("  xwake-pp-slow cpu=%lu<->%lu trip=%lu rtt_ns=%lu"
                        " ticks=%lu/%lu dropped_ipis=%lu/%lu\n",
                        (unsigned long)cpu_a, (unsigned long)cpu_b,
                        (unsigned long)i, (unsigned long)pp.rtt_ns[i],
                        (unsigned long)m->tick_a, (unsigned long)m->tick_b,
                        (unsigned long)m->drop_a, (unsigned long)m->drop_b);
        }
    }
    sort_u64(sorted, n);
    if (n > 0) {
        uart_printf("  xwake-pp cpu=%lu<->%lu round_trips=%lu over_%luus=%lu"
                    " min_ns=%lu p50_ns=%lu p99_ns=%lu max_ns=%lu\n",
                    (unsigned long)cpu_a, (unsigned long)cpu_b,
                    (unsigned long)n, (unsigned long)WAKE_BOUND_US,
                    (unsigned long)over, (unsigned long)sorted[0],
                    (unsigned long)sorted[n / 2],
                    (unsigned long)sorted[(n * 99u) / 100u],
                    (unsigned long)sorted[n - 1]);
    }
    TEST_ASSERT_TRUE_MESSAGE(ok, "ping-pong tasks did not finish");
    *done += n;
    *over_out += over;
    TEST_ASSERT_EQUAL_UINT32(PP_ROUND_TRIPS, n);
}

static void test_wake_ping_pong_between_secondaries(void)
{
    if (cpu_count < 3) {
        TEST_IGNORE_MESSAGE("needs CPUs 1 and 2");
    }
    uint32_t done = 0, over = 0;
    pp_run(1, 2, &over, &done);
    pp_run(2, 1, &over, &done);
#if defined(DEBUG)
    if (!xwake_strict()) {
        uart_printf("  xwake-grade ping-pong not graded (Debug build) over=%lu"
                    " graded=%lu\n", (unsigned long)over, (unsigned long)done);
        return;
    }
#endif
    /* Graded per round trip: each is two wakes of a CPU that has just
     * blocked, and one tick-bound wake makes it >= 1 ms. */
    xwake_grade(over, done, "ping-pong");
}

/* ---- Forced wake into the idle loop's pre-WFI window -------------------- */

#define PRE_WFI_ATTEMPTS   200u
#define PRE_WFI_DELAY_US   2000u   /* RI_S0_IDLE_PRE_MASK delay on the target */
#define PRE_WFI_SEND_US    1000u   /* send this long after the delay starts */
#define PRE_WFI_SGI_US     100u    /* look for the SGI this long after the send */
#define PRE_WFI_SETTLE_US  300u    /* target idle, idle_loops still, this long */
/* A wake that works runs the worker when the delay ends, about
 * PRE_WFI_DELAY_US - PRE_WFI_SEND_US after the send; slow means it did
 * not run within WAKE_BOUND_US after that. */
#define PRE_WFI_SLOW_US    (PRE_WFI_DELAY_US - PRE_WFI_SEND_US + WAKE_BOUND_US)

#if defined(CONFIG_RACE_INJECT)
/* Resched interrupts taken by @cpu so far (0 on builds that send SEV). */
static uint64_t xwake_irqs_taken(uint32_t cpu)
{
#if defined(PLATFORM_X86_64)
    return smp_resched_ipi_count[cpu].v;
#else
    return smp_resched_sgi_count[cpu].v;
#endif
}
#endif

/*
 * Each attempt arms RI_S0_IDLE_PRE_MASK for one 2 ms delay on the
 * worker's CPU (idle, worker blocked in msg_recv), waits until that CPU
 * is inside the delay (its idle loop past yield(), IRQs unmasked, before
 * the masked pre-WFI check), then sends 1 ms into it. The send is graded
 * only if the target was still inside the delay when it was made: the
 * point sits just before the loop's idle_loops++, so the target's
 * idle_loops still holding the value read at arm time means the delayed
 * pass has not finished (a pass that ran before the arm took effect
 * makes the attempt ungraded, never wrongly graded). Before arming, the
 * test waits until the target has settled: running its idle task with
 * idle_loops unchanged over PRE_WFI_SETTLE_US (in WFI). Without that the
 * arm could land while the target was still finishing the previous
 * attempt (the worker blocking, then idle's pass), and that pass ran
 * the point before the arm took effect and moved idle_loops: in the
 * first round-2 runs 162 to 179 of 200 sends per run were graded on the
 * fixed tree. `unsettled=` counts the attempts whose first look found
 * the target not yet settled; `unsettled_busy=` those where it was still
 * running a task (the worker) at that look. Under QEMU icount
 * the vCPUs run round robin in long slices and the delay is usually over
 * before this CPU looks, so this test is meant for real-time QEMU and
 * hardware. That the SGI is taken inside the delay is measured, not
 * assumed: the target's SGI count is read just before the send and
 * PRE_WFI_SGI_US after it, and `sgi_in_delay=` counts the graded
 * attempts where it had gone up while idle_loops still held the arm-time
 * value. Strict builds require that of every graded attempt. With an SGI handler that only counts, the idle loop
 * then masks, finds no switch_in_waiting and WFIs until its next tick:
 * the worker runs about 9 ms after the send. With the wake recorded for
 * the masked check, it runs when the delay ends, about 1 ms after it.
 */
static void test_wake_in_idle_pre_wfi_window(void)
{
#if !defined(CONFIG_RACE_INJECT)
    TEST_IGNORE_MESSAGE("needs a RACE_INJECT=ON test kernel");
#else
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    uint32_t target = cpu_count - 1;
    static uint32_t tick_send[PRE_WFI_ATTEMPTS];
    static bool in_window[PRE_WFI_ATTEMPTS];
    static bool sgi_seen[PRE_WFI_ATTEMPTS];
    volatile uint32_t *loops = &sched_diag[target].idle_loops;
    struct task *target_idle = sched_cpu_rq(target)->idle_task;
    uint32_t unsettled = 0, unsettled_busy = 0, settle_fail = 0;
    static uint64_t sorted[PRE_WFI_ATTEMPTS];

    xw.req = msg_queue_create(2, sizeof(uint64_t));
    xw.rep = msg_queue_create(2, sizeof(uint64_t));
    TEST_ASSERT_NOT_NULL(xw.req);
    TEST_ASSERT_NOT_NULL(xw.rep);
    xw.target = target;
    xw.n = 0;
    xw.done = 0;

    struct task *w = task_create_with_priority("xwake_prewfi", wake_worker,
                                               NULL, TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(w);
    task_set_affinity(w, target);
    scheduler_add_task_to_cpu(w, target);
    timer_busy_wait_us(1000);   /* worker reaches msg_recv and blocks */

    const uint64_t f = timer_get_frequency();
    const uint64_t send_after = (f / 1000000u) * PRE_WFI_SEND_US;
    const uint64_t entry_limit = (f / 1000u) * 50u;  /* 5 ticks */
    bool replies_ok = true;
    uint32_t sent = 0, no_entry = 0;
    for (uint32_t i = 0; i < PRE_WFI_ATTEMPTS; i++) {
        /* Settle (header comment): bounded at 50 ms. */
        bool first_look = true, settled = false;
        uint64_t t_settle = timer_get_count();
        while (timer_get_count() - t_settle < entry_limit) {
            uint32_t l0 = *loops;
            bool idle0 = task_current_on_cpu(target) == target_idle;
            timer_busy_wait_us(PRE_WFI_SETTLE_US);
            if (idle0 && task_current_on_cpu(target) == target_idle &&
                *loops == l0) {
                settled = true;
                break;
            }
            if (first_look) {
                unsettled++;
                unsettled_busy += idle0 ? 0u : 1u;
                first_look = false;
            }
        }
        settle_fail += settled ? 0u : 1u;
        uint32_t loops_arm = *loops;
        race_inject_arm(RI_S0_IDLE_PRE_MASK, PRE_WFI_DELAY_US, 1, target);
        /* The target's idle loop passes the point at its next wake-up
         * (its tick at the latest). */
        uint64_t t_arm = timer_get_count();
        while (race_inject_delays(RI_S0_IDLE_PRE_MASK) == 0 &&
               timer_get_count() - t_arm < entry_limit) {
        }
        uint64_t t_seen = timer_get_count();
        if (race_inject_delays(RI_S0_IDLE_PRE_MASK) == 0) {
            race_inject_disarm(RI_S0_IDLE_PRE_MASK);
            no_entry++;
            continue;
        }
        while (timer_get_count() - t_seen < send_after) {
        }
        tick_send[sent] = sched_diag[target].tick;
        in_window[sent] = *loops == loops_arm;
        uint64_t irqs0 = xwake_irqs_taken(target);
        uint64_t t0 = timer_get_count();
        if (t0 == WAKE_STOP) {
            t0 = 1;
        }
        if (msg_send(xw.req, &t0, MSG_WAIT_FOREVER) != IPC_OK) {
            replies_ok = false;
            break;
        }
        timer_busy_wait_us(PRE_WFI_SGI_US);
        bool taken = xwake_irqs_taken(target) != irqs0;
        /* idle_loops after the count: still the arm-time value here means
         * the count went up inside the delay. */
        smp_rmb();
        sgi_seen[sent] = taken && *loops == loops_arm;
        sent++;
        uint64_t ack = 0;
        if (msg_recv(xw.rep, &ack, 1000) != IPC_OK) {
            replies_ok = false;
            break;
        }
    }
    race_inject_disarm(RI_S0_IDLE_PRE_MASK);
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
    uint32_t graded = 0, over = 0, ticked = 0, sgi_in_delay = 0;
    const uint64_t slow_ns = (uint64_t)PRE_WFI_SLOW_US * 1000ULL;
    for (uint32_t i = 0; i < n && i < sent; i++) {
        if (!in_window[i]) {
            continue;
        }
        sorted[graded++] = xw.lat_ns[i];
        sgi_in_delay += sgi_seen[i] ? 1u : 0u;
        uint32_t during = xw.tick_wake[i] - tick_send[i];
        if (xw.lat_ns[i] >= slow_ns) {
            over++;
            ticked += during != 0 ? 1u : 0u;
            uart_printf("  xwake-prewfi-slow attempt=%lu lat_ns=%lu"
                        " target_ticks_during=%lu\n", (unsigned long)i,
                        (unsigned long)xw.lat_ns[i], (unsigned long)during);
        }
    }
    sort_u64(sorted, graded);
    uart_printf("  xwake-prewfi cpu=%lu->%lu attempts=%lu sent=%lu"
                " in_window=%lu sgi_in_delay=%lu no_entry=%lu unsettled=%lu unsettled_busy=%lu"
                " settle_fail=%lu delays=%lu over_%luus=%lu"
                " over_with_tick=%lu min_ns=%lu p50_ns=%lu max_ns=%lu\n",
                (unsigned long)cpu_id(), (unsigned long)target,
                (unsigned long)PRE_WFI_ATTEMPTS, (unsigned long)sent,
                (unsigned long)graded, (unsigned long)sgi_in_delay,
                (unsigned long)no_entry,
                (unsigned long)unsettled, (unsigned long)unsettled_busy,
                (unsigned long)settle_fail,
                (unsigned long)race_inject_delays(RI_S0_IDLE_PRE_MASK),
                (unsigned long)PRE_WFI_SLOW_US, (unsigned long)over,
                (unsigned long)ticked,
                (unsigned long)(graded ? sorted[0] : 0),
                (unsigned long)(graded ? sorted[graded / 2] : 0),
                (unsigned long)(graded ? sorted[graded - 1] : 0));
    if (worker_done) {
        msg_queue_destroy(xw.rep);
        msg_queue_destroy(xw.req);
    }

    TEST_ASSERT_TRUE_MESSAGE(replies_ok, "worker stopped replying");
    TEST_ASSERT_TRUE(worker_done);
    TEST_ASSERT_TRUE_MESSAGE(no_entry == 0,
        "target idle loop did not reach the forcing point within 50 ms");
    TEST_ASSERT_EQUAL_UINT32(sent, n);
    TEST_ASSERT_TRUE_MESSAGE(graded >= (PRE_WFI_ATTEMPTS * 9u) / 10u,
                             "most sends missed the forced window");
    xwake_grade(over, graded, "pre-wfi");
    /* The lost wake itself: the CPU took the SGI, went into WFI and woke
     * only at its next tick. Strict builds only: under real-time QEMU a
     * descheduled vCPU can also see a tick inside one wake. */
    if (xwake_strict()) {
        TEST_ASSERT_TRUE_MESSAGE(ticked == 0,
            "a forced in-window wake waited for the target's tick (lost wake, #1396)");
        TEST_ASSERT_TRUE_MESSAGE(sgi_in_delay == graded,
            "an in-window send's SGI was not taken inside the delay");
    }
#endif
}

/* ---- Forced wake into the switch window --------------------------------- */

/*
 * One worker W on the last CPU blocks in msg_recv; the SWITCH_WINDOW_TEST
 * hook holds its switch-out (queue read, idle chosen, IRQs on,
 * preempt_disabled set) until that CPU has taken one reschedule interrupt.
 * The test waits for the hold and then sends, so the wake is queued and its
 * interrupt taken inside the window, where the x86-64 handler drops it. W
 * must then run as soon as the switch to idle is over. An idle loop that
 * does not test the record halts, and W starts at that CPU's next tick.
 * W records the delay from the end of the hold and the ticks in between.
 * A tick that lands between W's BLOCKED store and its schedule() switches W
 * out from the ISR with IRQs off (`masked=`, about 1 in 3,000); that window
 * takes no interrupt, so the attempt is not graded and one more is made.
 *
 * `late` counts attempts with a delay of WAKE_BOUND_US or more and a tick
 * in between. Strict kernels allow none. Real-time QEMU can hold a vCPU
 * off the host across a tick, so there up to SW_LATE_PCT are allowed.
 */
#define SW_ATTEMPTS   1000u          /* graded */
#define SW_TRIES_MAX  (SW_ATTEMPTS + 100u)
#define SW_LATE_PCT   5u

#if defined(CONFIG_SWITCH_WINDOW_TEST)
static struct {
    struct msg_queue *req;
    uint32_t target;
    uint64_t delay_ns[SW_ATTEMPTS];
    uint32_t ticks[SW_ATTEMPTS];
    uint32_t recorded;
    uint32_t taken;
    uint32_t masked;
    volatile uint32_t n;        /* graded attempts */
    volatile uint32_t tries;
    volatile uint32_t done;
} sw;

static void sw_worker(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t m = 0;
        if (msg_recv(sw.req, &m, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
        uint64_t now = timer_get_count();
        uint32_t tk = sched_diag[sw.target].tick;
        if (m == WAKE_STOP) {
            break;
        }
        if (switch_window_ipi.masked) {
            sw.masked++;
        } else if (sw.n < SW_ATTEMPTS) {
            uint32_t i = sw.n;
            sw.delay_ns[i] = ticks_to_ns(now - switch_window_ipi.end);
            sw.ticks[i] = tk - switch_window_ipi.tick;
            sw.recorded += switch_window_ipi.recorded;
            sw.taken += switch_window_ipi.taken;
            sw.n = i + 1u;
        }
        __atomic_store_n(&sw.tries, sw.tries + 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&sw.done, 1, __ATOMIC_RELEASE);
}

/* Spin until *p == want; false after a second. */
static bool sw_wait(const volatile uint32_t *p, uint32_t want)
{
    uint64_t t0 = timer_get_count();
    while (__atomic_load_n(p, __ATOMIC_ACQUIRE) != want) {
        if (timer_get_count() - t0 > timer_get_frequency()) {
            return false;
        }
    }
    return true;
}
#endif

static void test_wake_in_switch_window(void)
{
#if !defined(CONFIG_SWITCH_WINDOW_TEST)
    TEST_IGNORE_MESSAGE("needs a SWITCH_WINDOW_TEST=ON test kernel");
#else
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    static uint64_t sorted[SW_ATTEMPTS];
    sw.req = msg_queue_create(2, sizeof(uint64_t));
    TEST_ASSERT_NOT_NULL(sw.req);
    sw.target = cpu_count - 1;
    sw.n = sw.tries = sw.done = 0;
    sw.recorded = sw.taken = sw.masked = 0;
    struct task *w = task_create_with_priority("xwake_window", sw_worker,
                                               NULL, TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(w);
    task_set_affinity(w, sw.target);

    uint32_t hold = switch_window_ipi.entered;
    switch_window_ipi_task = w;
    scheduler_add_task_to_cpu(w, sw.target);
    bool ok = true;
    for (uint32_t i = 0; i < SW_TRIES_MAX && sw.n < SW_ATTEMPTS && ok; i++) {
        uint64_t m = 1;
        hold++;
        ok = sw_wait(&switch_window_ipi.entered, hold) &&
             msg_send(sw.req, &m, MSG_NO_WAIT) == IPC_OK &&
             sw_wait(&sw.tries, i + 1u);
    }
    switch_window_ipi_task = NULL;
    uint64_t stop = WAKE_STOP;
    (void)msg_send(sw.req, &stop, 1000);
    for (uint32_t ms = 0; ms < 1000 && !sw.done; ms++) {
        task_sleep_ms(1);
    }
    bool worker_done = __atomic_load_n(&sw.done, __ATOMIC_ACQUIRE) != 0;
    if (worker_done) {
        msg_queue_destroy(sw.req);
    } else {
        scheduler_terminate_task(w);    /* and leak the queue, as above */
        task_destroy(w);
    }

    uint32_t n = sw.n, over = 0, late = 0;
    for (uint32_t i = 0; i < n; i++) {
        sorted[i] = sw.delay_ns[i];
        if (sw.delay_ns[i] < (uint64_t)WAKE_BOUND_US * 1000ULL) {
            continue;
        }
        over++;
        late += sw.ticks[i] != 0 ? 1u : 0u;
        if (over <= 10) {
            uart_printf("  xwake-window-slow attempt=%lu delay_ns=%lu"
                        " target_ticks_during=%lu\n", (unsigned long)i,
                        (unsigned long)sw.delay_ns[i],
                        (unsigned long)sw.ticks[i]);
        }
    }
    sort_u64(sorted, n);
    uart_printf("  xwake-window cpu=%lu->%lu attempts=%lu taken_in_window=%lu"
                " recorded=%lu masked=%lu over_%luus=%lu late=%lu min_ns=%lu p50_ns=%lu"
                " p99_ns=%lu max_ns=%lu\n",
                (unsigned long)cpu_id(), (unsigned long)sw.target,
                (unsigned long)n, (unsigned long)sw.taken,
                (unsigned long)sw.recorded, (unsigned long)sw.masked,
                (unsigned long)WAKE_BOUND_US,
                (unsigned long)over, (unsigned long)late,
                (unsigned long)(n ? sorted[0] : 0),
                (unsigned long)(n ? sorted[n / 2] : 0),
                (unsigned long)(n ? sorted[(n * 99u) / 100u] : 0),
                (unsigned long)(n ? sorted[n - 1] : 0));

    TEST_ASSERT_TRUE_MESSAGE(ok, "worker or window did not answer within 1 s");
    TEST_ASSERT_TRUE(worker_done);
    TEST_ASSERT_EQUAL_UINT32(SW_ATTEMPTS, n);
    TEST_ASSERT_EQUAL_UINT32(n, sw.taken);
    TEST_ASSERT_EQUAL_UINT32(n, sw.recorded);
    TEST_ASSERT_TRUE_MESSAGE(
        late <= (xwake_strict() ? 0u : SW_ATTEMPTS * SW_LATE_PCT / 100u),
        "a wake sent into the switch window waited for the tick (lost wake, #1396)");
#endif
}

/* ---- A CPU's own wake in its switch window (#1558) ---------------------- */

/*
 * A sleeper S and a helper W, both pinned to the last CPU. Each attempt:
 *  1. S sends W a message and sleeps.
 *  2. W runs and blocks on a message from the test task, held in the window
 *     until that wake's reschedule interrupt is taken there
 *     (switch_window_ipi). The idle task then finds W through its own
 *     yield(), so idle is switched out inside that yield(). This matters:
 *     idle switched out by the tick resumes just after its WFI or HLT and
 *     calls yield() before it waits again, which hides the lost wake.
 *  3. W blocks again, held in the window until S is woken there by this CPU
 *     (switch_window_self). The CPU is switching to idle and S is queued.
 *  4. S must run as soon as the switch is over. It records the delay from
 *     the end of the hold and the ticks in between.
 * Tick form: at S's deadline the hold raises this CPU's timer interrupt
 * (timer_force_tick), so the tick handler wakes S there. IRQ form: the hold
 * makes the call a device interrupt handler makes. Attempts where another
 * CPU's tick woke S first are not graded.
 * `late` and its limit are as in test_wake_in_switch_window.
 */
#define OW_ATTEMPTS   100u           /* graded */
#define OW_TRIES_MAX  1000u
#define OW_SLEEP_MS   3u             /* tick form: W is in its hold by then */

#if defined(CONFIG_SWITCH_WINDOW_TEST)
static struct {
    struct msg_queue *go;       /* S -> W */
    struct msg_queue *kick;     /* test task -> W */
    uint32_t target;
    uint64_t delay_ns[OW_ATTEMPTS];
    uint32_t ticks[OW_ATTEMPTS];
    uint32_t n;                 /* graded attempts */
    uint32_t tries;
    uint32_t masked;
    volatile uint32_t w_done;
    volatile uint32_t s_done;
} ow;

static void ow_helper(void *arg)
{
    (void)arg;
    struct task *self = task_current();
    for (;;) {
        uint64_t m = 0;
        int rc = msg_recv(ow.go, &m, MSG_WAIT_FOREVER);
        switch_window_self.task = NULL;
        if (rc != IPC_OK || m == WAKE_STOP) {
            break;
        }
        switch_window_ipi_task = self;
        rc = msg_recv(ow.kick, &m, MSG_WAIT_FOREVER);
        switch_window_ipi_task = NULL;
        if (rc != IPC_OK) {
            break;
        }
        switch_window_self.task = self;
    }
    __atomic_store_n(&ow.w_done, 1, __ATOMIC_RELEASE);
}

static void ow_sleeper(void *arg)
{
    (void)arg;
    uint64_t m = 1;
    /* IRQ form: longer than any hold. */
    const uint32_t ms = switch_window_self.irq_wake ? 100u : OW_SLEEP_MS;
    while (ow.n < OW_ATTEMPTS && ow.tries < OW_TRIES_MAX && !ow.w_done) {
        uint32_t held = switch_window_self.entered;
        if (msg_send(ow.go, &m, MSG_NO_WAIT) != IPC_OK) {
            break;
        }
        task_sleep_ms(ms);
        uint64_t now = timer_get_count();
        uint32_t tk = sched_diag[ow.target].tick;
        ow.tries++;
        if (__atomic_load_n(&switch_window_self.entered, __ATOMIC_ACQUIRE) == held) {
            continue;
        }
        ow.masked += switch_window_self.masked;
        if (switch_window_self.own) {
            ow.delay_ns[ow.n] = ticks_to_ns(now - switch_window_self.end);
            ow.ticks[ow.n] = tk - switch_window_self.tick;
            ow.n++;
        }
    }
    m = WAKE_STOP;
    (void)msg_send(ow.go, &m, 1000);
    __atomic_store_n(&ow.s_done, 1, __ATOMIC_RELEASE);
}
#endif

static void own_window_wake(uint32_t irq_wake)
{
#if !defined(CONFIG_SWITCH_WINDOW_TEST)
    (void)irq_wake;
    TEST_IGNORE_MESSAGE("needs a SWITCH_WINDOW_TEST=ON test kernel");
#else
    if (cpu_count < 2) {
        TEST_IGNORE_MESSAGE("needs 2 CPUs");
    }
    static uint64_t sorted[OW_ATTEMPTS];
    ow.go = msg_queue_create(2, sizeof(uint64_t));
    ow.kick = msg_queue_create(2, sizeof(uint64_t));
    TEST_ASSERT_NOT_NULL(ow.go);
    TEST_ASSERT_NOT_NULL(ow.kick);
    ow.target = cpu_count - 1;
    ow.n = ow.tries = ow.masked = ow.w_done = ow.s_done = 0;
    struct task *w = task_create_with_priority("own_win_w", ow_helper, NULL,
                                               TASK_PRIORITY_NORMAL);
    struct task *s = task_create_with_priority("own_win_s", ow_sleeper, NULL,
                                               TASK_PRIORITY_HIGH);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_NOT_NULL(s);
    task_set_affinity(w, ow.target);
    task_set_affinity(s, ow.target);
    switch_window_self.task = NULL;
    switch_window_self.sleeper = s;
    switch_window_self.irq_wake = irq_wake;
    uint32_t hold = switch_window_ipi.entered;
    scheduler_add_task_to_cpu(w, ow.target);
    scheduler_add_task_to_cpu(s, ow.target);

    /* Answer every first hold with the wake it waits for. */
    uint64_t t0 = timer_get_count();
    while (!(ow.s_done && ow.w_done) &&
           timer_get_count() - t0 < 60u * timer_get_frequency()) {
        uint32_t e = __atomic_load_n(&switch_window_ipi.entered, __ATOMIC_ACQUIRE);
        if (e != hold) {
            uint64_t m = 1;
            hold = e;
            (void)msg_send(ow.kick, &m, MSG_NO_WAIT);
        }
    }
    bool done = ow.s_done && ow.w_done;
    if (done) {
        msg_queue_destroy(ow.go);
        msg_queue_destroy(ow.kick);
    }                           /* else leak both: a task may still use them */

    uint32_t n = ow.n, over = 0, late = 0;
    for (uint32_t i = 0; i < n; i++) {
        sorted[i] = ow.delay_ns[i];
        if (ow.delay_ns[i] >= (uint64_t)WAKE_BOUND_US * 1000ULL) {
            over++;
            late += ow.ticks[i] != 0 ? 1u : 0u;
        }
    }
    sort_u64(sorted, n);
    uart_printf("  xwake-own %s cpu=%lu attempts=%lu tries=%lu masked=%lu"
                " over_%luus=%lu late=%lu min_ns=%lu p50_ns=%lu max_ns=%lu\n",
                irq_wake ? "irq" : "tick", (unsigned long)ow.target,
                (unsigned long)n, (unsigned long)ow.tries,
                (unsigned long)ow.masked, (unsigned long)WAKE_BOUND_US,
                (unsigned long)over, (unsigned long)late,
                (unsigned long)(n ? sorted[0] : 0),
                (unsigned long)(n ? sorted[n / 2] : 0),
                (unsigned long)(n ? sorted[n - 1] : 0));

    TEST_ASSERT_TRUE_MESSAGE(done, "the sleeper or the helper did not finish");
    TEST_ASSERT_EQUAL_UINT32(OW_ATTEMPTS, n);
    TEST_ASSERT_TRUE_MESSAGE(
        late <= (xwake_strict() ? 0u : OW_ATTEMPTS * SW_LATE_PCT / 100u),
        "a task this CPU woke in its own switch window waited for the next tick (#1558)");
#endif
}

static void test_tick_wake_in_own_switch_window(void)
{
    own_window_wake(0);
}

static void test_irq_wake_in_own_switch_window(void)
{
    own_window_wake(1);
}

/*
 * slm_task_create() must return the id of the task it created even when
 * that task has already run, exited and been reaped on another CPU. Since
 * #1396 the add wakes an idle target at once, so a short task can be gone
 * before the creator reads its id; reading `task->id` after the add then
 * returned the reaped slot's 0 (seen as `[FAIL] slm_task_create (Rust
 * entry)` in a make test on a loaded host). RACE_INJECT kernels hold the
 * creator 20 ms after the add so the task finishes first.
 */
#if defined(CONFIG_RACE_INJECT)
static volatile uint32_t spawn_ran;

static void spawn_quick_entry(void *arg)
{
    (void)arg;
    __atomic_add_fetch(&spawn_ran, 1u, __ATOMIC_RELEASE);
}
#endif

static void test_spawn_returns_id_of_finished_task(void)
{
#if !defined(CONFIG_RACE_INJECT)
    TEST_IGNORE_MESSAGE("needs a RACE_INJECT=ON test kernel");
#else
    enum { SPAWN_TRIES = 20 };
    uint32_t zero = 0, ran_first = 0;
    for (uint32_t i = 0; i < SPAWN_TRIES; i++) {
        uint32_t before = __atomic_load_n(&spawn_ran, __ATOMIC_ACQUIRE);
        race_inject_arm(RI_S0_SPAWN_AFTER_ADD, 20000u, 1u, cpu_id());
        uint32_t id = slm_task_create("xw_spawn", spawn_quick_entry, NULL);
        race_inject_disarm(RI_S0_SPAWN_AFTER_ADD);
        ran_first += (__atomic_load_n(&spawn_ran, __ATOMIC_ACQUIRE) != before) ? 1u : 0u;
        zero += (id == 0) ? 1u : 0u;
        /* Let the task finish before the next try. */
        uint64_t t0 = timer_get_count();
        while (__atomic_load_n(&spawn_ran, __ATOMIC_ACQUIRE) == before &&
               ticks_to_ns(timer_get_count() - t0) < 100000000ull) {
            yield();
        }
    }
    uart_printf("  xwake-spawn tries=%u ran_before_return=%lu returned_zero=%lu\n",
                (unsigned)SPAWN_TRIES, (unsigned long)ran_first, (unsigned long)zero);
    TEST_ASSERT_TRUE_MESSAGE(zero == 0,
        "slm_task_create returned 0 for a task that ran and exited (#1396)");
#endif
}

int test_suite_cross_cpu_wake(void)
{
    UnityBegin("Cross-CPU wake of an idle CPU (#1396)");
    RUN_TEST(test_wake_of_idle_cpu_is_well_under_a_tick);
    RUN_TEST(test_wake_ping_pong_between_secondaries);
    RUN_TEST(test_wake_in_idle_pre_wfi_window);
    RUN_TEST(test_wake_in_switch_window);
    RUN_TEST(test_tick_wake_in_own_switch_window);      /* #1558 */
    RUN_TEST(test_irq_wake_in_own_switch_window);       /* #1558 */
    RUN_TEST(test_spawn_returns_id_of_finished_task);
    return UnityEnd();
}
