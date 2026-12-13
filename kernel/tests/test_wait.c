/*
 * test_wait.c - wall-clock bounded waits for kernel tests (see test_wait.h)
 */

#include "test_wait.h"
#include "../include/sched.h"
#include "../include/task.h"
#include "../include/timer.h"
#include "../include/uart.h"
#include "../include/smp.h"
#include "../include/config.h"
#include "../include/sched_diag.h"

/* Re-poll marks after a timeout, in microseconds after the bound. */
#define TEST_WAIT_REPOLL_N 4
static const long long repoll_marks_us[TEST_WAIT_REPOLL_N] = {
    1000, 10000, 100000, 1000000
};

long long test_wait_us_between(uint64_t a, uint64_t b)
{
    uint64_t f = timer_get_frequency();
    if (f == 0 || b < a) {
        return 0;
    }
    return (long long)((b - a) * 1000000ull / f);
}

static uint64_t ticks_for_us(uint64_t us)
{
    uint64_t f = timer_get_frequency();
    /* Round up so a bound is never shorter than asked. */
    return (us * f + 999999ull) / 1000000ull;
}

/* After a timeout: yield for 1 s, recording the condition (and value) at
 * each mark and when the condition first held. Then log one line. */
static void repoll_and_log(const char *what, test_wait_cond_t cond,
                           test_wait_val_t val, void *ctx,
                           uint64_t t_bound, uint64_t timeout_us)
{
    int held[TEST_WAIT_REPOLL_N];
    long long v_at[TEST_WAIT_REPOLL_N];
    long long v_bound = val ? val(ctx) : 0;
    long long first_true_us = -1;
    int next = 0;

    for (;;) {
        long long dt = test_wait_us_between(t_bound, timer_get_count());
        bool c = cond(ctx);
        if (c && first_true_us < 0) {
            first_true_us = dt;
        }
        while (next < TEST_WAIT_REPOLL_N && dt >= repoll_marks_us[next]) {
            held[next] = c ? 1 : 0;
            v_at[next] = val ? val(ctx) : 0;
            next++;
        }
        if (next >= TEST_WAIT_REPOLL_N) {
            break;
        }
        yield();
    }

    uart_printf("[test_wait] %s: TIMEOUT after %llu us; after the bound "
                "+1ms=%d +10ms=%d +100ms=%d +1000ms=%d; first held %lld us "
                "after the bound (-1 = never)\n",
                what, (unsigned long long)timeout_us, held[0], held[1],
                held[2], held[3], first_true_us);
    if (val) {
        uart_printf("[test_wait] %s: value at bound %lld, +1ms %lld, "
                    "+10ms %lld, +100ms %lld, +1000ms %lld\n",
                    what, v_bound, v_at[0], v_at[1], v_at[2], v_at[3]);
    }
}

long long test_wait_until_v(const char *what, test_wait_cond_t cond,
                            test_wait_val_t val, void *ctx,
                            uint64_t timeout_us)
{
    uint64_t start = timer_get_count();
    uint64_t limit = ticks_for_us(timeout_us);

    for (;;) {
        if (cond(ctx)) {
            long long el = test_wait_us_between(start, timer_get_count());
            if ((uint64_t)el > timeout_us / 4u) {
                uart_printf("[test_wait] %s: met after %lld us, over a "
                            "quarter of the %llu us bound\n",
                            what, el, (unsigned long long)timeout_us);
            }
            return el;
        }
        uint64_t now = timer_get_count();
        if (now - start >= limit) {
            repoll_and_log(what, cond, val, ctx, now, timeout_us);
            return -1;
        }
        yield();
    }
}

long long test_wait_until(const char *what, test_wait_cond_t cond, void *ctx,
                          uint64_t timeout_us)
{
    return test_wait_until_v(what, cond, NULL, ctx, timeout_us);
}

static bool cond_flag(void *ctx)
{
    return __atomic_load_n((volatile bool *)ctx, __ATOMIC_ACQUIRE);
}

long long test_wait_flag(const char *what, volatile bool *flag,
                         uint64_t timeout_us)
{
    return test_wait_until(what, cond_flag, (void *)flag, timeout_us);
}

struct int_target {
    volatile int *v;
    int target;
};

static bool cond_int_at_least(void *ctx)
{
    struct int_target *it = ctx;
    return __atomic_load_n(it->v, __ATOMIC_ACQUIRE) >= it->target;
}

static long long val_int(void *ctx)
{
    struct int_target *it = ctx;
    return __atomic_load_n(it->v, __ATOMIC_ACQUIRE);
}

long long test_wait_int_at_least(const char *what, volatile int *v, int target,
                                 uint64_t timeout_us)
{
    struct int_target it = { v, target };
    return test_wait_until_v(what, cond_int_at_least, val_int, &it, timeout_us);
}

