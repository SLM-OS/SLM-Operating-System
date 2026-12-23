/*
 * bench_kernel.c - Measurement core of `bench context|irq|ipc|shared`
 * (#1394). What each run measures is described in bench_kernel.h; the
 * shell front end is in shell_sys.c and the tests in
 * kernel/tests/test_bench_kernel.c.
 *
 * Until #1394 these verbs measured something other than their names:
 * `bench context` timed a schedule() call that never switched (the bench
 * task outranked the shell, so yield() picked it again), `bench irq`
 * timed yield() calls with no interrupt involved, `bench ipc` sent and
 * received on one queue from one task, and `bench shared` touched one
 * byte in 64 and counted all 64.
 */

#include "bench_kernel.h"
#include "config.h"
#include "ipc.h"
#include "pmu.h"
#include "sched.h"
#include "sched_diag.h"
#include "slm_ffi.h"        /* slm_get_time_ns */
#include "smp.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include <stddef.h>

/* ---- statistics ---- */

void bench_lat_stats_compute(uint64_t *samples, uint32_t n,
                             struct bench_lat_stats *out)
{
    *out = (struct bench_lat_stats){0};
    if (!samples || n == 0) {
        return;
    }

    /* Shell sort (Ciura gaps): n is at most BENCH_MAX_SAMPLES. */
    static const uint32_t gaps[] = {701, 301, 132, 57, 23, 10, 4, 1};
    for (size_t g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++) {
        uint32_t gap = gaps[g];
        for (uint32_t i = gap; i < n; i++) {
            uint64_t v = samples[i];
            uint32_t j = i;
            while (j >= gap && samples[j - gap] > v) {
                samples[j] = samples[j - gap];
                j -= gap;
            }
            samples[j] = v;
        }
    }

    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        sum += samples[i];
    }

    out->n = n;
    out->min_ns = samples[0];
    out->max_ns = samples[n - 1];
    out->mean_ns = sum / n;
    uint32_t i50 = n * 50 / 100, i95 = n * 95 / 100, i99 = n * 99 / 100;
    out->p50_ns = samples[i50 < n ? i50 : n - 1];
    out->p95_ns = samples[i95 < n ? i95 : n - 1];
    out->p99_ns = samples[i99 < n ? i99 : n - 1];
}

uint64_t bench_mib_per_s(uint64_t bytes, uint64_t ns)
{
    if (ns == 0) {
        return 0;
    }
    /* bytes * 1e9 overflows past ~18 GB: convert to MiB first then (the
     * dropped remainder is under 1 MiB). */
    if (bytes > UINT64_MAX / 1000000000ULL) {
        return (bytes >> 20) * 1000000000ULL / ns;
    }
    return bytes * 1000000000ULL / ns / (1024ULL * 1024ULL);
}

/* Sleep-poll until *flag is nonzero or timeout_ms passes. */
static bool wait_flag(volatile uint32_t *flag, uint32_t timeout_ms)
{
    for (uint32_t ms = 0; ms < timeout_ms; ms++) {
        if (*flag) {
            return true;
        }
        task_sleep_ms(1);
    }
    return *flag != 0;
}

static struct task *create_pinned(const char *name, task_entry_t entry,
                                  void *arg, uint32_t cpu)
{
    struct task *t = task_create_with_priority(name, entry, arg,
                                               TASK_PRIORITY_HIGH);
    if (t) {
        task_set_affinity(t, cpu);
    }
    return t;
}

/* A task that did not finish must not stay in its CPU's run queue
 * (kernel/CLAUDE.md, "Leaky tests"). Finished tasks exit on their own and
 * the scheduler reaps them. */
static void reap_unfinished(struct task *t, volatile uint32_t *done)
{
    if (t && !*done) {
        scheduler_terminate_task(t);
        task_destroy(t);
    }
}

/* ---- CPU clock ---- */

#if !defined(PLATFORM_X86_64)
#define MHZ_WINDOW_US   2000u
#define MHZ_TIMEOUT_MS  100u        /* in 1 ms sleeps, which last up to a tick */

static struct {
    volatile uint32_t active;
    volatile uint32_t done;
    volatile uint32_t mhz;
} mhz_run;

