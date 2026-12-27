/*
 * exceptions.c - Exception handlers for SLM-OS
 *
 * C handlers called from vectors.S
 */

#include "gic.h"
#include "timer.h"
#include "uart.h"
#include "debug.h"
#include "task.h"
#include "sched.h"
#include "smp.h"
#include "platform.h"
#include "ncmem.h"
#include "trap.h"
#include "syscall.h"
#include "slot_trace.h"
#include "fault_dump.h"
#include "exec_probe.h"
#include "arch.h"
#include "uaccess.h"
#include <stdint.h>

/* Timer IRQ numbers — Generic Timer PPIs.
 *
 * Which one a given platform uses depends on the EL the kernel runs at:
 *   - HYP_PHYS_TIMER_IRQ (PPI 26 / CNTHP) — Pi 5 at EL2/VHE (#683).
 *   - VIRT_TIMER_IRQ     (PPI 27 / CNTV)  — historical EL1 fallback.
 *   - PHYS_TIMER_IRQ     (PPI 30 / CNTP)  — QEMU + Jetson + x86.
 *
 * platform.h pins TIMER_IRQ to one of these per platform; this dispatch
 * accepts all three so the same IRQ vector handles every case.
 */
#define HYP_PHYS_TIMER_IRQ  26  /* Hyp Physical Timer PPI 10 (CNTHP) */
#define VIRT_TIMER_IRQ      27  /* Virtual timer PPI 11 (CNTV) */
#define PHYS_TIMER_IRQ      30  /* Non-secure physical timer PPI 14 (CNTP) */

/*
 * Decode exception class from ESR_EL1
 */
static const char *decode_ec(uint32_t ec)
{
    switch (ec) {
    case 0x00: return "Unknown";
    case 0x15: return "SVC (AArch64)";
    case 0x20: return "Instruction Abort (lower EL)";
    case 0x21: return "Instruction Abort (same EL)";
    case 0x22: return "PC alignment fault";
    case 0x24: return "Data Abort (lower EL)";
    case 0x25: return "Data Abort (same EL)";
    case 0x26: return "SP alignment fault";
    case 0x2C: return "Trapped FP exception";
    case 0x3C: return "BRK instruction";
    default:   return "Reserved/Other";
    }
}

/*
 * Decode Data/Instruction Fault Status Code (DFSC/IFSC)
 * Bits [5:0] of ESR_EL1 for data/instruction aborts
 */
static const char *decode_fault_status(uint32_t fsc)
{
    switch (fsc & 0x3F) {
    /* Address size faults */
    case 0x00: return "Address size fault, level 0";
    case 0x01: return "Address size fault, level 1";
    case 0x02: return "Address size fault, level 2";
    case 0x03: return "Address size fault, level 3";

    /* Translation faults (page not mapped) */
    case 0x04: return "Translation fault, level 0";
    case 0x05: return "Translation fault, level 1";
    case 0x06: return "Translation fault, level 2";
    case 0x07: return "Translation fault, level 3";

    /* Access flag faults */
    case 0x08: return "Access flag fault, level 0";
    case 0x09: return "Access flag fault, level 1";
    case 0x0A: return "Access flag fault, level 2";
    case 0x0B: return "Access flag fault, level 3";

    /* Permission faults */
    case 0x0C: return "Permission fault, level 0";
    case 0x0D: return "Permission fault, level 1";
    case 0x0E: return "Permission fault, level 2";
    case 0x0F: return "Permission fault, level 3";

    /* Synchronous external aborts */
    case 0x10: return "Synchronous external abort, level 0";
    case 0x11: return "Synchronous external abort, level 1";
    case 0x12: return "Synchronous external abort, level 2";
    case 0x13: return "Synchronous external abort, level 3";
    case 0x14: return "Synchronous external abort on translation table walk";

    /* Other faults */
    case 0x21: return "Alignment fault";
    case 0x30: return "TLB conflict abort";
    case 0x31: return "Unsupported atomic hardware update";

    default:   return "Unknown fault status";
    }
}

/*
 * Check if exception class is a data abort
 */
static inline int is_data_abort(uint32_t ec)
{
    return (ec == 0x24 || ec == 0x25);
}

/*
 * Check if exception class is an instruction abort
 */