static bool cond_u32_nonzero(void *ctx)
{
    return __atomic_load_n((volatile uint32_t *)ctx, __ATOMIC_ACQUIRE) != 0;
}

long long test_wait_u32_nonzero(const char *what, volatile uint32_t *v,
                                uint64_t timeout_us)
{
    return test_wait_until(what, cond_u32_nonzero, (void *)v, timeout_us);
}

static bool cond_task_terminated(void *ctx)
{
    struct task *t = ctx;
    return __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == TASK_TERMINATED;
}

static long long val_task_state(void *ctx)
{
    struct task *t = ctx;
    return (long long)__atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
}

long long test_wait_task_terminated(const char *what, struct task *t,
                                    uint64_t timeout_us)
{
    return test_wait_until_v(what, cond_task_terminated, val_task_state, t,
                             timeout_us);
}

/* ------------------------------------------------------------------------
 * CPU fence (#1233), see test_wait.h
 * ------------------------------------------------------------------------ */

/* Each fence has an epoch (fence_epoch, never 0 once a fence has begun).
 * A spinner carries the epoch of the fence that created it. fence_in[c] is
 * written by the spinner for CPU c with a store-release after it has masked
 * IRQs, as FENCE_IN(epoch, state); begin counts a CPU only when the value is
 * FENCE_IN(current epoch, FENCE_IN_SPINNING). So a spinner left alive by an
 * earlier fence (one whose CPU never ran it before that fence gave up) can
 * neither be counted by a later fence nor make it spin: fence_released is
 * set to the epoch at every release, and a spinner whose epoch is at or
 * below fence_released exits at once without reporting. */
#define FENCE_IN_SPINNING  1u
#define FENCE_IN_WRONG_CPU 2u   /* spinning on the wrong CPU: begin fails */
#define FENCE_IN(epoch, state) (((uint32_t)(epoch) << 2) | (state))

static struct task *fence_task[MAX_CPUS];
/* The spinner created for the CPU that turned out to be the caller's: never
 * queued, destroyed after the release. */
static struct task *fence_spare;
static volatile uint32_t fence_in[MAX_CPUS];
static volatile uint32_t fence_epoch;
static volatile uint32_t fence_released;
static uint32_t fence_owner;
static bool fence_active;

/* Spinner argument: CPU in the low 8 bits, epoch above. */
#define FENCE_ARG(epoch, c) ((void *)(((uintptr_t)(epoch) << 8) | (c)))

static inline void fence_spin_hint(void)
{
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("yield" ::: "memory");
#endif
}

/* True while the fence of epoch e has not been released. Epochs are
 * compared by signed difference so the counter may wrap. */
static inline bool fence_held(uint32_t e)
{
    return (int32_t)(e - __atomic_load_n(&fence_released, __ATOMIC_ACQUIRE))
           > 0;
}

static void fence_spin_entry(void *arg)
{
    uint32_t c = (uint32_t)((uintptr_t)arg & 0xffu);
    uint32_t e = (uint32_t)((uintptr_t)arg >> 8);
    /* Masked before reporting: from the report on, this CPU takes no tick
     * and so cannot be preempted into schedule() until the release. */
    irq_flags_t f = irq_save();
    if (fence_held(e)) {
        __atomic_store_n(&fence_in[c],
                         FENCE_IN(e, cpu_id() == c ? FENCE_IN_SPINNING
                                                   : FENCE_IN_WRONG_CPU),
                         __ATOMIC_RELEASE);
        while (fence_held(e)) {
            fence_spin_hint();
        }
    }
    /* else: a spinner from a fence that already gave up (or ended) ran
     * late; it exits without reporting. */
    irq_restore(f);
    task_exit();
}

static void fence_log_cpus(const char *what)
{
    uint64_t now = timer_get_count();
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct task *cur = task_current_on_cpu(c);
        uint64_t last = sched_last_tick_cntpct(c);
        uart_printf("[cpu_fence] %s: cpu%u in=%u current=%s tick=%u "
                    "schedule=%u idle_loops=%u last_tick_age_us=%lld\n",
                    what, (unsigned)c,
                    (unsigned)(__atomic_load_n(&fence_in[c], __ATOMIC_ACQUIRE)
                               & 3u),
                    cur ? cur->name : "(none)",
                    (unsigned)sched_diag[c].tick,
                    (unsigned)sched_diag[c].schedule,
                    (unsigned)sched_diag[c].idle_loops,
                    last ? test_wait_us_between(last, now) : -1ll);
    }
    scheduler_dump();
}

