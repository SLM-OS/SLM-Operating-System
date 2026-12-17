/*
 * user_entry.S - EL0 Entry Trampoline for SLM-OS
 *
 * Transitions from the kernel EL (EL1h on QEMU/x86, EL2h with VHE
 * on Pi 5 / Jetson per #683) to EL0 via ERET.
 * Called from user_task_wrapper() in task.c after context switch
 * restores this task for the first time.
 *
 * KERN_ELR / KERN_SPSR (from el_regs.h) resolve to elr_el2/spsr_el2
 * on EL2 platforms so ERET reads the live exception state, not the
 * dormant EL1 registers. SPSR value with M[3:0]=0 means "return to
 * EL0t" regardless of which EL we ERET from.
 */

#include "el_regs.h"

/*
 * Forced interrupt for the #1580 tests (kernel/tests/test_syscall.c), boot-test
 * kernels only: empty in production images. The hook waits, with everything
 * masked, until an interrupt is pending. The last instruction then puts DAIF
 * back to what user_task_enter had, so if interrupts are open here the
 * pending one is taken at the next instruction, every time.
 */
#if defined(ENABLE_BOOT_TESTS)
.macro TEST_IRQ_WINDOW point
    sub     sp, sp, #48
    stp     x0, x1, [sp, #0]
    stp     x2, x30, [sp, #16]
    mrs     x3, daif
    str     x3, [sp, #32]
    msr     daifset, #0xf
    mov     w0, #\point
    bl      user_enter_window_for_test
    ldr     x3, [sp, #32]
    ldp     x2, x30, [sp, #16]
    ldp     x0, x1, [sp, #0]
    add     sp, sp, #48
    msr     daif, x3
.endm
#else
.macro TEST_IRQ_WINDOW point
.endm
#endif

.section .text

/*
 * user_task_enter(entry, stack_top, arg)
 *
 * Transitions to EL0 by setting up the return state and issuing ERET.
 *
 * Arguments:
 *   x0 = user entry point address (function pointer)
 *   x1 = user stack pointer (top of allocated stack)
 *   x2 = argument to pass to user function (in x0 at EL0)
 *
 * This function does not return — ERET transfers to EL0.
 * When the EL0 function wants to exit, it issues SVC #0 with x8=SYS_EXIT.
 */
.global user_task_enter
.type user_task_enter, %function
user_task_enter:
    /* The caller runs with interrupts on (task_entry_trampoline, #1047). An
     * exception taken from here on would overwrite ELR and SPSR with its own
     * return state: the ERET would enter EL0 at a kernel address, or return
     * into this function for ever (#1580). The SPSR below opens all four
     * again at EL0. DAIF writes need no ISB. */
    msr     daifset, #0xf

    /* Set up EL0 return state. KERN_ELR/KERN_SPSR resolve to *_EL2
     * on Pi 5 / Jetson (EL2h+VHE) and *_EL1 on QEMU/other (EL1h). */
    msr     KERN_ELR, x0        /* Entry point -> ELR (where ERET will jump) */
    TEST_IRQ_WINDOW 1
    mov     x3, #0x0            /* SPSR = EL0t: EL0, SP_EL0, interrupts enabled */
    msr     KERN_SPSR, x3
    TEST_IRQ_WINDOW 2
    msr     sp_el0, x1          /* User stack pointer */

    /* Pass argument in x0 for the user function */
    mov     x0, x2

    /* Clear all other registers to prevent kernel info leak */
    mov     x1, #0
    mov     x2, #0
    mov     x3, #0
    mov     x4, #0
    mov     x5, #0
    mov     x6, #0
    mov     x7, #0
    mov     x8, #0
    mov     x9, #0
    mov     x10, #0
    mov     x11, #0
    mov     x12, #0
    mov     x13, #0
    mov     x14, #0
    mov     x15, #0
    mov     x16, #0
    mov     x17, #0
    mov     x18, #0
    mov     x19, #0
    mov     x20, #0
    mov     x21, #0
    mov     x22, #0
    mov     x23, #0
    mov     x24, #0
    mov     x25, #0
    mov     x26, #0
    mov     x27, #0
    mov     x28, #0
    mov     x29, #0
    mov     x30, #0

    /* ISB ensures the KERN_ELR/KERN_SPSR writes above are observed by
     * the upcoming ERET (ARM ARM D1.21.1 — context-altering MSRs
     * require an ISB before the consuming exception-return
     * instruction). Without this, ERET may use stale SPSR/ELR and
     * immediately fault back with corrupted PSTATE. */
    isb

    /* Transition to EL0 */
    eret
.size user_task_enter, . - user_task_enter
