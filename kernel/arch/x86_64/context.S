/*
 * context.S - x86-64 context switch
 *
 * void switch_to(struct task *old, struct task *new)
 *
 * Saves callee-saved registers of the old task (if non-NULL) and
 * restores the new task's registers. For a new task, rip is set to
 * task_entry_wrapper (which reads entry from rbx, arg from r12).
 *
 * Register usage (System V AMD64 ABI):
 *   rdi = old task pointer (first argument)
 *   rsi = new task pointer (second argument)
 */

.section .text
.code64

/* struct task / struct cpu_context offsets (TASK_CONTEXT_OFFSET, CTX_*):
 * task_layout.h, pinned to the C structs by _Static_assert in task.h. */
#include "task_layout.h"
#ifndef CTX_FXSAVE
#error "task_layout.h: x86-64 CTX_* offsets not selected (PLATFORM_X86_64 undefined)"
#endif

.global switch_to
.type switch_to, @function
switch_to:
    /* If old == NULL, skip save (first switch from idle) */
    test    %rdi, %rdi
    jz      .Lrestore

    /* Save old task's context */
    lea     TASK_CONTEXT_OFFSET(%rdi), %rdx

    mov     %rbx, CTX_RBX(%rdx)
    mov     %rbp, CTX_RBP(%rdx)
    mov     %r12, CTX_R12(%rdx)
    mov     %r13, CTX_R13(%rdx)
    mov     %r14, CTX_R14(%rdx)
    mov     %r15, CTX_R15(%rdx)
    mov     %rsp, CTX_RSP(%rdx)

    /* Save return address — when switched back, resume at .Lreturn */
    lea     .Lreturn(%rip), %rax
    mov     %rax, CTX_RIP(%rdx)

    /* Save rflags (preserves IF state) */
    pushfq
    pop     %rax
    mov     %rax, CTX_RFLAGS(%rdx)

    /* Save x87 + MMX + XMM state (D2 / P1-6). fxsave requires a
     * 16-byte aligned destination — task.h forces the fxsave array
     * to 16-byte alignment and _pad0 ensures CTX_FXSAVE is
     * 16-aligned within cpu_context, which itself starts at
     * TASK_CONTEXT_OFFSET (16-aligned; both values from
     * task_layout.h and _Static_asserted in task.h).
     * Note: CR4.OSFXSR is set in trampoline32.S / ap_trampoline.S
     * (C2) so fxsave executes at CPL=0 without #UD. */
    fxsave  CTX_FXSAVE(%rdx)

.Lrestore:
    /* Restore new task's context */
    lea     TASK_CONTEXT_OFFSET(%rsi), %rdx

    /* Restore x87 + MMX + XMM state BEFORE GPRs — fxrstor clobbers
     * no GPRs and the incoming xmm state must be live before the
     * task resumes executing its own code. */
    fxrstor CTX_FXSAVE(%rdx)

    mov     CTX_RBX(%rdx), %rbx
    mov     CTX_RBP(%rdx), %rbp
    mov     CTX_R12(%rdx), %r12
    mov     CTX_R13(%rdx), %r13
    mov     CTX_R14(%rdx), %r14
    mov     CTX_R15(%rdx), %r15
    mov     CTX_RSP(%rdx), %rsp

    /* Restore rflags (may re-enable IRQs via IF bit).
     * Reentrant schedule() is prevented by per-CPU guard flag.
     *
     * RFLAGS contract:
     *  - For a NEW task, kernel/sched/task.c initializes
     *    context.rflags = 0 (IF=0). The first dispatch jumps to
     *    `task_entry_wrapper` (below), which `sti`s before tail-
     *    calling task_entry_trampoline — so a brand-new task's
     *    first instruction always runs with interrupts enabled.
     *  - For a RESUMING task, the rflags loaded here is whatever
     *    was captured by the matching `pushfq` in `switch_to`'s
     *    save half. Voluntary deschedules (yield/sleep) always
     *    happen with IRQs enabled, so the saved IF=1 and resumes
     *    enable preemption normally. The per-CPU `preempt_disabled`
     *    flag is software-only and does NOT mask hardware IRQs.
     *
     * Net result: any task that reaches a yield point runs with
     * IF=1 from then on. A future "spawn task with preconfigured
     * rflags" code path would have to either set IF=1 in the
     * initial rflags or do its own sti before yielding. */
    mov     CTX_RFLAGS(%rdx), %rax
    push    %rax
    popfq

    /* Jump to new task's saved RIP */
    jmp     *CTX_RIP(%rdx)

.Lreturn:
    /* Old task resumes here after being switched back. Return the task
     * this CPU switched away from to get here (%rdi of the switch_to that
     * jumped to .Lreturn, untouched by the restore half), so schedule()
     * can complete its switch-out (sched_finish_switch, #1213). */
    mov     %rdi, %rax
    ret

.size switch_to, . - switch_to

/*
 * task_entry_wrapper - Entry point for new tasks
 *
 * When a new task is first scheduled, switch_to jumps here.
 * Callee-saved registers were set by task_create:
 *   rbx = task entry function pointer
 *   r12 = task argument
 *
 * Tail-calls task_entry_trampoline(entry, arg) (kernel/sched/task.c),
 * which clears preempt_disabled[cpu] — set to 1 by the outgoing
 * schedule()/scheduler_start() before switch_to — then invokes the
 * task's entry function and task_exit() on return. Without this path
 * a new task's first timeslice would run with preemption disabled
 * until the outgoing task is resumed (fixes #91).
 */
.global task_entry_wrapper
.type task_entry_wrapper, @function
task_entry_wrapper:
    /* Enable interrupts (new tasks start with IF=0) */
    sti

    /* Tail-call task_entry_trampoline(entry=rbx, arg=r12, prev=rdi).
     * %rdi still holds switch_to's `old` (the task being switched out),
     * which the trampoline passes to sched_finish_switch (#1213). */
    mov     %rdi, %rdx      /* prev  → third parameter */
    mov     %rbx, %rdi      /* entry → first parameter */
    mov     %r12, %rsi      /* arg   → second parameter */
    jmp     task_entry_trampoline

.size task_entry_wrapper, . - task_entry_wrapper

.section .note.GNU-stack, "", @progbits
