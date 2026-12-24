/*
 * preempt.h - Secondary-CPU preemption support
 *
 * Exposes the per-CPU state used by the deferred-scheduling exception
 * return path. scheduler_tick() sets reschedule_pending[cpu] instead of
 * calling schedule() directly; vectors.S checks the flag on IRQ return
 * and, when set, points ELR_EL1 at resched_trampoline so schedule()
 * runs in task context rather than inside the exception handler.
 *
 * Only active when SECONDARY_PREEMPT is defined (ARM64 hardware where
 * schedule-from-ISR corrupts the exception frame — Pi 5 today, Jetson
 * once P1.0 / P3 enable it). On QEMU the old direct-schedule-from-ISR
 * path still works and no trampoline is needed; SECONDARY_PREEMPT=ON
 * builds this path there too, so that a test can run it (#1673).
 */

#ifndef PREEMPT_H
#define PREEMPT_H

#include <stdint.h>
#include "config.h"
#include "cacheline.h"

#if defined(SECONDARY_PREEMPT)

/*
 * Per-CPU "reschedule pending" flag. Set by scheduler_tick() when the
 * timer IRQ decides a context switch is warranted. Cleared by the
 * trampoline-arming path in maybe_arm_resched_trampoline(), and by
 * schedule() after a voluntary call (so a stale flag from a prior tick
 * does not spuriously arm the trampoline on the next IRQ).
 *
 * Allocated from NC memory in scheduler_init() for cross-CPU visibility.
 */
extern percpu_u32_t *reschedule_pending;

/*
 * Per-CPU saved ELR_EL1 / SPSR_EL1 at the point the trampoline was
 * armed. resched_trampoline reloads these when synthesizing its final
 * eret to the originally interrupted PC.
 *
 * Single writer per CPU (the CPU being preempted); single reader on the
 * same CPU (the trampoline). No cross-CPU race, but placed in NC memory
 * for simplicity and debuggability.
 */
extern percpu_u64_t *orig_elr;
extern percpu_u64_t *orig_spsr;

/* Assembly entry point for the deferred-scheduling trampoline. */
void resched_trampoline(void);

/*
 * C helper called from el1_irq (after el1_irq_handler). Inspects
 * reschedule_pending[cpu] and, if set, rewrites tf->elr to point at
 * resched_trampoline so the upcoming eret lands in the trampoline.
 */
struct trap_frame;
void maybe_arm_resched_trampoline(struct trap_frame *tf);

/* Same, with the reschedule_pending array passed in (NULL means
 * preempt_init has not run). For tests: lets the #750 test exercise
 * the NULL bail without making the shared global NULL. */
void maybe_arm_resched_trampoline_on(struct trap_frame *tf,
                                     percpu_u32_t *pending);

/*
 * C helper called from el0_irq and el0_fiq (after the handler): calls
 * schedule() if a reschedule is pending, so the tick preempts EL0 code
 * (#1673). May return on another CPU.
 */
void preempt_el0_irq_exit(struct trap_frame *tf);

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only: what preempt_el0_irq_exit() did, on all CPUs. The last
 * three stay 0; test_el0_preempt.c checks them. */
struct preempt_el0_counts {
    uint64_t calls;         /* schedule() calls for tasks that run unmasked */
    uint64_t flag_set;      /* reschedule_pending still set before schedule() */
    uint64_t masked;        /* of `calls`: made with IRQs masked */
    uint64_t open_return;   /* returned with IRQs open or a DAIF not that of the entry */
};
extern struct preempt_el0_counts preempt_el0_counts;
#endif

/* Initialize per-CPU preemption state. Called from scheduler_init(). */
void preempt_init(void);

/*
 * Pure helper: compute the logical cpu id that the `resched_trampoline`
 * asm in vectors.S would derive from a given MPIDR. Replicated in C
 * exactly so this check and the trampoline stay in lock-step.
 *
 * Exported so unit tests can exercise the collision case directly
 * (e.g. verify Jetson CPU 4's MPIDR 0x10200 folds to 2, the same
 * slot as CPU 2 — the exact bug #137 guards against).
 */
uint32_t preempt_trampoline_cpu_for_mpidr(uint64_t mpidr);

/*
 * Verify this CPU's MPIDR-derived trampoline slot matches its logical
 * CPU id — i.e. `preempt_trampoline_cpu_for_mpidr(current_mpidr)`
 * equals `this_cpu`.
 *
 * The formula is correct on Pi 5 (Aff1 = CPU index) and QEMU virt
 * (Aff0 = CPU index) because the two affinity fields are never both
 * non-zero there. It is wrong on Jetson Orin Nano (dual-cluster
 * A78AE: cluster 1 CPU 4 MPIDR 0x10200 folds to 2, colliding with
 * cluster 0 CPU 2). The soft documentation warning in CLAUDE.md /
 * vectors.S is no protection against a maintainer enabling
 * SECONDARY_PREEMPT on a new platform whose encoding trips the
 * same collision silently.
 *
 * Called once per CPU — from `scheduler_init` for CPU 0, and from
 * `secondary_init` for each secondary. Panics loud and deterministic
 * on mismatch. Zero-cost when SECONDARY_PREEMPT is not defined (see
 * the no-op fallback below). Closes #137.
 */
void preempt_check_cpu_mpidr(uint32_t this_cpu);

#else /* !SECONDARY_PREEMPT */

static inline void preempt_init(void) {}
static inline void preempt_check_cpu_mpidr(uint32_t this_cpu) { (void)this_cpu; }

/* Mirror of the SECONDARY_PREEMPT-side helper so callers don't have to
 * conditional-compile around the symbol. cpu_logical_id() is always
 * available; the no-op wrapper just clamps -1 -> 0 so the call site
 * gets a usable index. (#647) */
int cpu_logical_id(uint64_t mpidr);
static inline uint32_t preempt_trampoline_cpu_for_mpidr(uint64_t mpidr)
{
    int cpu = cpu_logical_id(mpidr);
    return (cpu >= 0) ? (uint32_t)cpu : 0u;
}

#endif

#endif /* PREEMPT_H */
