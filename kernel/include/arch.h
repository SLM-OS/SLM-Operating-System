/*
 * arch.h - Architecture-agnostic interface for SLM-OS
 *
 * Provides inline functions that abstract architecture-specific
 * operations (IRQ control, CPU halt, memory barriers). Platform
 * selection is via PLATFORM_X86_64 vs ARM64 at compile time.
 *
 * This header supplements (not replaces) platform.h (hardware addresses)
 * and spinlock.h (locking primitives). It provides the minimal set of
 * operations needed by shared kernel code without pulling in the full
 * platform-specific headers.
 */

#ifndef ARCH_H
#define ARCH_H

#include <stdint.h>
#include "platform.h"

/* ============================================================================
 * IRQ Control
 * ============================================================================ */

#if defined(PLATFORM_X86_64)

static inline void arch_irq_enable(void)
{
    __asm__ volatile("sti" ::: "memory");
}

static inline void arch_irq_disable(void)
{
    __asm__ volatile("cli" ::: "memory");
}

static inline int arch_irqs_enabled(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0" : "=r"(flags));
    return (flags & 0x200) != 0;  /* IF flag (bit 9) */
}

#else /* ARM64 */

/* On a PI5_FIQ_TIMER build the tick may arrive as FIQ, so "interrupts
 * off" masks I and F and "on" unmasks both (#1440, as irq_save and
 * sched_irq_save do). Other builds: I only. */
static inline void arch_irq_enable(void)
{
#if defined(PI5_FIQ_TIMER)
    __asm__ volatile("msr daifclr, #3" ::: "memory");
#else
    __asm__ volatile("msr daifclr, #2" ::: "memory");
#endif
}

static inline void arch_irq_disable(void)
{
#if defined(PI5_FIQ_TIMER)
    __asm__ volatile("msr daifset, #3" ::: "memory");
#else
    __asm__ volatile("msr daifset, #2" ::: "memory");
#endif
}

static inline int arch_irqs_enabled(void)
{
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    return (daif & (1 << 7)) == 0;  /* IRQ mask bit (bit 7 of DAIF) */
}

/* The DAIF an EL0 syscall runs with (#1439, el0_sync_handler): all four
 * bits (D, A, I, F) taken from the task's EL0 state in SPSR, so the
 * syscall runs with the DAIF a kernel task runs with.
 *
 * What a kernel task runs with, on every ARM64 build: task_create sets
 * context.daif = 0x080 (I only, task.c), switch_to restores it
 * (context.S), and task_entry_trampoline then clears I (I+F on a
 * PI5_FIQ_TIMER build; F is already clear), so D, A, I and F are all
 * open (DAIF 0x000). main.c also opens I+F on the primary before the
 * scheduler starts. EL0 is entered with SPSR 0 (EL0t, all four clear,
 * user_entry.S) and SLM-OS user code never writes DAIF, so the SPSR an
 * SVC saves has all four clear and the syscall gets 0x000 (the test
 * below checks it on the live system).
 *
 * Why opening F (and D, A) here is safe, Jetson included: it is no
 * window a kernel task does not already have. Every kernel task on
 * Jetson runs with F open, so el1_fiq_handler's GICv3 Group 0 path is
 * already reachable from any kernel code a task runs; a syscall is
 * kernel code a task runs. A is open in every kernel task too, so an
 * SError in a syscall goes to el1_serror_handler as it would in a
 * task. D masks only debug exceptions (breakpoints, watchpoints,
 * single step); SLM-OS programs none, and kernel tasks run with D open.
 *
 * S5 round 3 kept D, A and F masked here on the premise that kernel
 * tasks run with F masked; that premise was wrong (task.c's 0x080). A
 * kernel test (test_s5_syscall_infer_with_engine_lock_held) reads DAIF
 * inside a kernel task and inside the syscall, live and as saved by
 * switch_to while each is blocked, and requires them equal. */
#define ARCH_EL0_SYSCALL_DAIF_FROM_SPSR 0x3C0u   /* D A I F (bits 9..6) */

static inline uint64_t arch_el0_syscall_daif(uint64_t daif_entry, uint64_t spsr)
{
    return (daif_entry & ~(uint64_t)ARCH_EL0_SYSCALL_DAIF_FROM_SPSR)
         | (spsr & (uint64_t)ARCH_EL0_SYSCALL_DAIF_FROM_SPSR);
}

#if defined(ENABLE_BOOT_TESTS)
/* Boot-test kernels only (exceptions.c): the live DAIF of the last EL0
 * syscall, read after arch_el0_syscall_daif was applied, and its task. */
extern uint64_t el0_syscall_daif_for_test;
extern uint32_t el0_syscall_daif_task_for_test;
#endif

#endif

/* ============================================================================
 * CPU Halt / Idle
 * ============================================================================ */

#if defined(PLATFORM_X86_64)

static inline void arch_halt(void)
{
    __asm__ volatile("hlt");
}

static inline void arch_wait_for_event(void)
{
    __asm__ volatile("pause" ::: "memory");
}

#else /* ARM64 */

static inline void arch_halt(void)
{
    __asm__ volatile("wfi");
}

static inline void arch_wait_for_event(void)
{
    __asm__ volatile("wfe" ::: "memory");
}

#endif

/* ============================================================================
 * Memory Barriers
 * ============================================================================ */

#if defined(PLATFORM_X86_64)

/* x86-64 TSO model: stores are ordered, loads are ordered.
 * Only store-load reordering needs explicit fencing. */
#define arch_mb()   __asm__ volatile("mfence" ::: "memory")
#define arch_rmb()  __asm__ volatile("lfence" ::: "memory")
#define arch_wmb()  __asm__ volatile("sfence" ::: "memory")

#else /* ARM64 */

#define arch_mb()   __asm__ volatile("dmb ish" ::: "memory")
#define arch_rmb()  __asm__ volatile("dmb ishld" ::: "memory")
#define arch_wmb()  __asm__ volatile("dmb ishst" ::: "memory")

#endif

/* Compiler barrier (no hardware fence) */
#define arch_barrier() __asm__ volatile("" ::: "memory")

#endif /* ARCH_H */
