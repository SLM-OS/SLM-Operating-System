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
#include <stdbool.h>
#include <stdint.h>

/* Diagnostic snapshot. Per-CPU counters are indexed by logical CPU
 * id; entries beyond `cpu_count` are zero. */
struct cpu_supervisor_stats {
    uint64_t dormancy_warnings;                 /* times a CPU that is not off stood still for the threshold */
    uint32_t frozen_samples[MAX_CPUS];          /* current consecutive samples without scheduler activity */
    uint64_t resurrect_attempts[MAX_CPUS];      /* total psci_cpu_on calls */
    uint64_t resurrect_successes[MAX_CPUS];     /* restarts after which the CPU reported itself */
};

/* A CPU that dies this many times within this many seconds of uptime is not
 * restarted any more: it stays off until a reboot (CPU_RETIRED, smp.h). */
#define CPU_FAULT_LIMIT         3u
#define CPU_FAULT_WINDOW_S      3600u

/*
 * Start the supervisor. Spawns a task pinned to CPU 0 that looks at each
 * secondary's scheduler activity once per second. A CPU without any for
 * SUPERVISOR_FROZEN_THRESHOLD samples, or one that reported a fault itself
 * (CPU_FAULTED), is restarted if PSCI says it is off, and left alone
 * otherwise (#1686). No-op on single-CPU systems.
 */
void cpu_supervisor_start(void);

/* Whether the supervisor task runs: only then does a CPU that died get its
 * tasks settled without `cpu resurrect`. */
bool cpu_supervisor_is_running(void);

/*
 * Restart a secondary CPU that is off (psci_cpu_off after a fault, #216).
 * Asks PSCI AFFINITY_INFO first; unless the answer is OFF, nothing is
 * changed (#1686). For a CPU that is off: calls psci_cpu_on() with
 * secondary_entry, settles and prints the tasks of the CPU's last life
 * (sched_settle_dead_cpu, sched.h), and waits up to RESURRECT_TIMEOUT_US for
 * cpu_boot_flag. A CPU that must not come back is retired instead: one that
 * reached CPU_FAULT_LIMIT, or died with a lock held that a restart needs.
 *
 * Returns 0 on success (also when the boot flag did not come in time:
 * PSCI accepted the start), negative on failure:
 *   -1: invalid `cpu` argument (0, or out of range).
 *   -2: the CPU is on, or on its way up, or PSCI's OFF is in doubt. Nothing
 *       was changed.
 *   -3: AFFINITY_INFO failed, so the CPU's state is unknown. Nothing was
 *       changed.
 *   -4: the CPU is off and psci_cpu_on() failed. Its tasks are settled and
 *       it is left off; the supervisor tries again.
 *   -5: the CPU is retired, now or before. It stays off until a reboot.
 *
 * Off Pi 5 this is a stub that returns -1 for any input, except in QEMU
 * ARM64 test kernels, which build the real code to test it.
 *
 * Call from task context only: it busy-waits.
 */
int cpu_supervisor_resurrect(uint32_t cpu);

/*
 * Called by a secondary CPU in secondary_init(), just before it counts as
 * running. If it was restarted, this is what makes the restart a success, and
 * parallel loops may use the CPU again.
 */
void cpu_supervisor_cpu_reports(uint32_t cpu);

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
/* What cpu_supervisor_is_running() says, for a test that ticks by hand. */
void cpu_supervisor_set_running_for_test(bool on);
/* Replace psci_affinity_info() for the supervisor; NULL puts it back. */
void cpu_supervisor_set_affinity_info_for_test(int (*fn)(uint64_t mpidr));
/* The same for psci_cpu_on(). */
void cpu_supervisor_set_cpu_on_for_test(int (*fn)(uint64_t mpidr, uintptr_t entry,
                                                  uintptr_t context));
/* The tasks that the last death of a CPU touched, as printed. */
struct sched_dead_list;
const struct sched_dead_list *cpu_supervisor_last_dead_for_test(void);
/* Make the recorded deaths of `cpu` older, or forget them. The second also
 * lets a retired CPU, which is off, be started again. */
void cpu_supervisor_age_faults_for_test(uint32_t cpu, uint32_t seconds);
void cpu_supervisor_forget_faults_for_test(uint32_t cpu);
#endif

#endif /* CPU_SUPERVISOR_H */
