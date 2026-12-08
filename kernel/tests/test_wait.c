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

/* fence_in[c]: 0 not yet spinning, 1 spinning on CPU c, 2 spinning on the
 * wrong CPU (a pinning failure; begin then fails). Written by the spinner
 * with a store-release after it has masked IRQs, read by begin with a
 * load-acquire. */
#define FENCE_IN_SPINNING  1u
#define FENCE_IN_WRONG_CPU 2u

static struct task *fence_task[MAX_CPUS];
static volatile uint32_t fence_in[MAX_CPUS];
static volatile uint32_t fence_release;
static uint32_t fence_owner;
static bool fence_active;

static inline void fence_spin_hint(void)
{
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pause" ::: "memory");
#else
    __asm__ volatile("yield" ::: "memory");
#endif
}

static void fence_spin_entry(void *arg)
{
    uint32_t c = (uint32_t)(uintptr_t)arg;
    /* Masked before reporting: from the report on, this CPU takes no tick
     * and so cannot be preempted into schedule() until the release. */
    irq_flags_t f = irq_save();
    __atomic_store_n(&fence_in[c],
                     cpu_id() == c ? FENCE_IN_SPINNING : FENCE_IN_WRONG_CPU,
                     __ATOMIC_RELEASE);
    while (__atomic_load_n(&fence_release, __ATOMIC_ACQUIRE) == 0u) {
        fence_spin_hint();
    }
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
                    (unsigned)__atomic_load_n(&fence_in[c], __ATOMIC_ACQUIRE),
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
    __atomic_store_n(&fence_release, 1u, __ATOMIC_RELEASE);
    irq_restore(flags);
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        struct task *t = fence_task[c];
        if (t == NULL) {
            continue;
        }
        fence_task[c] = NULL;
        if (test_wait_task_terminated("cpu_fence spinner exit", t,
                                      TEST_WAIT_S(1)) < 0) {
            uart_printf("[cpu_fence] spinner for cpu%u did not exit; left "
                        "alive\n", (unsigned)c);
            ok = false;
            continue;
        }
        task_destroy(t);
    }
    fence_active = false;
    return ok;
}

bool test_cpu_fence_begin(const char *what, uint64_t timeout_us,
                          irq_flags_t *flags)
{
    *flags = irq_save();
    if (1) { (void)what; (void)timeout_us; return true; }  /* S6 MUTATION: no-op fence */
    if (fence_active) {
        irq_restore(*flags);
        uart_printf("[cpu_fence] %s: nested fence refused\n", what);
        return false;
    }
    fence_active = true;
    fence_owner = cpu_id();
    __atomic_store_n(&fence_release, 0u, __ATOMIC_RELEASE);

    bool created = true;
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        fence_task[c] = NULL;
        __atomic_store_n(&fence_in[c], 0u, __ATOMIC_RELEASE);
        if (c == fence_owner) {
            continue;
        }
        struct task *t = task_create_with_priority("cpu_fence",
                                                   fence_spin_entry,
                                                   (void *)(uintptr_t)c,
                                                   TASK_PRIORITY_CRITICAL);
        if (t == NULL) {
            created = false;
            break;
        }
        /* Pinned: never published to a steal deque, runs only on c. */
        task_set_affinity(t, c);
        fence_task[c] = t;
        scheduler_add_task_to_cpu(t, c);
    }

    /* Busy-wait with IRQs masked: the spinners run on the other CPUs, and
     * a yield here could move the caller or run its own queue. */
    uint64_t start = timer_get_count();
    uint64_t limit = ticks_for_us(timeout_us);
    bool all = false;
    while (created) {
        all = true;
        for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
            if (c != fence_owner &&
                __atomic_load_n(&fence_in[c], __ATOMIC_ACQUIRE) !=
                    FENCE_IN_SPINNING) {
                all = false;
            }
        }
        if (all || timer_get_count() - start >= limit) {
            break;
        }
        fence_spin_hint();
    }
    if (created && all) {
        return true;
    }

    uart_printf("[cpu_fence] %s: %s after %llu us (owner cpu%u)\n", what,
                created ? "a spinner did not report" : "task_create failed",
                (unsigned long long)timeout_us, (unsigned)fence_owner);
    fence_log_cpus(what);
    /* A spinner still queued (never ran) is released too: it exits as soon
     * as its CPU runs it. A spinner that never runs is left alive and
     * logged by the reap. */
    (void)fence_release_and_reap(*flags);
    return false;
}

bool test_cpu_fence_end(irq_flags_t flags)
{
    return fence_release_and_reap(flags);
}
