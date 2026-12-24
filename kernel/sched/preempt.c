/*
 * preempt.c - Secondary-CPU preemption support
 *
 * Implements maybe_arm_resched_trampoline(): the C-side of the ELR
 * trampoline scheme used to defer schedule() calls from timer IRQs to
 * task context. See docs/archive/investigations/pi5-secondary-cpu-preemption.md (issue #57)
 * for the design rationale.
 *
 * The assembly side (resched_trampoline) lives in vectors.S.
 *
 * preempt_el0_irq_exit() is the counterpart for a tick that interrupts EL0:
 * it calls schedule() directly (#1673).
 */

#include "preempt.h"
#include "sched.h"      /* preempt_disabled[] */

#if defined(SECONDARY_PREEMPT)

#include "arch.h"
#include "smp.h"
#include "task.h"
#include "trap.h"
#include "debug.h"
#include "config.h"
#include "cpu_id_asm.h"
#include "uart.h"
#include <stdint.h>

/* Tie ARM64_MAX_CPUS_LITERAL (used by the asm macro in cpu_id_asm.h)
 * to MAX_CPUS so a future change surfaces at compile time. */
_Static_assert(ARM64_MAX_CPUS_LITERAL == MAX_CPUS,
               "ARM64_MAX_CPUS_LITERAL out of sync with MAX_CPUS — "
               "update kernel/include/cpu_id_asm.h");


/* Per-CPU state. preempt_init() points these at the cacheable BSS
 * arrays below; the asm trampoline and maybe_arm_resched_trampoline
 * reach the state through the pointers. */
percpu_u32_t *reschedule_pending;
percpu_u64_t *orig_elr;
percpu_u64_t *orig_spsr;

/* PSR mode bits [3:0]. Kernel-mode sources we're willing to preempt:
 *   0x5 = EL1h (EL1 using SP_EL1) — QEMU + Jetson + x86 path
 *   0x9 = EL2h (EL2 using SP_EL2) — Pi 5 EL2/VHE path (#683)
 * EL0t (0x0) is user-mode and isn't covered here: el0_irq and el0_fiq
 * call preempt_el0_irq_exit() below, which needs no trampoline. */
#define PSR_MODE_EL1H   0x5
#define PSR_MODE_EL2H   0x9
#define PSR_MODE_MASK   0xF

/* PSR.DAIF.I bit — IRQ mask. Set in the SPSR we hand back to `eret` so
 * the trampoline starts with IRQs masked, preventing a nested timer
 * from re-arming over the same task's exception state. The trampoline
 * unmasks IRQs itself after saving caller-clobbered registers. */
#define PSR_I           (1UL << 7)

/* One cache line per element (cacheline.h, #1263): each CPU writes its own
 * element on its tick and its IRQ exit. resched_trampoline (vectors.S)
 * indexes orig_elr / orig_spsr with CACHE_LINE_SHIFT. */
static percpu_u32_t reschedule_pending_wb[MAX_CPUS];
static percpu_u64_t orig_elr_wb[MAX_CPUS];
static percpu_u64_t orig_spsr_wb[MAX_CPUS];

void preempt_init(void)
{
    reschedule_pending = reschedule_pending_wb;
    orig_elr  = orig_elr_wb;
    orig_spsr = orig_spsr_wb;

    for (uint32_t i = 0; i < MAX_CPUS; i++) {
        reschedule_pending[i].v = 0;
        orig_elr[i].v  = 0;
        orig_spsr[i].v = 0;
    }
}

/*
 * Mirror of the ARM64_GET_LOGICAL_CPU asm macro
 * (kernel/include/cpu_id_asm.h) used by the resched trampoline. Both
 * resolve through cpu_logical_map[] so they agree on every platform
 * — Pi 5 Aff1, QEMU Aff0, Jetson dual-cluster (#647).
 *
 * Two layers of behavior, important to keep straight:
 *
 *   - `cpu_logical_id()` (in <smp.h>) returns -1 on miss. That's the
 *     value `preempt_check_cpu_mpidr` below relies on to detect a
 *     map-not-populated configuration error and panic loudly at boot.
 *   - This wrapper clamps -1 to 0 so its return type matches the asm
 *     macro's `dst` register convention (the trampoline has no
 *     signed-sentinel slot in its calling sequence). The asm macro's
 *     miss-returns-0 convention is documented in cpu_id_asm.h.
 *
 * Net effect: the trampoline path silently misroutes to slot 0 if it
 * ever sees an unmapped MPIDR, but the boot-time invariant check
 * forecloses that possibility on every CPU we ever schedule on. Any
 * future caller that needs to distinguish miss from "CPU 0" must call
 * `cpu_logical_id()` directly.
 */
uint32_t preempt_trampoline_cpu_for_mpidr(uint64_t mpidr)
{
    int cpu = cpu_logical_id(mpidr);
    return (cpu >= 0) ? (uint32_t)cpu : 0u;
}

