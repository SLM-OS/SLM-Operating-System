/*
 * cpu_supervisor.h — Tier 2 of #216 (secondary-CPU dormancy recovery).
 *
 * See kernel/sched/cpu_supervisor.c for the rationale and design.
 *
 * Public surface:
 *   - cpu_supervisor_start()      — spawn the monitor task. Pi 5 only;
 *                                   a no-op elsewhere.
 *   - cpu_supervisor_resurrect()  — restart a CPU that is off. Called
 *                                   by the supervisor and by the shell's
 *                                   `cpu resurrect <N>`.
 *   - cpu_supervisor_get_stats()  — diagnostic snapshot.
 */

#ifndef CPU_SUPERVISOR_H
#define CPU_SUPERVISOR_H

#include "config.h"
#include <stdint.h>

/* Diagnostic snapshot. Per-CPU counters are indexed by logical CPU
 * id; entries beyond `cpu_count` are zero. */
struct cpu_supervisor_stats {
    uint64_t dormancy_warnings;                 /* times a CPU that is not off stood still for the threshold */
    uint32_t frozen_samples[MAX_CPUS];          /* current consecutive samples without scheduler activity */
    uint64_t resurrect_attempts[MAX_CPUS];      /* total psci_cpu_on calls */
    uint64_t resurrect_successes[MAX_CPUS];     /* psci_cpu_on calls that PSCI accepted */
};

/*
 * Start the supervisor. Spawns a task pinned to CPU 0 that looks at each
 * secondary's scheduler activity once per second. A CPU without any for
 * SUPERVISOR_FROZEN_THRESHOLD samples is restarted if PSCI says it is off,
 * and left alone otherwise (#1686). No-op on single-CPU systems.
 */
void cpu_supervisor_start(void);

/*
 * Restart a secondary CPU that is off (psci_cpu_off after a fault, #216).
 * Asks PSCI AFFINITY_INFO first; unless the answer is OFF, nothing is
 * changed (#1686). For a CPU that is off: marks it offline, calls
 * psci_cpu_on() with secondary_entry, discards its run queue (the tasks on
 * it are lost) and waits up to RESURRECT_TIMEOUT_US for cpu_boot_flag.
 *
 * Returns 0 on success (also when the boot flag did not come in time:
 * PSCI accepted the start), negative on failure:
 *   -1: invalid `cpu` argument (0, or out of range).
 *   -2: the CPU is on, or on its way up. Nothing was changed.
 *   -3: AFFINITY_INFO failed, so the CPU's state is unknown. Nothing was
 *       changed.
 *   -4: the CPU is off and psci_cpu_on() failed. It is left offline with
 *       an empty queue; the supervisor tries again.
 *
 * Off Pi 5 this is a stub that returns -1 for any input, except in QEMU
 * ARM64 test kernels, which build the real code to test it.
 *
 * Call from task context only: it busy-waits.
 */
int cpu_supervisor_resurrect(uint32_t cpu);

/*
 * Snapshot the supervisor's diagnostic counters into `out`. `out`
 * must be non-NULL. Counters are zeroed if the supervisor wasn't
 * started.
 */
void cpu_supervisor_get_stats(struct cpu_supervisor_stats *out);

#if defined(ENABLE_BOOT_TESTS) && \
    (defined(PLATFORM_RASPI5) || defined(PLATFORM_QEMU_VIRT))
/* Test kernels never start the supervisor task, so the tests make its
 * calls: seed once, then one tick per sample. */
#define CPU_SUPERVISOR_TEST_HOOKS 1
#define SUPERVISOR_TEST_THRESHOLD 6u    /* asserted equal in the .c file */
void cpu_supervisor_seed_for_test(void);
void cpu_supervisor_tick_for_test(void);
/* Replace psci_affinity_info() for the supervisor; NULL puts it back. */
void cpu_supervisor_set_affinity_info_for_test(int (*fn)(uint64_t mpidr));
#endif

#endif /* CPU_SUPERVISOR_H */
