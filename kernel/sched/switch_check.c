/*
 * switch_check.c - switch-in window test instruments (#1234). See
 * switch_check.h. Compiles to an empty unit unless CONFIG_SWITCH_CHECK or
 * CONFIG_SWITCH_WINDOW_TEST is defined.
 */

#include "switch_check.h"

#if defined(CONFIG_SWITCH_CHECK) || defined(CONFIG_SWITCH_WINDOW_TEST)
#include "config.h"
#include "task.h"
#include "timer.h"
#include "uart.h"
#include "smp.h"
#include "sched_diag.h"
#include <stdbool.h>
#if defined(PLATFORM_X86_64)
#include "../arch/x86_64/x86_smp.h"     /* smp_resched_ipi_count */
#endif
#endif

#if defined(CONFIG_SWITCH_CHECK)

static uint32_t sc_restored[MAX_TASKS];  /* written by the switch-in CPU */
static uint32_t sc_saved[MAX_TASKS];     /* written by the switch-out CPU */
static uint32_t sc_owner[MAX_TASKS];     /* cpu + 1 while a CPU owns it */
static struct switch_check_stats sc_stats;

static int sc_index(struct task *t)
{
    struct task *base = task_slot(0);
    if (!t || !base || t < base || t >= base + MAX_TASKS) {
        return -1;                       /* not a task_table task */
    }
    return (int)(t - base);
}

