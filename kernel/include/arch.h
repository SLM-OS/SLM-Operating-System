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

/* The DAIF bits a task's own interrupt state covers: the bits
 * task_entry_trampoline unmasks at task entry and arch_irq_enable
 * unmasks, I and F on a PI5_FIQ_TIMER build, I alone elsewhere (#1047,
 * #1440). F stays masked for kernel code on every other build: Jetson's
 * el1_fiq_handler is the GICv3 Group 0 path, and no task opens it. */
#if defined(PI5_FIQ_TIMER)
#define ARCH_TASK_DAIF_BITS 0xC0u   /* I (bit 7) + F (bit 6) */
#else
#define ARCH_TASK_DAIF_BITS 0x80u   /* I (bit 7) */
#endif

/* The DAIF an EL0 syscall runs with (#1439, el0_sync_handler): the
 * exception's entry DAIF with only ARCH_TASK_DAIF_BITS taken from the
 * task's EL0 state (SPSR). EL0 runs with F clear, so copying F too
 * would unmask FIQs in the kernel on builds where no task runs with F
 * open (S5 round 3, D3). Kernel test test_s5_el0_syscall_daif. */
static inline uint64_t arch_el0_syscall_daif(uint64_t daif_entry, uint64_t spsr)
{
    return (daif_entry & ~(uint64_t)ARCH_TASK_DAIF_BITS)
         | (spsr & (uint64_t)ARCH_TASK_DAIF_BITS);
}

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