/*
 * #137: sanity-check the per-CPU invariant
 * "trampoline_cpu_id(MPIDR) == logical_cpu_id" at boot. With the
 * cpu_logical_map[]-based lookup (#647) this can fail only when the
 * map is not populated for this CPU — a configuration bug, not the
 * old fold-collision class.
 */
void preempt_check_cpu_mpidr(uint32_t this_cpu)
{
    uint64_t mpidr = cpu_get_mpidr();
    int looked_up = cpu_logical_id(mpidr);

    if (looked_up < 0) {
        panic("SECONDARY_PREEMPT: cpu_logical_map[] has no entry for "
              "MPIDR=0x%lx (logical cpu %u). cpu_logical_map must be "
              "populated for every CPU before SECONDARY_PREEMPT can run.",
              (unsigned long)mpidr, (unsigned)this_cpu);
    }
    if ((uint32_t)looked_up != this_cpu) {
        panic("SECONDARY_PREEMPT: cpu_logical_map[%d] = MPIDR=0x%lx but "
              "logical cpu reported as %u — map and bring-up sequence "
              "disagree.",
              looked_up, (unsigned long)mpidr, (unsigned)this_cpu);
    }
}

/*
 * Called from el1_irq after el1_irq_handler returns, before restore_regs.
 *
 * If a reschedule is pending on this CPU, rewrite the trap frame's ELR
 * so the upcoming `eret` lands in resched_trampoline instead of the
 * originally interrupted PC. resched_trampoline runs in task context
 * (post-eret), calls schedule(), then synthesizes a second eret back
 * to the original PC using orig_elr/orig_spsr.
 *
 * Bail out silently if:
 *   - no reschedule pending
 *   - a context switch is already in progress on this CPU
 *     (preempt_disabled would otherwise let us clobber ELR mid-switch)
 *   - the interrupted context was not EL1h or EL2h (EL0 has its own path,
 *     preempt_el0_irq_exit)
 */
void maybe_arm_resched_trampoline(struct trap_frame *tf)
{
    maybe_arm_resched_trampoline_on(tf, reschedule_pending);
}

/*
 * The body, with the reschedule_pending array passed in. The #750 test
 * calls it with NULL instead of setting the shared global to NULL: a
 * NULL global is also seen by every other CPU's scheduler tick
 * (sched.c writes reschedule_pending[cpu] = 1 unguarded), and once
 * #1198 stopped the boot from consuming the one-shot warning below,
 * the warning's uart_printf made that window long enough for those
 * ticks to fault on every CPU.
 */
void maybe_arm_resched_trampoline_on(struct trap_frame *tf,
                                     percpu_u32_t *pending)
{
    /* Pre-preempt_init bail (#750).
     *
     * preempt_init(), which points reschedule_pending / orig_elr /
     * orig_spsr at their arrays, runs inside scheduler_init(). Under
     * JETSON_HW_TICK=ON + SECONDARY_PREEMPT=ON, kernel_main unmasks
     * IRQs on the primary right after timer_init() (#1198; before
     * that, the `msr daifclr, #0xf` at the tail of mmu_enable did it
     * from vmm_init()), long before scheduler_init() runs. Any IRQ
     * delivered in that window (found on the former Jetson kexec boot
     * with a pending xudc IRQ 198 left by Linux, #750) takes the el1_irq
     * vector path, which under
     * SECONDARY_PREEMPT calls `bl maybe_arm_resched_trampoline`.
     * Without this guard, the original `if (!reschedule_pending[cpu])`
     * dereffed a NULL pointer; the resulting page-table walk for VA 0
     * hit DFSC=0x17 (synchronous external abort, level-3 TTW) which
     * BL31's RAS handler catches and powers off the core.
     *
     * The window is real on every ARM64 platform that takes IRQs
     * before scheduler_init. It was hit on Jetson when Linux left xudc
     * enabled across the former kexec boot; Pi 5 boots via VC firmware
     * and clears the GIC distributor, so it never hits this case in
     * practice; the guard is still a no-cost
     * structural fix everywhere.
     *
     * No reschedule can be pending pre-preempt_init by construction,
     * so the bail is correct. The one-shot uart_printf surfaces the
     * fact that IRQs are firing pre-init (useful diagnostic for any
     * future regression in the boot sequence) without flooding the
     * console under an IRQ storm. */
    if (!pending) {
        static volatile int warned = 0;
        if (!__atomic_exchange_n(&warned, 1, __ATOMIC_RELAXED)) {
            uart_printf("[preempt] IRQ taken pre-preempt_init "
                        "(elr=0x%lx spsr=0x%lx) — bail\n",
                        (unsigned long)tf->elr, (unsigned long)tf->spsr);
        }
        return;
    }

    uint32_t cpu = cpu_id();

    if (!pending[cpu].v) {
        return;
    }
    if (preempt_disabled[cpu].v) {
        return;
    }
    /* Accept either EL1h or EL2h — kernel-mode source. EL0t and
     * other unexpected modes fall through and are not preempted. */
    uint64_t mode = tf->spsr & PSR_MODE_MASK;
    if (mode != PSR_MODE_EL1H && mode != PSR_MODE_EL2H) {
        return;
    }

    /* Consume the flag and stash the original exception return state
     * for resched_trampoline to replay. orig_spsr is the interrupted
     * context's PSTATE (which may have had IRQs unmasked — e.g. the
     * idle task does `daifclr + wfi`). */
    pending[cpu].v = 0;
    orig_elr[cpu].v  = tf->elr;
    orig_spsr[cpu].v = tf->spsr;

    /* Redirect eret into the trampoline and force DAIF.I=1 in the
     * SPSR that `eret` will install. If we left tf->spsr unchanged,
     * the trampoline would start running with IRQs unmasked (since the
     * interrupted idle task had them unmasked) — a nested timer IRQ
     * before the trampoline's register-save prologue would corrupt
     * x0-x18 and re-arm the trampoline over our saved ELR/SPSR.
     *
     * The trampoline unmasks IRQs itself after it has saved registers
     * and set preempt_disabled[cpu]=1. */
    tf->elr  = (uint64_t)&resched_trampoline;
    tf->spsr |= PSR_I;
}