/* Both counters go on through an interrupt or another task on this CPU: the
 * cycle counter stops only while the CPU waits in idle, and this task keeps it
 * out of there. Each pair of reads has to be one moment, so IRQs are off. */
static void mhz_task(void *arg)
{
    (void)arg;
    if (pmu_is_ready()) {
        const uint64_t hz = timer_get_frequency();
        irq_flags_t f = irq_save();
        const uint64_t c0 = pmu_read_cycles();
        const uint64_t t0 = timer_get_count();
        irq_restore(f);
        timer_busy_wait_us(MHZ_WINDOW_US);
        f = irq_save();
        const uint64_t c1 = pmu_read_cycles();
        const uint64_t t1 = timer_get_count();
        irq_restore(f);
        /* An ONNX profile on this CPU resets the counter in between. */
        if (c1 > c0 && t1 > t0) {
            mhz_run.mhz = (uint32_t)((c1 - c0) * hz / (t1 - t0) / 1000000u);
        }
    }
    __atomic_store_n(&mhz_run.done, 1, __ATOMIC_RELEASE);
}

uint32_t bench_cpu_mhz(uint32_t cpu)
{
    if (!cpu_is_online(cpu) || __atomic_exchange_n(&mhz_run.active, 1, __ATOMIC_ACQ_REL)) {
        return 0;
    }
    uint32_t mhz = 0;
    mhz_run.done = 0;
    mhz_run.mhz = 0;
    struct task *t = create_pinned("cpu_mhz", mhz_task, NULL, cpu);
    if (t != NULL) {
        scheduler_add_task_to_cpu(t, cpu);
        if (wait_flag(&mhz_run.done, MHZ_TIMEOUT_MS)) {
            mhz = mhz_run.mhz;
        }
        reap_unfinished(t, &mhz_run.done);
    }
    __atomic_store_n(&mhz_run.active, 0, __ATOMIC_RELEASE);
    return mhz;
}
#else
uint32_t bench_cpu_mhz(uint32_t cpu)
{
    (void)cpu;
    return 0;
}
#endif

/* ---- context ---- */

static struct {
    volatile uint32_t active;
    volatile uint32_t target;
    volatile uint32_t count;
    volatile uint32_t stop;
    /* Stamp and owner in one word, written with one store: time_ns << 2,
     * bit 1 = valid, bit 0 = the task that stamped. 0 = nobody. */
    volatile uint64_t stamp;
    volatile uint32_t done[2];
    volatile uint32_t switches[2];   /* task->switches at exit */
    volatile uint32_t started;
    uint64_t samples[BENCH_MAX_SAMPLES];
} ctx;

static void ctx_task(void *arg)
{
    uint32_t me = (uint32_t)(uintptr_t)arg;
    struct task *self = task_current();

    /* Neither side starts timing until both are on the CPU's queue, so
     * the first sample is a switch between the two, not task start-up. */
    __atomic_fetch_add(&ctx.started, 1, __ATOMIC_ACQ_REL);
    while (ctx.started < 2 && !ctx.stop) {
        yield();
    }

    while (!ctx.stop && ctx.count < ctx.target) {
        /* Both tasks are pinned to one CPU, so masking IRQs makes the
         * bookkeeping atomic against a preempting tick switching to the
         * partner mid-update. The sample is taken only from a stamp the
         * partner wrote, and the stamp is invalidated here, so each stamp
         * is timed at most once. The stamp and its owner are one store
         * after irq_restore: a tick before it finds no valid stamp (the
         * partner records nothing), a tick after it switches to the
         * partner once (one switch plus the tick handler). Never two
         * switches as one sample. */
        irq_flags_t f = irq_save();
        uint64_t now = slm_get_time_ns();
        uint64_t w = ctx.stamp;
        if ((w & 2u) && (w & 1u) == 1u - me && ctx.count < ctx.target) {
            ctx.samples[ctx.count] = now - (w >> 2);
            ctx.count = ctx.count + 1;
        }
        ctx.stamp = 0;
        irq_restore(f);

        ctx.stamp = (slm_get_time_ns() << 2) | 2u | me;
        yield();
    }

    ctx.switches[me] = self ? (uint32_t)self->switches : 0;
    __atomic_store_n(&ctx.done[me], 1, __ATOMIC_RELEASE);
}