static inline int is_instruction_abort(uint32_t ec)
{
    return (ec == 0x20 || ec == 0x21);
}

/*
 * Handle page fault (data abort or instruction abort)
 * Provides detailed fault information before panic
 */
static void handle_page_fault(struct trap_frame *tf, uint64_t esr, uint64_t far,
                              uint32_t ec, int is_data)
{
    uint32_t fsc = esr & 0x3F;          /* Fault Status Code (bits 5:0) */
    int is_write = (esr >> 6) & 1;      /* WnR bit (bit 6) - data aborts only */
    int is_cm = (esr >> 8) & 1;         /* CM bit - cache maintenance */

    /* Get current task info */
    struct task *current = task_current();
    uint32_t task_id = current ? current->id : 0xFFFFFFFF;
    const char *task_name = current ? current->name : "<none>";
    uint32_t current_cpu = cpu_id();

    /* This CPU runs no task any more, on any platform: take it out of
     * placement before the dump, which takes a while (#1692). CPU 0 is left
     * out because the system ends with it, and because it can fault before
     * its MMU is on, where atomics fault again. */
    if (current_cpu != 0) {
        smp_set_cpu_online(current_cpu, false);
    }

    uart_puts("\n\n");
    uart_puts("*********************************\n");
    uart_puts("***       PAGE FAULT          ***\n");
    uart_puts("*********************************\n\n");

    /* Fault type */
    if (is_data) {
        uart_printf("Type:    Data Abort (%s)\n",
                    is_write ? "WRITE" : "READ");
    } else {
        uart_puts("Type:    Instruction Abort (FETCH)\n");
    }

    /* Fault address and reason */
    uart_printf("Address: 0x%lx\n", far);
    uart_printf("Reason:  %s\n", decode_fault_status(fsc));

    /* Task context */
    uart_puts("\nTask Context:\n");
    uart_printf("  Task ID:   %lu\n", task_id);
    uart_printf("  Task Name: %s\n", task_name);
    uart_printf("  CPU:       %lu\n", current_cpu);

    /* Instruction that caused the fault */
    uart_puts("\nFault Location:\n");
    uart_printf("  ELR (PC):  0x%lx\n", tf->elr);

    /* Raw register values for debugging */
    uart_puts("\nRaw Exception State:\n");
    uart_printf("  ESR_EL1:   0x%lx\n", esr);
    uart_printf("  EC:        0x%x (%s)\n", ec, decode_ec(ec));
    uart_printf("  FSC:       0x%x\n", fsc);
    if (is_data) {
        uart_printf("  WnR:       %d (%s)\n", is_write,
                    is_write ? "write" : "read");
        if (is_cm) {
            uart_puts("  Note:      Fault during cache maintenance op\n");
        }
    }
    uart_printf("  SPSR_EL1:  0x%lx\n", tf->spsr);

    /* General-purpose register dump.
     *
     * Useful for any post-mortem where the fault address alone is
     * ambiguous: figuring out which value an `ldr [base, #imm]` was
     * dereferencing, which Rust / C error code is in x0, what the
     * call chain was via x29 (frame pointer) and x30 (link
     * register), etc. The trap-frame layout already saves all 31
     * GPRs on every exception entry — we just hadn't been printing
     * them. Cheap (one printf per pair, no allocation) and only
     * runs on the panic path.
     *
     * Layout:
     *   x0..x18    — caller-saved + scratch + IPC (x16=ip0, x17=ip1, x18=PR)
     *   x19..x28   — callee-saved (preserved across function calls;
     *                if any of these is wrong on a fault, suspect a
     *                callee that violated AAPCS or stack corruption)
     *   x29 (FP)   — frame pointer chain; back-trace by walking [fp]
     *   x30 (LR)   — return address of the caller
     */
    uart_puts("\nGeneral Purpose Registers:\n");
    uart_printf("  x0 =0x%016lx  x1 =0x%016lx  x2 =0x%016lx  x3 =0x%016lx\n",
                tf->x0, tf->x1, tf->x2, tf->x3);
    uart_printf("  x4 =0x%016lx  x5 =0x%016lx  x6 =0x%016lx  x7 =0x%016lx\n",
                tf->x4, tf->x5, tf->x6, tf->x7);
    uart_printf("  x8 =0x%016lx  x9 =0x%016lx  x10=0x%016lx  x11=0x%016lx\n",
                tf->x8, tf->x9, tf->x10, tf->x11);
    uart_printf("  x12=0x%016lx  x13=0x%016lx  x14=0x%016lx  x15=0x%016lx\n",
                tf->x12, tf->x13, tf->x14, tf->x15);
    uart_printf("  x16=0x%016lx  x17=0x%016lx  x18=0x%016lx  x19=0x%016lx\n",
                tf->x16, tf->x17, tf->x18, tf->x19);
    uart_printf("  x20=0x%016lx  x21=0x%016lx  x22=0x%016lx  x23=0x%016lx\n",
                tf->x20, tf->x21, tf->x22, tf->x23);
    uart_printf("  x24=0x%016lx  x25=0x%016lx  x26=0x%016lx  x27=0x%016lx\n",
                tf->x24, tf->x25, tf->x26, tf->x27);
    uart_printf("  x28=0x%016lx  x29=0x%016lx  x30=0x%016lx\n",
                tf->x28, tf->x29, tf->x30);

    /* Stack-canary inventory for every live task. Each task's stack
     * has a magic pattern written near the bottom at create time
     * (`task_canary_init`). A broken canary on the faulting task
     * means its stack overflowed — and on a register-corruption-
     * looking fault (zeroed callee-saved regs, garbage frame
     * pointer) overflow into the adjacent task->context save area
     * is exactly the mechanism we'd expect.
     *
     * The `_unlocked` variant skips the task-table spinlock since
     * we may already hold it from the faulting task's context;
     * trades cross-CPU consistency for the ability to print at
     * all from the exception handler. */
    uart_puts("\nStack Canaries:\n");
    int broken = task_canary_check_all_unlocked();
    if (broken == 0) {
        uart_puts("  (all task stacks intact)\n");
    } else {
        uart_printf("  %d task(s) with broken canaries — see lines above\n",
                    broken);
    }

#if defined(PLATFORM_RASPI5)
    /* On Pi 5 the fault halt is cleaner via PSCI CPU_OFF than an
     * in-kernel WFI loop: PSCI hands the core to EL3/TF-A which
     * gates it from further instructions, so subsequent attempts
     * to dispatch work to this CPU cleanly fail (the CPU is
     * power-gated, not idling half-halted in a WFI that SEV
     * might technically wake). The supervisor on CPU 0
     * (cpu_supervisor.c, #216) finds the CPU off, settles its
     * tasks and starts it again; it can do that only because the
     * CPU is really off.
     *
     * Not extended to Jetson / QEMU yet — their recovery stories
     * differ and need their own validation. */
    if (current_cpu == 0) {
        uart_puts("\nCPU 0 faulted — system unable to continue "
                  "(PSCI-offing the boot CPU means no supervisor "
                  "can resurrect it).\n");
    } else {
        /* Cast to unsigned long for %lu — current_cpu is uint32_t
         * but our uart_printf is variadic; passing a 32-bit value
         * to %lu reads extra bytes from the arg register on
         * strict implementations. */
        uart_printf("\nCPU %lu offlining via PSCI — remaining CPUs "
                    "continue. cpu_supervisor decides on a restart.\n",
                    (unsigned long)current_cpu);
    }
    /* The dump is complete: let another CPU's dump start. */
    fault_dump_end();
    psci_cpu_off();
#endif

    uart_puts("\nSystem halted.\n");
    fault_dump_end();

    /* Fall-back halt: reached only if the platform doesn't support
     * PSCI CPU_OFF or PSCI returned unexpectedly. */
    while (1) {
        __asm__ volatile("wfi");
    }
}

