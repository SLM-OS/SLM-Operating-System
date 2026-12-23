/*
 * cpu_supervisor.c — Tier 2 of #216 (secondary-CPU dormancy recovery).
 *
 * Tier 1 (PR #290) made handle_page_fault on Pi 5 power-gate the
 * faulting CPU via psci_cpu_off() instead of wedging it in a
 * `while(1) wfi` loop. That kept the rest of the suite running, but
 * left the dead CPU off the bus permanently — a CPU 1 fault during
 * test_isolated_core_latency cost the system 25 % of its compute
 * for the rest of the boot.
 *
 * Tier 2 (this file) closes that loop. A supervisor task on CPU 0 looks
 * at every secondary once a second:
 *
 *   1. A CPU whose tick, schedule() or idle-loop count moved is alive.
 *      The idle count alone is no sign of life: a busy CPU never idles
 *      (#1686).
 *   2. A CPU with no such activity for SUPERVISOR_FROZEN_THRESHOLD
 *      samples may still be alive (a task that runs with IRQs masked), so
 *      PSCI AFFINITY_INFO decides. Unless it says OFF, the CPU and its run
 *      queue are left alone and one warning is printed.
 *   3. A CPU that is OFF is restarted with PSCI CPU_ON. Its run queue is
 *      discarded, not migrated: the fault that turned the CPU off may have
 *      left those tasks in any state.
 *   4. The supervisor waits up to RESURRECT_TIMEOUT_US for
 *      cpu_boot_flag[cpu].
 *
 * `cpu resurrect <N>` runs steps 2 to 4 by hand, for one CPU and at once.
 *
 * The task starts in Pi 5 production images only, because only there does
 * a fault turn the CPU off; no build option controls it. QEMU ARM64 test
 * kernels build the code too, and call it from test_cpu_supervisor.c.
 */

#include "config.h"

#if defined(PLATFORM_RASPI5) || \
    (defined(PLATFORM_QEMU_VIRT) && defined(ENABLE_BOOT_TESTS))

#include "smp.h"
#include "sched.h"
#include "task.h"
#include "timer.h"
#include "spinlock.h"
#include "debug.h"
#include "cpu_boost.h"
#include "cpu_supervisor.h"
#include <stdint.h>
#include <stdbool.h>

/* Sample interval, and how many samples in a row a CPU must show no
 * activity before PSCI is asked. */
#define SUPERVISOR_TICK_MS          1000u
#define SUPERVISOR_FROZEN_THRESHOLD 6u
#define RESURRECT_TIMEOUT_US        5000000u   /* 5 s */
#define RESURRECT_POLL_US           100u

/* Per-CPU dormancy state. last_activity, frozen_samples and
 * dormancy_warnings are written by the supervisor task only, and
 * resurrect_attempts[cpu] under rq_lock[cpu]. The rest is diagnostic. */
static volatile uint32_t last_activity[MAX_CPUS];
static volatile uint32_t frozen_samples[MAX_CPUS];
static volatile uint64_t resurrect_attempts[MAX_CPUS];
static volatile uint64_t resurrect_successes[MAX_CPUS];
static volatile uint64_t dormancy_warnings;

#if defined(CPU_SUPERVISOR_TEST_HOOKS)
static int (*affinity_info)(uint64_t mpidr) = psci_affinity_info;
#else
#define affinity_info psci_affinity_info
#endif

/* Moves whenever the CPU takes a tick, schedules or idles. */
static uint32_t cpu_activity(uint32_t cpu)
{
    const struct sched_diag_cpu *d = &sched_diag[cpu];
    return d->tick + d->schedule + d->idle_loops;
}

/*
 * Wait up to `timeout_us` microseconds for `cpu_boot_flag[cpu]` to
 * become non-zero. Returns the elapsed microseconds when the flag
 * was observed, or `timeout_us` if the wait expired.
 *
 * The secondary publishes the flag with a store-release; a load-acquire
 * is enough on coherent hardware (#1193). Mirrors the wait loop in
 * smp.c's boot path.
 */
static uint32_t wait_for_boot_flag(uint32_t cpu, uint32_t timeout_us)
{
    uint32_t waited_us = 0;
    while (waited_us < timeout_us) {
        if (__atomic_load_n(&cpu_boot_flag[cpu], __ATOMIC_ACQUIRE)) {
            return waited_us;
        }
        timer_busy_wait_us(RESURRECT_POLL_US);
        waited_us += RESURRECT_POLL_US;
    }
    return timeout_us;
}