int bench_ctx_run(uint32_t cpu, uint32_t iters, uint32_t timeout_ms,
                  struct bench_ctx_result *out)
{
    if (!out || cpu >= cpu_count || iters == 0 || iters > BENCH_MAX_SAMPLES) {
        return BENCH_ERR_ARG;
    }
    /* A busy return leaves *out alone: the caller may share it with the
     * active run (the shell's bench_ctx_last). */
    if (__atomic_exchange_n(&ctx.active, 1, __ATOMIC_ACQ_REL)) {
        return BENCH_ERR_BUSY;
    }
    *out = (struct bench_ctx_result){ .cpu = cpu };
    if (!cpu_is_online(cpu)) {
        ctx.active = 0;
        return BENCH_ERR_OFFLINE;
    }

    ctx.target = iters;
    ctx.count = 0;
    ctx.stop = 0;
    ctx.stamp = 0;
    ctx.done[0] = ctx.done[1] = 0;
    ctx.switches[0] = ctx.switches[1] = 0;
    ctx.started = 0;

    struct task *a = create_pinned("bench_ctx_a", ctx_task, (void *)0, cpu);
    struct task *b = a ? create_pinned("bench_ctx_b", ctx_task, (void *)1, cpu)
                       : NULL;
    if (!a || !b) {
        if (a) {
            task_destroy(a);
        }
        ctx.active = 0;
        return BENCH_ERR_NOMEM;
    }

    uint32_t sw0 = sched_diag[cpu].switches;
    scheduler_add_task_to_cpu(a, cpu);
    scheduler_add_task_to_cpu(b, cpu);

    bool ok = wait_flag(&ctx.done[0], timeout_ms) &&
              wait_flag(&ctx.done[1], timeout_ms);
    if (!ok) {
        ctx.stop = 1;
        (void)wait_flag(&ctx.done[0], 100);
        (void)wait_flag(&ctx.done[1], 100);
    }
    uint32_t sw1 = sched_diag[cpu].switches;
    reap_unfinished(a, &ctx.done[0]);
    reap_unfinished(b, &ctx.done[1]);

    uint32_t n = ctx.count;
    out->samples = n;
    out->pair_switches = ctx.switches[0] + ctx.switches[1];
    out->cpu_switches = sw1 - sw0;
    bench_lat_stats_compute(ctx.samples, n, &out->lat);
    ctx.active = 0;

    if (!ok) {
        return BENCH_ERR_TIMEOUT;
    }
    /* A run in which the two tasks never alternated measured nothing. */
    if (n == 0 || out->pair_switches < n) {
        return BENCH_ERR_NOTHING;
    }
    return BENCH_OK;
}

/* ---- irq (timer tick lateness) ---- */

volatile uint32_t bench_tick_cpu = BENCH_TICK_OFF;

static struct {
    volatile uint32_t active;
    volatile uint32_t target;
    volatile uint32_t count;
    volatile uint64_t hz;
    uint64_t samples[BENCH_MAX_SAMPLES];
} tick;

void bench_tick_sample(uint64_t late_counts, uint64_t counter_hz)
{
    /* Runs in the timer IRQ on bench_tick_cpu only: single writer. */
    uint32_t n = tick.count;
    if (n >= tick.target || counter_hz == 0) {
        return;
    }
    tick.samples[n] = late_counts * 1000000000ULL / counter_hz;
    tick.hz = counter_hz;
    __atomic_store_n(&tick.count, n + 1, __ATOMIC_RELEASE);
}

int bench_irq_run(uint32_t cpu, uint32_t samples, uint32_t timeout_ms,
                  struct bench_irq_result *out)
{
    if (!out || cpu >= cpu_count || samples == 0 ||
        samples > BENCH_MAX_SAMPLES) {
        return BENCH_ERR_ARG;
    }
    *out = (struct bench_irq_result){ .cpu = cpu };
    if (__atomic_exchange_n(&tick.active, 1, __ATOMIC_ACQ_REL)) {
        return BENCH_ERR_BUSY;
    }

    tick.target = samples;
    tick.count = 0;
    tick.hz = 0;
    __atomic_store_n(&bench_tick_cpu, cpu, __ATOMIC_RELEASE);