/* Release the spinners, restore IRQs, and reap the spinners that finish
 * within 1 s. Returns false if one did not. */
static bool fence_release_and_reap(irq_flags_t flags)
{
    bool ok = true;
    __atomic_store_n(&fence_released, fence_epoch, __ATOMIC_RELEASE);
    irq_restore(flags);
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct task *t = fence_task[c];
        if (t == NULL) {
            continue;
        }
        fence_task[c] = NULL;
        if (test_wait_task_terminated("cpu_fence spinner exit", t,
                                      TEST_WAIT_S(1)) < 0) {
            /* Left alive and not destroyed: its slot and stack leak. It
             * holds an old epoch, so when its CPU runs it, it exits without
             * reporting and cannot satisfy or stall a later fence. */
            uart_printf("[cpu_fence] spinner for cpu%u did not exit; left "
                        "alive\n", (unsigned)c);
            ok = false;
            continue;
        }
        task_destroy(t);
    }
    if (fence_spare != NULL) {
        /* Never queued and never ran. */
        fence_spare->state = TASK_TERMINATED;
        task_destroy(fence_spare);
        fence_spare = NULL;
    }
    fence_active = false;
    return ok;
}

/* Destroy spinners created but never queued (task_create failed part way,
 * before IRQs were masked). */
static void fence_destroy_unqueued(void)
{
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct task *t = fence_task[c];
        if (t != NULL) {
            fence_task[c] = NULL;
            t->state = TASK_TERMINATED;
            task_destroy(t);
        }
    }
}

bool test_cpu_fence_begin(const char *what, uint64_t timeout_us,
                          irq_flags_t *flags)
{
    /* S6 MUTATION NOFENCE: mask the caller only; hold no other CPU. */
    if (1) { (void)what; (void)timeout_us; *flags = irq_save(); return true; }
    if (fence_active) {
        uart_printf("[cpu_fence] %s: nested fence refused\n", what);
        return false;
    }
    fence_active = true;
    uint32_t e = fence_epoch + 1u;
    if (e == 0u) {
        e = 1u;
    }
    __atomic_store_n(&fence_epoch, e, __ATOMIC_RELEASE);

    /* The spinners are created with the caller's IRQs still enabled,
     * because task_create allocates and may wait. Which CPU is the
     * caller's is known only once IRQs are masked (until then it may be
     * moved), so one spinner is created for every CPU; the one for the
     * caller's CPU is never queued and is destroyed after the release. */
    fence_spare = NULL;
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        fence_task[c] = NULL;
        __atomic_store_n(&fence_in[c], 0u, __ATOMIC_RELEASE);
    }
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct task *t = task_create_with_priority("cpu_fence",
                                                   fence_spin_entry,
                                                   FENCE_ARG(e, c),
                                                   TASK_PRIORITY_CRITICAL);
        if (t == NULL) {
            uart_printf("[cpu_fence] %s: task_create failed\n", what);
            fence_destroy_unqueued();
            fence_active = false;
            return false;
        }
        /* Pinned: never published to a steal deque, runs only on c. */
        task_set_affinity(t, c);
        fence_task[c] = t;
    }

    *flags = irq_save();
    fence_owner = cpu_id();
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        if (c == fence_owner) {
            fence_spare = fence_task[c];
            fence_task[c] = NULL;
            continue;
        }
        scheduler_add_task_to_cpu(fence_task[c], c);
    }
    /* Busy-wait with IRQs masked: the spinners run on the other CPUs, and
     * a yield here could move the caller or run its own queue. */
    uint64_t start = timer_get_count();
    uint64_t limit = ticks_for_us(timeout_us);
    bool all = false;
    for (;;) {
        all = true;
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            if (c != fence_owner &&
                __atomic_load_n(&fence_in[c], __ATOMIC_ACQUIRE) !=
                    FENCE_IN(e, FENCE_IN_SPINNING)) {
                all = false;
            }
        }
        if (all || timer_get_count() - start >= limit) {
            break;
        }
        fence_spin_hint();
    }
    if (all) {
        return true;
    }

    uart_printf("[cpu_fence] %s: a spinner did not report after %llu us "
                "(owner cpu%u)\n", what, (unsigned long long)timeout_us,
                (unsigned)fence_owner);
    fence_log_cpus(what);
    /* A spinner still queued (never ran) is released too: it exits as soon
     * as its CPU runs it. A spinner that never runs is left alive and
     * logged by the reap. */
    (void)fence_release_and_reap(*flags);
    return false;
}

bool test_cpu_fence_end(irq_flags_t flags)
{
    /* S6 MUTATION NOFENCE */
    if (1) { irq_restore(flags); return true; }
    return fence_release_and_reap(flags);
}