/* What restart_if_off() found. */
struct restart_result {
    int state;          /* AFFINITY_INFO answer */
    int cpu_on;         /* CPU_ON answer, valid if state is OFF */
};

/*
 * Start `cpu` if PSCI says it is off. Runs under rq_lock[cpu]
 * (sched_drain_cpu_runqueue), which also keeps a second caller from
 * restarting the CPU between this question and its CPU_ON, and holds the
 * restarted CPU before its first look at the queue until the drain is
 * done. Returns true if the queue belongs to a CPU that was off.
 */
static bool restart_if_off(uint32_t cpu, void *arg)
{
    struct restart_result *res = arg;
    uint64_t mpidr = cpu_logical_map[cpu];

    res->state = affinity_info(mpidr);
    if (res->state != PSCI_AFF_OFF) {
        return false;
    }

    /* secondary_init() sets the flags again and counts the CPU in. */
    const bool was_online = cpu_data[cpu].online;
    const uint32_t boot_flag = cpu_boot_flag[cpu];
    cpu_data[cpu].online = false;
    if (was_online) {
        cpus_online--;
    }
    cpu_boot_flag[cpu] = 0;
    /* Complete the stores above before CPU_ON, as boot_secondary does. */
    __asm__ volatile("dsb sy" ::: "memory");

    res->cpu_on = psci_cpu_on(mpidr, (uintptr_t)&secondary_entry, cpu);
    resurrect_attempts[cpu]++;

    if (res->cpu_on == PSCI_ALREADY_ON || res->cpu_on == PSCI_ON_PENDING) {
        /* Contradicts OFF, which no other caller can have changed. Trust
         * the answer that keeps the tasks. */
        cpu_boot_flag[cpu] = boot_flag;
        if (was_online) {
            cpus_online++;
        }
        cpu_data[cpu].online = was_online;
        return false;
    }
    return true;
}

int cpu_supervisor_resurrect(uint32_t cpu)
{
    if (cpu == 0 || cpu >= cpu_count) {
        WARN("cpu_supervisor: invalid resurrect target %u (cpu_count=%u)",
             cpu, cpu_count);
        return -1;
    }

    /* Asked once without the queue lock, so that a CPU that is on is not
     * disturbed, and may even hold that lock. */
    struct restart_result res = { .state = affinity_info(cpu_logical_map[cpu]) };
    if (res.state == PSCI_AFF_OFF) {
        INFO("cpu_supervisor: CPU %u is off, restarting it", cpu);
        sched_drain_cpu_runqueue(cpu, restart_if_off, &res);
    }

    if (res.state < 0) {
        WARN("cpu_supervisor: AFFINITY_INFO for CPU %u failed (%d); "
             "left alone", cpu, res.state);
        return -3;
    }
    if (res.state != PSCI_AFF_OFF) {
        INFO("cpu_supervisor: CPU %u is %s, not off; left alone", cpu,
             res.state == PSCI_AFF_ON ? "on" : "being started");
        return -2;
    }
    if (res.cpu_on == PSCI_ALREADY_ON || res.cpu_on == PSCI_ON_PENDING) {
        WARN("cpu_supervisor: PSCI said OFF for CPU %u, then CPU_ON returned "
             "%d; left alone", cpu, res.cpu_on);
        return -2;
    }
    if (res.cpu_on != PSCI_SUCCESS) {
        WARN("cpu_supervisor: psci_cpu_on(%u) returned %d; CPU left offline",
             cpu, res.cpu_on);
        return -4;
    }

    resurrect_successes[cpu]++;
    uint32_t waited_us = wait_for_boot_flag(cpu, RESURRECT_TIMEOUT_US);
    if (waited_us < RESURRECT_TIMEOUT_US) {
        INFO("cpu_supervisor: CPU %u resurrected (boot flag set after "
             "%u us; total successes=%lu)",
             cpu, waited_us, (unsigned long)resurrect_successes[cpu]);
    } else {
        /* It stays marked offline until it reaches secondary_init(). */
        WARN("cpu_supervisor: CPU %u was started but did not signal within "
             "%u us", cpu, RESURRECT_TIMEOUT_US);
    }
    return 0;
}