    for (uint32_t ms = 0; ms < timeout_ms; ms++) {
        if (__atomic_load_n(&tick.count, __ATOMIC_ACQUIRE) >= samples) {
            break;
        }
        task_sleep_ms(1);
    }

    __atomic_store_n(&bench_tick_cpu, BENCH_TICK_OFF, __ATOMIC_RELEASE);
    /* A handler that read bench_tick_cpu just before the store may still
     * be writing its sample: let two tick periods pass. */
    task_sleep_ms(2 * (1000 / TIMER_HZ));

    uint32_t n = __atomic_load_n(&tick.count, __ATOMIC_ACQUIRE);
    if (n > samples) {
        n = samples;
    }
    out->samples = n;
    out->counter_hz = tick.hz;
    bench_lat_stats_compute(tick.samples, n, &out->lat);
    tick.active = 0;

    if (n == 0) {
        return BENCH_ERR_NOTHING;   /* no tick taken on that CPU */
    }
    return n < samples ? BENCH_ERR_TIMEOUT : BENCH_OK;
}

/* ---- ipc ---- */

#define IPC_STOP_MSG UINT64_MAX

static struct {
    volatile uint32_t active;
    struct msg_queue *req;
    struct msg_queue *rep;
    volatile uint32_t target;
    volatile uint32_t count;
    volatile uint32_t stop;
    volatile uint32_t b_received;
    volatile uint32_t done_a;
    volatile uint32_t done_b;
    uint64_t samples[BENCH_MAX_SAMPLES];
} ipcb;