/*
 * EL1 Synchronous exception handler
 */
void el1_sync_handler(struct trap_frame *tf)
{
    uint64_t esr, far;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el1" : "=r"(far));

    uint32_t ec = (esr >> 26) & 0x3F;

    /* A fault in one of the unprivileged accesses of copy_from_user() or
     * copy_to_user(): the caller's pointer was bad. The routine continues at
     * its fixup address and returns an error (uaccess.h, ADR 0019 3.2). No
     * other kernel instruction is forgiven a fault. */
    if (user_copy_fixup(tf, esr, far)) {
        return;
    }

#if defined(ENABLE_BOOT_TESTS)
    /* A test's expected fault (exec_probe.h): a permission fault, level 0-3,
     * on an instruction fetch or a write (WnR, bit 6). */
    const bool refused_write = is_data_abort(ec) && (esr & (1U << 6)) != 0;
    if ((is_instruction_abort(ec) || refused_write) && (esr & 0x3C) == 0x0C &&
        exec_probe_take(far, refused_write, &tf->elr)) {
        return;
    }
#endif

    /* Every other EL1 synchronous exception ends in a dump and a halt. Mask
     * IRQs and take the dump lock first, so the SLOT_TRACE lines below
     * and the page-fault or panic dump stay together (fault_dump.h). A
     * fault inside this CPU's own dump gets one line and no new dump. */
    __asm__ volatile("msr daifset, #0xF");
    if (fault_dump_begin() == FAULT_DUMP_NESTED) {
        fault_dump_nested_halt("fault", tf->elr, esr, far);
    }

#if defined(CONFIG_SLOT_TRACE)
    /* #1213 slot trace: the first EL1 synchronous exception dumps every
     * CPU's ring before anything else runs (a normal test run takes
     * none). */
    uart_printf_unlocked("\nSLOTTRACE-FAULT EL1 sync: cpu=%u esr=0x%lx far=0x%lx "
                         "elr=0x%lx x19=0x%lx x30=0x%lx\n",
                         cpu_id(), (unsigned long)esr, (unsigned long)far,
                         (unsigned long)tf->elr, (unsigned long)tf->x19,
                         (unsigned long)tf->x30);
    slot_trace_dump("el1_sync", esr, far, tf->elr);
#endif

    /* Handle page faults specially for better diagnostics */
    if (is_data_abort(ec)) {
        /* Disable interrupts */
        __asm__ volatile("msr daifset, #0xF");
        handle_page_fault(tf, esr, far, ec, 1);
        /* Never returns */
    }

    if (is_instruction_abort(ec)) {
        /* Disable interrupts */
        __asm__ volatile("msr daifset, #0xF");
        handle_page_fault(tf, esr, far, ec, 0);
        /* Never returns */
    }

    /* All other synchronous exceptions: the panic goes on in the dump begun
     * above. */
    panic_in_dump("EL1 Synchronous Exception\n\n"
                  "  EC:    0x%x (%s)\n"
                  "  ESR:   0x%lx\n"
                  "  FAR:   0x%lx\n"
                  "  ELR:   0x%lx\n"
                  "  SPSR:  0x%lx",
                  ec, decode_ec(ec), esr, far, tf->elr, tf->spsr);
}