void cpu_supervisor_get_stats(struct cpu_supervisor_stats *out)
{
    if (!out) return;
    out->dormancy_warnings = dormancy_warnings;
    for (uint32_t i = 0; i < MAX_CPUS; i++) {
        out->frozen_samples[i]      = frozen_samples[i];
        out->resurrect_attempts[i]  = resurrect_attempts[i];
        out->resurrect_successes[i] = resurrect_successes[i];
    }
}

static void supervisor_seed(void)
{
    for (uint32_t c = 0; c < MAX_CPUS; c++) {
        last_activity[c]  = cpu_activity(c);
        frozen_samples[c] = 0;
    }
}

/* One sample of every secondary. Task context. */
static void supervisor_tick(void)
{
    for (uint32_t c = 1; c < cpu_count; c++) {
        uint32_t cur = cpu_activity(c);
        if (cur != last_activity[c]) {
            last_activity[c]  = cur;
            frozen_samples[c] = 0;
            continue;
        }

        uint32_t frozen = frozen_samples[c] + 1u;
        frozen_samples[c] = frozen;
        if (frozen < SUPERVISOR_FROZEN_THRESHOLD) {
            continue;
        }

        /* Asked again on every further sample: a CPU that is still printing
         * its fault dump is on now and off a moment later. */
        int state = affinity_info(cpu_logical_map[c]);
        if (state == PSCI_AFF_OFF) {
            (void)cpu_supervisor_resurrect(c);
            frozen_samples[c] = 0;      /* a failed start is tried again */
        } else if (frozen == SUPERVISOR_FROZEN_THRESHOLD) {
            WARN("cpu_supervisor: CPU %u: no tick, schedule or idle pass for "
                 "%u samples, but it is not off (PSCI %d); left alone",
                 c, frozen, state);
            dormancy_warnings++;
        }
    }
}

#if defined(PLATFORM_RASPI5)
/*
 * Supervisor task entry. Runs forever on CPU 0, sampling once per
 * SUPERVISOR_TICK_MS. Lives at TASK_PRIORITY_LOW — it's monitoring
 * infrastructure, not load-bearing for any deadline.
 */
static void cpu_supervisor_task_entry(void *arg)
{
    (void)arg;
    supervisor_seed();

    while (true) {
        sleep_ms(SUPERVISOR_TICK_MS);
        supervisor_tick();
        cpu_boost_keepalive();
    }
}

void cpu_supervisor_start(void)
{
    /* Single-CPU deployments don't need the supervisor — there are
     * no secondaries to monitor. */
    if (cpu_count <= 1) {
        return;
    }

    struct task *sup = task_create_with_priority("cpu_supervisor",
                                                 cpu_supervisor_task_entry,
                                                 NULL,
                                                 TASK_PRIORITY_LOW);
    if (!sup) {
        WARN("cpu_supervisor: failed to create supervisor task — "
             "auto-resurrection disabled");
        return;
    }
    /* Pin to CPU 0. The supervisor monitors secondary CPUs; pinning
     * it ensures it always has a live CPU to schedule on, even if a
     * secondary is the one being resurrected. */
    sup->cpu_affinity = 0;
    scheduler_add_task(sup);
    INFO("cpu_supervisor: started (sample %u ms, threshold %u samples)",
         SUPERVISOR_TICK_MS, SUPERVISOR_FROZEN_THRESHOLD);
}

#else
void cpu_supervisor_start(void) {}
#endif /* PLATFORM_RASPI5 */

#if defined(CPU_SUPERVISOR_TEST_HOOKS)
_Static_assert(SUPERVISOR_TEST_THRESHOLD == SUPERVISOR_FROZEN_THRESHOLD,
               "tests and supervisor disagree on the threshold");

void cpu_supervisor_seed_for_test(void)
{
    supervisor_seed();
}

void cpu_supervisor_tick_for_test(void)
{
    supervisor_tick();
}

void cpu_supervisor_set_affinity_info_for_test(int (*fn)(uint64_t mpidr))
{
    affinity_info = fn ? fn : psci_affinity_info;
}
#endif

#else  /* not built for this platform */

#include "cpu_supervisor.h"

/* Stubs, so that the API is callable unconditionally from kernel init and
 * the shell. */
void cpu_supervisor_start(void) {}
int  cpu_supervisor_resurrect(uint32_t cpu) { (void)cpu; return -1; }
void cpu_supervisor_get_stats(struct cpu_supervisor_stats *out)
{
    if (!out) return;
    *out = (struct cpu_supervisor_stats){0};
}

#endif