#if defined(ENABLE_BOOT_TESTS)
struct preempt_el0_counts preempt_el0_counts;   /* preempt.h */

static uint64_t daif_now(void)
{
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    return daif;
}

static void count_if(uint64_t *counter, bool happened)
{
    if (happened) {
        __atomic_fetch_add(counter, 1, __ATOMIC_RELAXED);
    }
}
#endif

/*
 * Called from el0_irq and el0_fiq after the interrupt handler returned,
 * before restore_regs, with interrupts masked (#1673). Preempts the EL0
 * task if the tick asked for it.
 *
 * What differs from calling schedule() inside the tick's ISR, which these
 * builds avoid (scheduler_tick): the handler has returned, so none of its C
 * frames are left on the stack; lockdep_irq_exit() has run (LOCKDEP=ON); and
 * schedule() runs with the task's DAIF, not the exception's. The EOI is no
 * difference: every tick path sends it before timer_handler(). The state is
 * that of SYS_YIELD: a call on the task's own kernel stack, with EL0's state
 * in `tf`. The evidence that this works on hardware is the runs of
 * test_el0_preempt.c on jetson-nano-1 and pi-5-1
 * (docs/evidence/el0-preempt-1673/), not this argument.
 *
 * The frame keeps EL0's ELR, SPSR, x0-x30 and FP state; switch_to keeps
 * SP_EL0 and TPIDR_EL0; schedule() installs the TTBR0 and ASID of the user
 * task it switches to.
 */
void preempt_el0_irq_exit(struct trap_frame *tf)
{
    if (!reschedule_pending) {
        return;                 /* before preempt_init (#750) */
    }

    uint32_t cpu = cpu_id();
    if (!reschedule_pending[cpu].v || preempt_disabled[cpu].v) {
        return;
    }
    reschedule_pending[cpu].v = 0;

    /* schedule() may destroy a zombie task and keeps the caller's mask in
     * its switch window, so it runs with the DAIF a syscall has (#1439). */
    uint64_t daif_entry;
    __asm__ volatile("mrs %0, daif" : "=r"(daif_entry));
    uint64_t daif_task = arch_el0_syscall_daif(daif_entry, tf->spsr,
                                               task_runs_masked(task_current()));
#if defined(ENABLE_BOOT_TESTS)
    /* Still masked: no tick can set the flag again before this look. */
    count_if(&preempt_el0_counts.flag_set, reschedule_pending[cpu].v != 0);
#endif
    __asm__ volatile("msr daif, %0" :: "r"(daif_task) : "memory");
#if defined(ENABLE_BOOT_TESTS)
    if (!task_runs_masked(task_current())) {
        count_if(&preempt_el0_counts.calls, true);
        count_if(&preempt_el0_counts.masked, (daif_now() & PSR_I) != 0);
    }
#endif

    schedule();

    /* The task may be on another CPU now: `cpu` is stale. Mask again,
     * because restore_regs writes ELR and SPSR. A killed task does not
     * come back from schedule(). */
    __asm__ volatile("msr daif, %0" :: "r"(daif_entry) : "memory");
#if defined(ENABLE_BOOT_TESTS)
    /* All of DAIF: an FIQ or SError before the eret does the same damage. The
     * look at I catches a daif_entry that was read with IRQs open. */
    uint64_t daif_return = daif_now();
    count_if(&preempt_el0_counts.open_return,
             daif_return != daif_entry || !(daif_return & PSR_I));
#endif
}

#endif /* SECONDARY_PREEMPT */