/*
 * EL1 IRQ handler
 *
 * Called for all IRQs. Identifies the source and dispatches.
 */
void el1_irq_handler(void)
{
    /* Acknowledge interrupt. EOIs below write back the whole IAR value:
     * on GICv2 an SGI's IAR carries its source CPU, which the EOI must
     * repeat (gic.h, #1396); for every other interrupt iar == irq. */
    uint32_t iar = gic_acknowledge();
    uint32_t irq = GIC_IAR_INTID(iar);

    /* Spurious interrupt? */
    if (irq == 1023) {
        return;
    }

    /* Dispatch based on IRQ number */
    switch (irq) {
    case HYP_PHYS_TIMER_IRQ:
    case VIRT_TIMER_IRQ:
    case PHYS_TIMER_IRQ: {
        /*
         * For timer interrupt, we must signal EOI BEFORE calling the handler
         * because timer_handler() -> scheduler_tick() -> schedule() may
         * context switch to a different task and never return here.
         *
         * If we don't signal EOI before the switch, the GIC will think
         * the interrupt is still being handled and won't deliver more
         * timer interrupts to this CPU.
         */
        /* Diagnostic-only counter — increments on every timer IRQ
         * entry across all CPUs. Use __atomic_fetch_add so the count
         * is correct under SMP contention; a plain RMW would lose
         * increments and silently skew the diag value. */
        static volatile uint32_t timer_irq_entered;
        __atomic_fetch_add(&timer_irq_entered, 1, __ATOMIC_RELAXED);
        gic_end_interrupt(iar);
        timer_handler();
        return;  /* EOI already done, don't do it again */
    }

    case SGI_RESCHED:
        /* Cross-CPU wake from smp_notify_cpu() (#1396). If this CPU was
         * in WFI, the pending SGI ended it. It may instead have been
         * running: a task, or the idle loop outside WFI. The handler
         * counts the SGI and sets smp_wake_sgi_seen[cpu], so the idle
         * loop skips its next WFI and its yield() picks up the queued
         * task; a running task picks it up at its next schedule(). */
        gic_end_interrupt(iar);
        smp_resched_sgi_handler();
        return;

#if defined(PLATFORM_RASPI5)
    case UART_IRQ:
        gic_end_interrupt(iar);
        uart_irq_handler();
        return;
#endif

    default: {
        /* Check the driver-registered handler table for SPIs whose
         * IRQ number isn't known at compile time (virtio-mmio
         * devices, etc.). EOI first so the handler doesn't have to
         * know it's running in IRQ context — matches the timer-case
         * pattern above. */
        gic_handler_fn h = gic_lookup_handler(irq);
        if (h) {
            gic_end_interrupt(iar);
            h();
            return;
        }
        /*
         * No handler. Print once, then mask this INTID at the GIC so
         * a level-high source left asserted by earlier boot software
         * cannot storm us (found on the former kexec boot: a stale
         * Tegra234 xudc IRQ, SPI 166 / INTID 198, #750). Subsequent
         * reassertion remains pending at the distributor but never
         * propagates to a CPU; if a driver ever does register a handler for
         * this INTID it will need to gic_enable_irq() it first. Self-heals
         * every "firmware left it on, SLM-OS doesn't claim it" case.
         */
        uart_printf("[IRQ] Unhandled IRQ %u — masking at GIC\n", irq);
        gic_disable_irq(irq);
        break;
    }
    }

    /* Signal end of interrupt */
    gic_end_interrupt(iar);
}