/* Under the incoming CPU's rq_lock, before switch_to restores next. */
void switch_check_in(struct task *next, uint32_t cpu)
{
    int i = sc_index(next);
    if (i < 0) {
        return;
    }
    uint32_t g = __atomic_load_n(&sc_restored[i], __ATOMIC_RELAXED);
    uint32_t s = __atomic_load_n(&sc_saved[i], __ATOMIC_ACQUIRE);
    uint32_t expect = 0;
    int dual = !__atomic_compare_exchange_n(&sc_owner[i], &expect, cpu + 1, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    int bad = (s != g);
    __atomic_fetch_add(&sc_stats.switch_ins, 1, __ATOMIC_RELAXED);
    if (bad || dual) {
        if (bad) {
            __atomic_fetch_add(&sc_stats.bad_gen, 1, __ATOMIC_RELAXED);
        }
        if (dual) {
            __atomic_fetch_add(&sc_stats.bad_dual, 1, __ATOMIC_RELAXED);
        }
        uint32_t zero = 0;
        uint32_t kind = (uint32_t)(bad ? 1 : 0) | (uint32_t)(dual ? 2 : 0);
        if (__atomic_compare_exchange_n(&sc_stats.first_kind, &zero, kind, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            sc_stats.first_task_id = next->id;
            sc_stats.first_cpu = cpu;
            sc_stats.first_owner = expect;
            /* Print at once: the stale context about to run may wedge or
             * fault the system before any test can report. */
            uart_printf_unlocked("\n[switch_check] FIRST: task id=%u '%s' switched in on "
                                 "cpu %u: %s%s (restored_gen=%u saved_gen=%u owner=%u)\n",
                                 next->id, next->name, cpu,
                                 bad ? "previous save not complete" : "",
                                 dual ? (bad ? ", owned by another CPU" : "owned by another CPU") : "",
                                 g, s, expect);
        }
        if (dual) {
            /* Take ownership anyway so the next switch-out releases it. */
            __atomic_store_n(&sc_owner[i], cpu + 1, __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&sc_restored[i], g + 1, __ATOMIC_RELAXED);
}

/* On the CPU that ran prev, after switch_to saved it, before on_cpu = 0. */
void switch_check_out(struct task *prev)
{
    int i = sc_index(prev);
    if (i < 0) {
        return;
    }
    __atomic_store_n(&sc_owner[i], 0, __ATOMIC_RELAXED);
    __atomic_store_n(&sc_saved[i], __atomic_load_n(&sc_restored[i], __ATOMIC_RELAXED),
                     __ATOMIC_RELEASE);
}

/* Under rq_lock[held_cpu] in schedule(): the CPU id the lock and every
 * per-CPU field were taken from must be the CPU executing (#1242). */
void switch_check_cpu(uint32_t held_cpu, uint32_t where)
{
    uint32_t real = cpu_id();
    if (real == held_cpu) {
        return;
    }
    if (__atomic_fetch_add(&sc_stats.stale_cpu, 1, __ATOMIC_RELAXED) == 0) {
        struct task *t = task_current_on_cpu(real);
        sc_stats.stale_first_task = t ? t->id : 0;
        sc_stats.stale_first_held = held_cpu;
        sc_stats.stale_first_real = real;
        __atomic_store_n(&sc_stats.stale_first_where, where, __ATOMIC_RELEASE);
        uart_printf_unlocked("\n[switch_check] FIRST STALE CPU: schedule() holds rq_lock[%u] "
                             "but runs on cpu %u (task id=%u, site %u)\n",
                             held_cpu, real, t ? t->id : 0, where);
    }
}

void switch_check_snapshot(struct switch_check_stats *out)
{
    out->switch_ins = __atomic_load_n(&sc_stats.switch_ins, __ATOMIC_RELAXED);
    out->bad_gen = __atomic_load_n(&sc_stats.bad_gen, __ATOMIC_RELAXED);
    out->bad_dual = __atomic_load_n(&sc_stats.bad_dual, __ATOMIC_RELAXED);
    out->first_kind = __atomic_load_n(&sc_stats.first_kind, __ATOMIC_ACQUIRE);
    out->first_task_id = sc_stats.first_task_id;
    out->first_cpu = sc_stats.first_cpu;
    out->first_owner = sc_stats.first_owner;
    out->stale_cpu = __atomic_load_n(&sc_stats.stale_cpu, __ATOMIC_RELAXED);
    out->stale_first_where = __atomic_load_n(&sc_stats.stale_first_where, __ATOMIC_ACQUIRE);
    out->stale_first_task = sc_stats.stale_first_task;
    out->stale_first_held = sc_stats.stale_first_held;
    out->stale_first_real = sc_stats.stale_first_real;
}

#endif /* CONFIG_SWITCH_CHECK */

#if defined(CONFIG_SWITCH_WINDOW_TEST)

volatile int switch_window_on;
struct task *volatile switch_window_task;
volatile int switch_window_in;
volatile int switch_window_ticks_after_move;
volatile int switch_window_moved;
volatile int switch_window_ticks_seen;

struct task *volatile switch_window_ipi_task;
struct switch_window_ipi switch_window_ipi;
struct switch_window_self switch_window_self;

static uint64_t resched_irqs_taken(uint32_t cpu)
{
#if defined(PLATFORM_X86_64)
    return __atomic_load_n(&smp_resched_ipi_count[cpu].v, __ATOMIC_RELAXED);
#else
    return __atomic_load_n(&smp_resched_sgi_count[cpu].v, __ATOMIC_RELAXED);
#endif
}

static uint32_t irqs_masked(void)
{
    uint64_t f;
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pushfq; pop %0" : "=r"(f));
    return (f & 0x200u) ? 0u : 1u;      /* RFLAGS.IF */
#else
    __asm__ volatile("mrs %0, daif" : "=r"(f));
    return (f & 0x80u) ? 1u : 0u;       /* PSTATE.I */
#endif
}

/* Second mode (header): runs on the holding CPU, caller's IRQ state. */
static void switch_window_hold_for_ipi(void)
{
    struct switch_window_ipi *w = &switch_window_ipi;
    uint32_t cpu = cpu_id();
    uint64_t n0 = resched_irqs_taken(cpu);
    uint64_t lim = timer_get_frequency() / 20u;
    w->masked = irqs_masked();
    __atomic_store_n(&w->entered, w->entered + 1u, __ATOMIC_RELEASE);
    uint64_t t0 = timer_get_count();
    while (!w->masked && resched_irqs_taken(cpu) == n0 &&
           timer_get_count() - t0 < lim) {
    }
    w->taken = resched_irqs_taken(cpu) != n0 ? 1u : 0u;
    w->recorded = smp_idle_wake_seen(cpu) ? 1u : 0u;
    w->tick = sched_diag[cpu].tick;
    w->end = timer_get_count();
    __atomic_store_n(&w->left, w->entered, __ATOMIC_RELEASE);
}

static bool self_hold_asleep(const struct task *s)
{
    return __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) == TASK_BLOCKED;
}

/* Third mode (header): runs on the holding CPU, caller's IRQ state. */
static void switch_window_hold_for_self_wake(void)
{
    struct switch_window_self *w = &switch_window_self;
    struct task *s = w->sleeper;
    uint32_t cpu = cpu_id();
    uint64_t f = timer_get_frequency();
    uint64_t n0 = resched_irqs_taken(cpu);
    uint32_t k0 = sched_diag[cpu].tick;
    bool asleep = self_hold_asleep(s);

    w->masked = irqs_masked();
    if (!w->masked && asleep) {
        uint64_t t0 = timer_get_count();
        if (w->irq_wake) {
            irq_flags_t fl = irq_save();
            task_sleep_wake(s);
            irq_restore(fl);
        } else {
            uint64_t due = s->wake_time_ns;     /* a counter value */
            while (timer_get_count() < due && self_hold_asleep(s)) {
            }
            timer_force_tick();
        }
        while (self_hold_asleep(s) && timer_get_count() - t0 < f / 20u) {
        }
        /* If another CPU's tick woke it, let that CPU's reschedule
         * interrupt arrive, so the count below shows it. */
        t0 = timer_get_count();
        while (timer_get_count() - t0 < f / 5000u) {
        }
    }
    w->own = !w->masked && asleep && !self_hold_asleep(s) &&
             resched_irqs_taken(cpu) == n0 &&
             (w->irq_wake || sched_diag[cpu].tick != k0) ? 1u : 0u;
    w->tick = sched_diag[cpu].tick;
    w->end = timer_get_count();
    __atomic_store_n(&w->entered, w->entered + 1u, __ATOMIC_RELEASE);
}

/* Run-4 critic window patch (critic-window-experiment.patch): in the
 * outgoing switch window, after rq_unlock and before switch_to, hold the
 * window open 25 ms for one chosen outgoing task that went back to READY,
 * with the caller's IRQ state, so that a timer tick lands inside it. */
void switch_window_hold(struct task *current)
{
    if (current && current == switch_window_ipi_task &&
        current->state == TASK_BLOCKED) {
        switch_window_hold_for_ipi();
        return;
    }
    if (current && current == switch_window_self.task &&
        current->state == TASK_BLOCKED) {
        switch_window_hold_for_self_wake();
        return;
    }
    if (switch_window_on && current && current == switch_window_task &&
        current->state == TASK_READY) {
        __atomic_store_n(&switch_window_in, 1, __ATOMIC_RELEASE);
        uint64_t f = timer_get_frequency();
        uint64_t t0 = timer_get_count();
        while (timer_get_count() - t0 < f / 40) {
        }
        int want = switch_window_ticks_after_move;
        if (want > 0) {
            /* Hold until `want` ticks on this CPU after the move, so one
             * lands while the moved task's new CPU is at its switch-in.
             * A design that waits for this window under the new CPU's
             * rq_lock wedges this CPU in the tick (it never returns
             * here); a correct one lets the ticks through. */
            uint32_t cpu = cpu_id();
            while (!__atomic_load_n(&switch_window_moved, __ATOMIC_ACQUIRE) &&
                   timer_get_count() - t0 < f / 5) {
            }
            uint32_t k0 = sched_diag[cpu].tick;
            while (sched_diag[cpu].tick - k0 < (uint32_t)want &&
                   timer_get_count() - t0 < f / 5) {
            }
            switch_window_ticks_seen = (int)(sched_diag[cpu].tick - k0);
        }
        __atomic_store_n(&switch_window_in, 0, __ATOMIC_RELEASE);
    }
}

#endif /* CONFIG_SWITCH_WINDOW_TEST */