static void ipc_task_a(void *arg)
{
    (void)arg;
    uint64_t stop = IPC_STOP_MSG;
    for (uint64_t i = 0; i < ipcb.target && !ipcb.stop; i++) {
        uint64_t reply = 0;
        uint64_t t0 = slm_get_time_ns();
        if (msg_send(ipcb.req, &i, MSG_WAIT_FOREVER) != IPC_OK ||
            msg_recv(ipcb.rep, &reply, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
        uint64_t t1 = slm_get_time_ns();
        if (ipcb.stop || reply != i) {
            break;   /* the caller unblocked us on a timeout */
        }
        ipcb.samples[ipcb.count] = t1 - t0;
        ipcb.count = ipcb.count + 1;
    }
    (void)msg_send(ipcb.req, &stop, MSG_NO_WAIT);
    __atomic_store_n(&ipcb.done_a, 1, __ATOMIC_RELEASE);
}

static void ipc_task_b(void *arg)
{
    (void)arg;
    for (;;) {
        uint64_t m = 0;
        if (msg_recv(ipcb.req, &m, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
        ipcb.b_received = ipcb.b_received + 1;
        if (m == IPC_STOP_MSG) {
            break;
        }
        if (msg_send(ipcb.rep, &m, MSG_WAIT_FOREVER) != IPC_OK) {
            break;
        }
    }
    __atomic_store_n(&ipcb.done_b, 1, __ATOMIC_RELEASE);
}

int bench_ipc_run(uint32_t cpu_a, uint32_t cpu_b, uint32_t iters,
                  uint32_t timeout_ms, struct bench_ipc_result *out)
{
    if (!out || cpu_a >= cpu_count || cpu_b >= cpu_count || iters == 0 ||
        iters > BENCH_MAX_SAMPLES) {
        return BENCH_ERR_ARG;
    }
    *out = (struct bench_ipc_result){ .cpu_a = cpu_a, .cpu_b = cpu_b,
                                      .msg_size = sizeof(uint64_t) };
    if (!cpu_is_online(cpu_a) || !cpu_is_online(cpu_b)) {
        return BENCH_ERR_OFFLINE;
    }
    if (__atomic_exchange_n(&ipcb.active, 1, __ATOMIC_ACQ_REL)) {
        return BENCH_ERR_BUSY;
    }

    ipcb.req = msg_queue_create(4, sizeof(uint64_t));
    ipcb.rep = ipcb.req ? msg_queue_create(4, sizeof(uint64_t)) : NULL;
    if (!ipcb.req || !ipcb.rep) {
        if (ipcb.req) {
            msg_queue_destroy(ipcb.req);
        }
        ipcb.active = 0;
        return BENCH_ERR_NOMEM;
    }
    ipcb.target = iters;
    ipcb.count = 0;
    ipcb.stop = 0;
    ipcb.b_received = 0;
    ipcb.done_a = ipcb.done_b = 0;

    struct task *b = create_pinned("bench_ipc_b", ipc_task_b, NULL, cpu_b);
    struct task *a = b ? create_pinned("bench_ipc_a", ipc_task_a, NULL, cpu_a)
                       : NULL;
    if (!a || !b) {
        if (b) {
            task_destroy(b);
        }
        msg_queue_destroy(ipcb.rep);
        msg_queue_destroy(ipcb.req);
        ipcb.active = 0;
        return BENCH_ERR_NOMEM;
    }
    scheduler_add_task_to_cpu(b, cpu_b);
    scheduler_add_task_to_cpu(a, cpu_a);

    bool ok = wait_flag(&ipcb.done_a, timeout_ms) &&
              wait_flag(&ipcb.done_b, timeout_ms);
    if (!ok) {
        /* Unblock whichever side is waiting: A on the reply queue, B on
         * the request queue. */
        ipcb.stop = 1;
        uint64_t stop = IPC_STOP_MSG;
        (void)msg_send(ipcb.rep, &stop, MSG_NO_WAIT);
        (void)msg_send(ipcb.req, &stop, MSG_NO_WAIT);
        (void)wait_flag(&ipcb.done_a, 100);
        (void)wait_flag(&ipcb.done_b, 100);
    }
    bool both_done = ipcb.done_a && ipcb.done_b;
    reap_unfinished(a, &ipcb.done_a);
    reap_unfinished(b, &ipcb.done_b);
    if (both_done) {
        msg_queue_destroy(ipcb.rep);
        msg_queue_destroy(ipcb.req);
    }
    /* Otherwise a reaped task may still be on a queue's wait list: leak
     * the two queues rather than free memory a waiter points into. */

    uint32_t n = ipcb.count;
    out->round_trips = n;
    out->b_received = ipcb.b_received;
    bench_lat_stats_compute(ipcb.samples, n, &out->lat);
    ipcb.active = 0;

    if (!ok) {
        return BENCH_ERR_TIMEOUT;
    }
    if (n == 0) {
        return BENCH_ERR_NOTHING;
    }
    /* Every requested round trip, and B saw each request plus the stop
     * message: anything less means A left its loop on an error or a
     * mismatched reply. */
    if (n != iters || out->b_received != iters + 1) {
        return BENCH_ERR_SHORT;
    }
    return BENCH_OK;
}

/* ---- shared buffer ---- */

int bench_shared_run(uint32_t size, uint32_t iters,
                     struct bench_shared_result *out)
{
    if (!out || size == 0 || (size % 8) != 0 || size > (1u << 20) ||
        iters == 0) {
        return BENCH_ERR_ARG;
    }
    *out = (struct bench_shared_result){ .size = size, .iters = iters };

    struct shared_buffer *buf = shared_buffer_create(size, SHM_RDWR);
    if (!buf) {
        return BENCH_ERR_NOMEM;
    }
    volatile uint64_t *p = shared_buffer_map(buf, task_current(), SHM_RDWR);
    if (!p) {
        shared_buffer_destroy(buf);
        return BENCH_ERR_NOMEM;
    }

    uint32_t words = size / 8;
    uint64_t t0 = slm_get_time_ns();
    for (uint32_t it = 0; it < iters; it++) {
        for (uint32_t w = 0; w < words; w++) {
            p[w] = (uint64_t)it + w;
        }
    }
    uint64_t t1 = slm_get_time_ns();
    uint64_t sum = 0;
    for (uint32_t it = 0; it < iters; it++) {
        for (uint32_t w = 0; w < words; w++) {
            sum += p[w];
        }
    }
    uint64_t t2 = slm_get_time_ns();

    out->bytes_written = (uint64_t)size * iters;
    out->bytes_read = (uint64_t)size * iters;
    out->write_ns = t1 - t0;
    out->read_ns = t2 - t1;
    out->checksum = sum;

    shared_buffer_unmap(buf, task_current());
    shared_buffer_destroy(buf);
    return BENCH_OK;
}