/*
 * EL1 FIQ handler (issue #99 Phase 1 diagnostic).
 *
 * Prior to this change, el1_fiq was `b hang` — a silent black hole.
 * On GICv2 with Security Extensions, non-secure writes to GICD_IGROUPR
 * cannot promote interrupts from Group 0 to Group 1 (this is the root
 * cause we're probing: timer IRQs may be arriving here as FIQ because
 * the IGROUPR writes in boot.S were silently ignored).
 *
 * Read GICC_AIAR (Group 0 ACK) to capture the FIQ source and EOI it.
 * Record the IRQ number in the diag NC trace (see diag_pi5.h) so the
 * `diag` shell command can show what's arriving as FIQ.
 */
void el1_fiq_handler(struct trap_frame *tf)
{
    (void)tf;

    #define GIC_IAR_IRQ_MASK   0x3FFu
    #define GIC_IAR_SPURIOUS   0x3FFu

#if defined(PLATFORM_RASPI5)
    /* GICv2: GICC_AIAR reads the pending Group 0 interrupt. */
    volatile uint32_t *aiar =
        (volatile uint32_t *)(GIC_CPU_BASE + 0x20UL);
    volatile uint32_t *aeoir =
        (volatile uint32_t *)(GIC_CPU_BASE + 0x24UL);

    uint32_t irq = *aiar;
    uint32_t irq_num = irq & GIC_IAR_IRQ_MASK;

#if defined(PI5_IRQ_DIAG)
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    /* cpu_logical_map[] lookup — Jetson dual-cluster safe (#647). */
    int cpu = cpu_logical_id(mpidr);
    if (cpu >= 0 && cpu < (int)MAX_CPUS) {
        *(volatile uint32_t *)(NC_MEM_BASE + 0xFFE0UL + cpu * 4) =
            0xD0000000u | irq_num;
    }
#endif

#if defined(PI5_FIQ_TIMER)
    /* #1440 evidence: count timer PPIs (26 CNTHP, the EL2/VHE tick; 30
     * CNTP) that arrive here as FIQ, per CPU. `test_s5_irqsave_section_blocks_tick`
     * prints them next to sched_diag[].tick. */
    if (irq_num == 26 || irq_num == 30) {
        uint64_t fiq_mpidr;
        __asm__ volatile("mrs %0, mpidr_el1" : "=r"(fiq_mpidr));
        int fiq_cpu = cpu_logical_id(fiq_mpidr);
        if (fiq_cpu >= 0 && fiq_cpu < (int)MAX_CPUS) {
            sched_diag[fiq_cpu].fiq_tick++;
        }
    }
    if (irq_num == 30) {
        *aeoir = irq;
        timer_handler();
        return;
    }
#endif

    if (irq_num != GIC_IAR_SPURIOUS) {
        *aeoir = irq;
    }

#elif GIC_VERSION == 3
    /* GICv3: Group 0 interrupts are acknowledged via ICC_IAR0_EL1
     * (redirected to ICC_IAR0_EL2 under VHE) and completed via
     * ICC_EOIR0_EL1. This path fires when timer PPI 30 (or CNTHP
     * PPI 26) is in Group 0 and FIQ delivery reaches this EL. */
    uint64_t irq_raw;
    __asm__ volatile("mrs %0, ICC_IAR0_EL1" : "=r"(irq_raw));
    uint32_t irq_num = (uint32_t)(irq_raw & GIC_IAR_IRQ_MASK);

    /* timdiag diagnostic hook: record FIQ source for the test harness */
    {
        extern volatile uint32_t timdiag_fiq_count;
        extern volatile uint32_t timdiag_fiq_irqnum;
        timdiag_fiq_count++;
        timdiag_fiq_irqnum = irq_num;
    }

    if (irq_num == 30 || irq_num == 26) {
        /* Timer PPI (physical or hypervisor). EOI before handler so the
         * GIC re-prioritizes if a nested FIQ arrives. */
        __asm__ volatile("msr ICC_EOIR0_EL1, %0" :: "r"(irq_raw));
        __asm__ volatile("isb" ::: "memory");
        timer_handler();
        return;
    }

    if (irq_num != GIC_IAR_SPURIOUS) {
        __asm__ volatile("msr ICC_EOIR0_EL1, %0" :: "r"(irq_raw));
        __asm__ volatile("isb" ::: "memory");
    }

#else
    (void)tf;
#endif

    #undef GIC_IAR_IRQ_MASK
    #undef GIC_IAR_SPURIOUS
}

