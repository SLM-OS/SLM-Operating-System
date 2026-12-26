/*
 * context.S - Context switch for SLM-OS (ARM64)
 *
 * Saves and restores CPU state for task switching.
 */

.section .text

/*
 * switch_to(old, new)
 *
 * Arguments:
 *   x0 = pointer to old task (struct task*), or NULL if first switch
 *   x1 = pointer to new task (struct task*)
 *
 * Saves callee-saved registers, the registers EL0 owns (SP_EL0, TPIDR_EL0)
 * and FPU/SIMD state to old task's context, then restores from new task's
 * context.
 *
 * The struct task and struct cpu_context offsets used below
 * (TASK_CONTEXT_OFFSET, CTX_*) come from task_layout.h, which task.h
 * pins to the C structs with _Static_assert.
 */

#include "task_layout.h"
#ifndef CTX_DAIF
#error "task_layout.h: ARM64 CTX_* offsets not selected"
#endif

.global switch_to
.type switch_to, @function
switch_to:
    /*
     * If old task is NULL, skip saving (first switch)
     */
    cbz     x0, .Lrestore

    /*
     * Save old task's context
     */
    add     x2, x0, #TASK_CONTEXT_OFFSET    /* x2 = &old->context */

    /* Save callee-saved general purpose registers */
    stp     x19, x20, [x2, #CTX_X19]
    stp     x21, x22, [x2, #CTX_X21]
    stp     x23, x24, [x2, #CTX_X23]
    stp     x25, x26, [x2, #CTX_X25]
    stp     x27, x28, [x2, #CTX_X27]
    stp     x29, x30, [x2, #CTX_X29]

    /* Save stack pointer, and the two per-CPU registers that EL0 code owns
     * (#1562). The exception frame does not hold them, so this is the only
     * copy a user task has while it is off the CPU. Done for every task:
     * a kernel task carries the 0 its context was created with, so no
     * task's value stays behind for the next one. */
    mov     x3, sp
    mrs     x4, sp_el0
    stp     x3, x4, [x2, #CTX_SP]           /* CTX_SP_EL0 is the second slot */
    mrs     x3, tpidr_el0
    str     x3, [x2, #CTX_TPIDR_EL0]

    /* Save FPU/SIMD registers (eager save for SLM workloads) */
    add     x3, x2, #CTX_V0
    stp     q0,  q1,  [x3, #0x00]
    stp     q2,  q3,  [x3, #0x20]
    stp     q4,  q5,  [x3, #0x40]
    stp     q6,  q7,  [x3, #0x60]
    stp     q8,  q9,  [x3, #0x80]
    stp     q10, q11, [x3, #0xA0]
    stp     q12, q13, [x3, #0xC0]
    stp     q14, q15, [x3, #0xE0]
    stp     q16, q17, [x3, #0x100]
    stp     q18, q19, [x3, #0x120]
    stp     q20, q21, [x3, #0x140]
    stp     q22, q23, [x3, #0x160]
    stp     q24, q25, [x3, #0x180]
    stp     q26, q27, [x3, #0x1A0]
    stp     q28, q29, [x3, #0x1C0]
    stp     q30, q31, [x3, #0x1E0]

    /* Save FPCR and FPSR */
    mrs     x3, fpcr
    str     x3, [x2, #CTX_FPCR]
    mrs     x3, fpsr
    str     x3, [x2, #CTX_FPSR]

    /* Save DAIF (interrupt mask state) */
    mrs     x3, daif
    str     x3, [x2, #CTX_DAIF]

.Lrestore:
    /*
     * Restore new task's context.
     *
     * DAIF restore is deferred to the END of this sequence — just before
     * `ret` — because restoring it early opens a race where a timer IRQ
     * can fire while SP / GPRs / FPU are still being loaded. The IRQ's
     * save_regs would push onto stale SP and trash memory. The previous
     * code restored DAIF first; on Pi 5 with tasks running with
     * DAIF.I=0 (required so timer IRQs can drive preemption at all),
     * this race manifested as deterministic corruption a few ticks into
     * shell execution (issue #57, commit ac46e40 identified this
     * exact problem).
     *
     * Until then the window runs with the OUTGOING task's DAIF, which is
     * not always masked: schedule() ends its rq_lock section, restoring
     * its caller's DAIF, before it calls switch_to. A caller that had IRQs
     * open has them open here too: for example an ordinary task that calls
     * yield() (tasks are unmasked at entry, #1047), idle's own yield(), or
     * the resched trampoline. An IRQ taken then does not switch tasks,
     * because schedule() has set preempt_disabled for this CPU, and its
     * trap frame saves and restores the general and FP/SIMD registers this
     * code uses.
     */
    add     x2, x1, #TASK_CONTEXT_OFFSET    /* x2 = &new->context */

    /* Restore FPCR and FPSR */
    ldr     x3, [x2, #CTX_FPCR]
    msr     fpcr, x3
    ldr     x3, [x2, #CTX_FPSR]
    msr     fpsr, x3

    /* Restore FPU/SIMD registers */
    add     x3, x2, #CTX_V0
    ldp     q0,  q1,  [x3, #0x00]
    ldp     q2,  q3,  [x3, #0x20]
    ldp     q4,  q5,  [x3, #0x40]
    ldp     q6,  q7,  [x3, #0x60]
    ldp     q8,  q9,  [x3, #0x80]
    ldp     q10, q11, [x3, #0xA0]
    ldp     q12, q13, [x3, #0xC0]
    ldp     q14, q15, [x3, #0xE0]
    ldp     q16, q17, [x3, #0x100]
    ldp     q18, q19, [x3, #0x120]
    ldp     q20, q21, [x3, #0x140]
    ldp     q22, q23, [x3, #0x160]
    ldp     q24, q25, [x3, #0x180]
    ldp     q26, q27, [x3, #0x1A0]
    ldp     q28, q29, [x3, #0x1C0]
    ldp     q30, q31, [x3, #0x1E0]

    /* Restore stack pointer, SP_EL0 and TPIDR_EL0. The kernel runs on
     * SP_ELx and uses neither EL0 register; the ERET to EL0 synchronizes
     * them, so no ISB here. */
    ldp     x3, x4, [x2, #CTX_SP]
    mov     sp, x3
    msr     sp_el0, x4
    ldr     x3, [x2, #CTX_TPIDR_EL0]
    msr     tpidr_el0, x3

    /* Restore callee-saved general purpose registers */
    ldp     x19, x20, [x2, #CTX_X19]
    ldp     x21, x22, [x2, #CTX_X21]
    ldp     x23, x24, [x2, #CTX_X23]
    ldp     x25, x26, [x2, #CTX_X25]
    ldp     x27, x28, [x2, #CTX_X27]
    ldp     x29, x30, [x2, #CTX_X29]

    /* Restore DAIF last — any IRQ that becomes deliverable here is
     * safe because SP, GPRs, FPU are fully loaded. x3 is scratch and
     * may be clobbered by the very next exception, which is fine.
     *
     * Note on the post-DAIF window: an IRQ taken in the few cycles
     * between `msr daif` and `ret` runs on the NEW task's stack
     * (SP_EL1 was already loaded above) and the new task's saved
     * register context — which is exactly what we want. The trap
     * frame the ISR builds will sit on the new task's stack, not
     * the outgoing task's, so there is no cross-stack contamination. */
    ldr     x3, [x2, #CTX_DAIF]
    msr     daif, x3

    /* Return to new task (x30 holds return address). x0 still holds
     * this call's `old` argument (the restore half above uses only x1-x4),
     * so a resumed task's switch_to returns the task this CPU just left,
     * and a new task's task_entry_wrapper passes it on (#1213). */
    ret

.size switch_to, . - switch_to