/*
 * EL1 SError handler
 */
void el1_serror_handler(struct trap_frame *tf)
{
    uint64_t esr;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));

    /* As in el1_sync_handler(), so that the line for an SError inside a dump
     * says where the dump was. An SError sets no FAR. */
    __asm__ volatile("msr daifset, #0xF");
    if (fault_dump_begin() == FAULT_DUMP_NESTED) {
        fault_dump_nested_halt("SError", tf->elr, esr, 0);
    }
    panic_in_dump("EL1 SError (Asynchronous Exception)\n\n"
                  "  ESR:   0x%lx\n"
                  "  ELR:   0x%lx\n"
                  "  SPSR:  0x%lx",
                  esr, tf->elr, tf->spsr);
}

/* ============================================================================
 * EL0 Exception Handlers (Phase 5 M4)
 *
 * These handle exceptions from user-mode (EL0) tasks.
 * Key difference from EL1 handlers: faults terminate the task
 * instead of panicking the kernel.
 * ============================================================================ */

/*
 * Handle a user-mode fault.
 *
 * Logs diagnostic info and terminates the faulting task.
 * The kernel continues running — only the faulting task is affected.
 */
static void handle_user_fault(struct trap_frame *tf, uint64_t esr,
                              uint64_t far, uint32_t ec)
{
    struct task *t = task_current();
    const char *task_name = t ? t->name : "unknown";

    uart_printf("\r\n[USER FAULT] Component '%s' terminated\r\n", task_name);
    uart_printf("  Type:    %s\r\n", decode_ec(ec));
    uart_printf("  ELR:     0x%lx\r\n", (unsigned long)tf->elr);
    uart_printf("  ESR:     0x%lx\r\n", (unsigned long)esr);
    if (is_data_abort(ec) || is_instruction_abort(ec)) {
        uart_printf("  FAR:     0x%lx\r\n", (unsigned long)far);
    }
    uart_printf("  SPSR:    0x%lx\r\n", (unsigned long)tf->spsr);

    /* Terminate the task (does NOT panic the kernel) */
    task_exit();
    /* Never reached — schedule() switches to another task */
}

/*
 * EL0 Synchronous exception handler.
 *
 * Dispatches SVC (syscalls) to the syscall table.
 * All other synchronous exceptions (data abort, instruction abort,
 * illegal instruction, etc.) terminate the task.
 *
 * #683 PR-5 (EL2/VHE): with the kernel at EL2h+TGE on Pi 5, EL0 sync
 * exceptions take the lower-EL AArch64 sync vector at VBAR_EL2 + 0x400
 * — the same `el0_sync` slot used at EL1h on QEMU. The `mrs *_el1`
 * accesses below redirect to `*_EL2` under HCR_EL2.E2H=1 (ESR/FAR are
 * on the VHE redirect list per ARM ARM D13.2.1), so this handler is
 * VHE-correct without source changes.
 */
#if defined(ENABLE_BOOT_TESTS)
/* Last EL0 syscall's live DAIF and the task that made it (boot tests). */
uint64_t el0_syscall_daif_for_test;
uint32_t el0_syscall_daif_task_for_test;
#endif

void el0_sync_handler(struct trap_frame *tf)
{
    uint64_t esr, far;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el1" : "=r"(far));

    uint32_t ec = (esr >> 26) & 0x3F;

    if (ec == 0x15) {
        /* SVC from AArch64 EL0 — dispatch syscall.
         *
         * The exception masked D, A, I and F; the syscall runs with the
         * DAIF a kernel task started on this task's CPU runs with instead
         * (#1439; arch_el0_syscall_daif in arch.h, where the kernel-task
         * DAIF and the Jetson FIQ argument are written out): D, A and F
         * from the task's EL0 state in SPSR, and I from SPSR too unless
         * the task runs masked by design (task_runs_masked, set where
         * task_entry_unmasks_irq() is false: secondaries of a Pi 5 or
         * Jetson build without SECONDARY_PREEMPT or PI5_FIQ_TIMER), when
         * the exception's I mask is kept. EL0 runs with all four clear,
         * so the syscall gets 0x000, or 0x080 for a masked task, as a
         * kernel task there would. A syscall may run a whole inference
         * and take runtime locks that tasks hold with IRQs on
         * (ENGINE_LOCK, OPS_LOCK, the model registry): with IRQs masked
         * it spun in lock_yielding without yielding, and a holder
         * preempted on this CPU never ran again (the #1093 shape). With
         * them on it yields and sleeps like any task, and the CPU's tick
         * preempts it. A masked task's syscall keeps I masked and still
         * yields: lock_yielding tests irq::task_irqs_on()
         * (runtime/src/sync.rs), which is true for a task_runs_masked
         * task, so it yields as in the task's own code; such a task is
         * descheduled only at its own yields, as everywhere else. The
         * trap frame is saved, so a nested exception cannot lose
         * ELR/SPSR; the DAIF the exception left is restored before
         * restore_regs writes ELR/SPSR back and erets. */
        uint64_t daif_entry;
        __asm__ volatile("mrs %0, daif" : "=r"(daif_entry));
        uint64_t daif_task = arch_el0_syscall_daif(daif_entry, tf->spsr,
                                                   task_runs_masked(task_current()));
        __asm__ volatile("msr daif, %0" :: "r"(daif_task) : "memory");
#if defined(ENABLE_BOOT_TESTS)
        {
            /* Boot-test kernels only: the DAIF this syscall runs with,
             * read back from the register, for
             * test_s5_syscall_infer_with_engine_lock_held. */
            uint64_t daif_now;
            struct task *self = task_current();
            __asm__ volatile("mrs %0, daif" : "=r"(daif_now));
            __atomic_store_n(&el0_syscall_daif_for_test, daif_now, __ATOMIC_RELAXED);
            __atomic_store_n(&el0_syscall_daif_task_for_test, self ? self->id : 0u,
                             __ATOMIC_RELEASE);
        }
#endif
        syscall_dispatch(tf);
        __asm__ volatile("msr daif, %0" :: "r"(daif_entry) : "memory");
        return;  /* restore_regs + eret returns to EL0 */
    }

    /* All other EL0 synchronous exceptions are faults */
    handle_user_fault(tf, esr, far, ec);
}

/*
 * EL0 SError handler.
 *
 * Asynchronous external abort from EL0 — terminate the task.
 */
void el0_serror_handler(struct trap_frame *tf)
{
    uint64_t esr;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    handle_user_fault(tf, esr, 0, 0x2F);
}
