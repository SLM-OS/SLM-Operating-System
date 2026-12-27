/*
 * task.h - Task management for SLM-OS
 *
 * Defines the task control block and task-related operations.
 */

#ifndef TASK_H
#define TASK_H

#include <stdalign.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "config.h"
#include "task_layout.h"   /* TASK_CONTEXT_OFFSET, CTX_*: shared with context.S */
#include "spinlock.h"      /* spinlock_t wait_lock (#1147) */

/* CPU affinity constants */
#define CPU_AFFINITY_ANY    ((uint32_t)-1)  /* Task can run on any CPU */

/* Priority levels (0-7, higher = more important) */
#define TASK_PRIORITY_IDLE      0           /* Background/idle tasks */
#define TASK_PRIORITY_LOW       2           /* Low priority */
#define TASK_PRIORITY_NORMAL    4           /* Default priority */
#define TASK_PRIORITY_HIGH      6           /* High priority */
#define TASK_PRIORITY_CRITICAL  7           /* Highest priority */
#define TASK_PRIORITY_DEFAULT   TASK_PRIORITY_NORMAL
#define TASK_PRIORITY_MAX       7
#define TASK_PRIORITY_MIN       0

/* Task flags (struct task::flags).
 *
 * TASK_FLAG_IDLE (#200, 2026-05-03) is the original write-once-at-creation
 * bit and remains that shape: set on the per-CPU idle task at creation,
 * never cleared.
 *
 * TASK_FLAG_WAKEUP_PENDING (#332, 2026-05-29) is a transient state bit
 * manipulated under sleep_queue_lock by task_sleep_ms / task_sleep_wake.
 * Set by task_sleep_wake when it tries to wake a task that hasn't yet
 * entered task_sleep_ms's enqueue critical section; consumed and cleared
 * by task_sleep_ms before it would have slept. Closes the wake-before-
 * sleep race in the hailo control wait-queue (and any future consumer).
 *
 * TASK_FLAG_SLEEP_WOKEN (#1104) is a transient bit under sleep_queue_lock:
 * cleared when a task enqueues itself on the sleep queue, set by
 * task_sleep_wake when it takes the task off the queue (an early wake,
 * not a deadline expiry). task_backoff_sleep_ms reads it to hand that
 * wake on as TASK_FLAG_WAKEUP_PENDING.
 *
 * The `flags` field is a `uint8_t`. Permanent-bit set-once-at-creation
 * (TASK_FLAG_IDLE) and lock-protected transient bits (TASK_FLAG_WAKEUP_PENDING)
 * coexist because the only concurrent reader of permanent bits checks a
 * bit that's never modified post-creation. **Any future transient flag
 * must hold sleep_queue_lock (or equivalent) for both set and clear so
 * the byte-level RMW does not race a concurrent writer.** Migrating to
 * atomic bit ops becomes necessary if mixed lock disciplines appear.
 *
 * New flags MUST document their lifecycle here. Permanent vs transient is
 * not a uniform property of this field. */
#define TASK_FLAG_IDLE             (1u << 0)   /* per-CPU perpetual idle task */
#define TASK_FLAG_WAKEUP_PENDING   (1u << 1)   /* task_sleep_wake fired pre-sleep */
#define TASK_FLAG_SLEEP_WOKEN      (1u << 2)   /* task_sleep_wake ended a sleep */

/* Task states */
typedef enum {
    TASK_READY,         /* Ready to run, in run queue */
    TASK_RUNNING,       /* Currently executing on CPU */
    TASK_BLOCKED,       /* Waiting for something (I/O, sleep, etc.) */
    TASK_TERMINATED,    /* Finished execution, awaiting cleanup */
    TASK_DESTROYED      /* Reclamation in progress; must not be picked */
} task_state_t;

#if defined(PLATFORM_X86_64)
/*
 * x86-64 CPU context saved during context switch.
 *
 * System V AMD64 ABI callee-saved registers:
 *   rbx, rbp, r12, r13, r14, r15
 * Plus rsp (stack pointer) and rip (saved return address).
 *
 * New tasks have rip = task_entry_wrapper, rbx = entry, r12 = arg.
 * rflags is saved to preserve the interrupt flag (IF) state.
 */
struct cpu_context {
    uint64_t rbx;       /* 0x00 */
    uint64_t rbp;       /* 0x08 */
    uint64_t r12;       /* 0x10 */
    uint64_t r13;       /* 0x18 */
    uint64_t r14;       /* 0x20 */
    uint64_t r15;       /* 0x28 */
    uint64_t rsp;       /* 0x30 */
    uint64_t rip;       /* 0x38 */
    uint64_t rflags;    /* 0x40 */
    uint64_t _pad0;     /* 0x48 — align fxsave to 16 bytes */
    /* 512-byte FXSAVE area (D2 / P1-6). Saves x87, MMX, and XMM
     * state across context switches so multiple concurrent tasks
     * can safely use SSE — required as soon as Phase C's inference
     * SIMD kernels are invoked from more than one task. The
     * alignas(16) makes the whole cpu_context struct 16-byte aligned
     * so the fxsave/fxrstor instructions don't #GP. Offsets above
     * stay unchanged so the CTX_* offsets in task_layout.h (used by
     * kernel/arch/x86_64/context.S) don't shift. */
    alignas(16) uint8_t fxsave[512];  /* 0x50 */
};

#else /* ARM64 */
/*
 * ARM64 CPU context saved during context switch.
 *
 * Callee-saved: x19-x28, x29 (fp), x30 (lr), sp.
 * FPU/SIMD: v0-v31, fpcr, fpsr (eager save for SLM workloads).
 * Interrupt state: DAIF register.
 * Registers EL0 owns: SP_EL0 and TPIDR_EL0 (#1562). Zeroed with the rest of
 * the context at creation; user_task_enter sets SP_EL0 for a user task.
 *
 * Task-DAIF invariant (Pi 5 / Jetson):
 *   New tasks are created with DAIF.I=1 (IRQ masked). See task.c where
 *   task->context.daif is initialized to 0x080, and context.S where DAIF
 *   is restored last, just before the ret. IRQs therefore stay masked in a
 *   new task until task_entry_trampoline has finished the switch. A task
 *   that has run holds the DAIF of its last switch-out instead, which may
 *   have I clear.
 *   Rationale: docs/smp.md and kernel/CLAUDE.md §Pi-5-Timer-IRQs.
 */
struct cpu_context {
    /* Callee-saved general purpose registers */
    uint64_t x19;
    uint64_t x20;
    uint64_t x21;
    uint64_t x22;
    uint64_t x23;
    uint64_t x24;
    uint64_t x25;
    uint64_t x26;
    uint64_t x27;
    uint64_t x28;
    uint64_t x29;       /* Frame pointer */
    uint64_t x30;       /* Link register (return address) */
    uint64_t sp;        /* Stack pointer */
    uint64_t sp_el0;    /* User stack pointer (must follow sp) */

    /* FPU/SIMD state - eager save for SLM workloads */
    alignas(16) __uint128_t v[32];  /* V0-V31 SIMD registers */
    uint64_t fpcr;      /* Floating-point control register */
    uint64_t fpsr;      /* Floating-point status register */

    /* Interrupt state — preserved across context switches */
    uint64_t daif;      /* DAIF register (interrupt mask state) */

    uint64_t tpidr_el0; /* User thread pointer */
};

#endif /* PLATFORM_X86_64 */

/* Pin every struct cpu_context offset that context.S reads through the
 * CTX_* values in task_layout.h. A field added, removed or resized ahead
 * of one of them fails the build here instead of making switch_to save
 * and restore the wrong slots. */
#if defined(PLATFORM_X86_64)
_Static_assert(offsetof(struct cpu_context, rbx) == CTX_RBX, "CTX_RBX in task_layout.h");
_Static_assert(offsetof(struct cpu_context, rbp) == CTX_RBP, "CTX_RBP in task_layout.h");
_Static_assert(offsetof(struct cpu_context, r12) == CTX_R12, "CTX_R12 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, r13) == CTX_R13, "CTX_R13 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, r14) == CTX_R14, "CTX_R14 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, r15) == CTX_R15, "CTX_R15 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, rsp) == CTX_RSP, "CTX_RSP in task_layout.h");
_Static_assert(offsetof(struct cpu_context, rip) == CTX_RIP, "CTX_RIP in task_layout.h");
_Static_assert(offsetof(struct cpu_context, rflags) == CTX_RFLAGS,
               "CTX_RFLAGS in task_layout.h");
_Static_assert(offsetof(struct cpu_context, fxsave) == CTX_FXSAVE,
               "CTX_FXSAVE in task_layout.h");
_Static_assert(CTX_FXSAVE % 16 == 0, "fxsave/fxrstor need a 16-byte aligned area");
#else /* ARM64 */
_Static_assert(offsetof(struct cpu_context, x19) == CTX_X19, "CTX_X19 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x20) == CTX_X20, "CTX_X20 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x21) == CTX_X21, "CTX_X21 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x22) == CTX_X22, "CTX_X22 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x23) == CTX_X23, "CTX_X23 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x24) == CTX_X24, "CTX_X24 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x25) == CTX_X25, "CTX_X25 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x26) == CTX_X26, "CTX_X26 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x27) == CTX_X27, "CTX_X27 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x28) == CTX_X28, "CTX_X28 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x29) == CTX_X29, "CTX_X29 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, x30) == CTX_X30, "CTX_X30 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, sp) == CTX_SP, "CTX_SP in task_layout.h");
_Static_assert(offsetof(struct cpu_context, v) == CTX_V0, "CTX_V0 in task_layout.h");
_Static_assert(offsetof(struct cpu_context, fpcr) == CTX_FPCR, "CTX_FPCR in task_layout.h");
_Static_assert(offsetof(struct cpu_context, fpsr) == CTX_FPSR, "CTX_FPSR in task_layout.h");
_Static_assert(offsetof(struct cpu_context, daif) == CTX_DAIF, "CTX_DAIF in task_layout.h");
_Static_assert(offsetof(struct cpu_context, sp_el0) == CTX_SP_EL0,
               "CTX_SP_EL0 in task_layout.h");
_Static_assert(CTX_SP_EL0 == CTX_SP + 8, "context.S saves sp and sp_el0 as one pair");
_Static_assert(offsetof(struct cpu_context, tpidr_el0) == CTX_TPIDR_EL0,
               "CTX_TPIDR_EL0 in task_layout.h");
_Static_assert(sizeof(struct cpu_context) == CTX_SIZE, "CTX_SIZE in task_layout.h");
#endif /* PLATFORM_X86_64 */

/* Task cleanup callback (called when task is destroyed) */
typedef void (*task_cleanup_t)(void *cleanup_arg);

/* Kernel buffers one system call may hold for its task (struct task,
 * sys_buf). */
#define TASK_SYS_BUFS 2

/*
 * Task Control Block (TCB)
 *
 * Contains all per-task state needed by the scheduler.
 */
struct task {
    /* Task identification */
    uint32_t id;                        /* Unique task ID */
    char name[TASK_NAME_LEN];           /* Human-readable name */

    /* Scheduling state */
    task_state_t state;                 /* Current task state */
    struct task *next;                  /* Next task in queue (run queue or wait queue) */

    /* CPU context (saved/restored on switch). Must stay at
     * TASK_CONTEXT_OFFSET (task_layout.h), which context.S uses; the
     * _Static_assert after this struct fails the build if it moves. */
    struct cpu_context context;

    /* Stack */
    void *stack_base;                   /* Bottom of stack (allocation address) */
    void *stack_top;                    /* Top of stack (initial SP) */

    /* CPU affinity (placed after context to preserve context offset) */
    uint32_t cpu_affinity;              /* CPU this task must run on, or CPU_AFFINITY_ANY */
    uint32_t assigned_cpu;              /* CPU this task is currently assigned to */

    /* Priority scheduling */
    uint8_t priority;                   /* 0-7, higher = more important */
    uint8_t effective_priority;         /* Actual priority (may be boosted) */
    /* Nonzero while the task waits for console input (#1047).
     * The UART console polls with yield(), on some platforms only for
     * the start of a wait (input_wait.h). Without this marker
     * scheduler_tick counted a polling shell as running on every tick
     * and CPU 0 read 100% busy. Written only by the task itself (via
     * task_input_wait_begin/end) and read by scheduler_tick on the
     * same CPU, so no lock is needed. Uses a former padding byte. */
    uint8_t input_wait;
    /* Priority inherited through a pi_mutex (#1103), 0 when none. Kept
     * apart from effective_priority, which update_deadline_boost recomputes
     * at every run-queue insertion and folds this value into. */
    uint8_t pi_priority;
    /* PI mutexes this task holds. The inherited priority is dropped only
     * when the last one is released. */
    uint8_t pi_mutexes_held;

    /* Deadline scheduling */
    uint64_t deadline_ns;               /* Absolute deadline (0 = no deadline) */

    /* Sleep support */
    uint64_t wake_time_ns;              /* Absolute wake time (0 = not sleeping) */
    struct task *sleep_next;            /* Next task in sleep queue */

    /* Statistics (optional, for debugging) */
    uint64_t switches;                  /* Number of times scheduled */

    /* Cleanup callback (called when task is destroyed) */
    task_cleanup_t cleanup;             /* Optional cleanup function */
    void *cleanup_arg;                  /* Argument passed to cleanup function */

    /* User mode support (Phase 5 M4) */
    uint8_t is_user;                    /* 1 if runs at EL0, 0 for kernel EL1 */

    /* Task-flag bits (#200 investigation, 2026-05-03). TASK_FLAG_IDLE
     * is permanent, set once at idle creation in `scheduler_init` /
     * `scheduler_init_secondary`; TASK_FLAG_WAKEUP_PENDING and
     * TASK_FLAG_SLEEP_WOKEN are transient, under sleep_queue_lock (see
     * the TASK_FLAG_* comment). TASK_FLAG_IDLE is used by
     * `is_idle_task(t)` for O(1) guards in state-mutation paths
     * (terminate, destroy, kill) — replaces the old loop-over-cpu_rq
     * pointer comparison. Pattern ported from Linux's PF_IDLE
     * (`include/linux/sched.h:PF_IDLE`).
     *
     * Permanent bits are ORed in and never cleared; transient bits
     * follow the lifecycles in the TASK_FLAG_* comment above. The whole
     * byte is zeroed when a slot is allocated or destroyed, so a task
     * never inherits its slot's previous owner's bits (#1104: a stale
     * WAKEUP_PENDING made a new task's first task_sleep_ms return at
     * once). */
    uint8_t flags;                      /* TASK_FLAG_* bits */
    /* 1: task_entry_trampoline left this task's IRQs masked by design
     * (task_entry_unmasks_irq() false on the CPU it started on). Written
     * only by the task itself at entry, 0 at creation; its own byte so no
     * RMW races the lock-protected `flags`. Read through
     * slm_task_runs_masked() by Rust RtLock (#1104). */
    uint8_t entry_masked;
    uint8_t _user_pad[5];              /* Alignment padding */
    void (*user_entry)(void *arg);      /* EL0 entry point (for user tasks) */

    /* Per-task TTBR0_EL1 L1 table (#697 PR-3 scaffolding).
     *
     * Physical address of this task's L1 table for the lower VA half.
     * Populated by task_create_user (PR-3); written to TTBR0_EL1 on
     * context-switch into a user task (PR-3); freed by task_destroy
     * (PR-3). Set to 0 for kernel-mode tasks.
     *
     * Stored as PA (not VA) because the page-table walker does PA
     * lookups and because the L1 table is allocated from PMM (which
     * returns PAs). Value 0 = "no per-task user mapping; do not write
     * TTBR0 on switch_to". Allocated unused in PR-1 so PR-3 can
     * populate without changing the struct layout / TASK_CONTEXT_OFFSET
     * invariants. */
    uint64_t user_l1_pa;

    /* Per-task EL0 stack (#697 PR-4).
     *
     * `user_stack_top` is the user VA passed to user_task_enter as
     * SP_EL0 (one past the last addressable byte of the stack page —
     * standard ARM64 SP convention). `user_stack_phys` is the PA of
     * the PMM page backing the stack, captured so task_destroy can
     * free it without re-walking the per-task L1.
     *
     * Both fields are zero for kernel-mode tasks. */
    uint64_t user_stack_top;
    uint64_t user_stack_phys;

    /* sys_mmap bump-allocator cursor. Starts at USER_MMAP_VA_START on
     * task_create_user; each sys_mmap advances by the requested size
     * (rounded up to page size). The allocator never reuses VA, so
     * a freshly-allocated range cannot alias stale TLB entries from
     * a prior munmap. Zero for kernel-mode tasks. */
    uint64_t user_va_next;

    /* ASID for the per-task TTBR0 (16-bit, set by vmm_alloc_asid in
     * task_create_user / task_create_user_elf). Composed into TTBR0_EL1
     * on schedule so the hardware can disambiguate this task's user
     * PTEs from other tasks' without a full TLB flush at swap time.
     * Zero for kernel-mode tasks (kernel ASID is reserved). */
    uint16_t user_asid;

    /* Kernel pages that a system call in progress holds for this task
     * (SYS_INFER's copies of its two buffers, #1673). The handler records
     * them here, with interrupts masked from the allocation to the store,
     * and takes them out again the same way before it frees them, so at any
     * point where the task can be stopped they are either here or free.
     * task_destroy() frees what is left: a task killed inside the call, in
     * whatever way, leaks nothing. Only the task itself writes them while it
     * lives. */
    void *sys_buf[TASK_SYS_BUFS];
    uint32_t sys_buf_pages[TASK_SYS_BUFS];

    /* Slot generation counter for work-stealing ABA avoidance (#139).
     *
     * Bumped by task_destroy each time this task_table slot is freed,
     * so the same `struct task *` pointer reused by task_create after
     * recycle has a different generation value. steal_deque_t captures
     * this at push time; sched_try_steal re-reads and compares under
     * the victim's rq_lock — mismatch means the captured entry refers
     * to a prior logical task (now gone) and must be discarded.
     *
     * Placed after context to preserve TASK_CONTEXT_OFFSET. */
    uint32_t generation;

    /* Nonzero while a CPU is running this task or has not yet finished
     * switching out of it (#1213): that CPU's id + 1, so that the tasks of a
     * CPU that died are known exactly (#1883). Set by the CPU that switches
     * the task in (schedule()/scheduler_start(), under that CPU's rq_lock,
     * before it takes the task off its queue);
     * cleared with a store-release by the same CPU right after switch_to()
     * returns on the next task's stack (sched_finish_switch), i.e. after
     * the last write to this task's context and the last use of its
     * stack. task_destroy() waits for 0 with a load-acquire before it
     * frees the stack or lets the slot be reused. If the CPU died in the
     * task, sched_settle_dead_cpu() clears it, once PSCI says the CPU is
     * off. Uses the former padding word, so the layout is unchanged. */
    uint32_t on_cpu;

#ifdef CONFIG_AI_SCHEDULER
    /* AI scheduler tracking (M5) */
    uint64_t arrival_time_ns;           /* When task was added to scheduler */
    uint64_t completion_time_ns;        /* When task exited (0 if still running) */

    /* Last AI-scheduler action recorded for this task (#211).
     *
     * Encoded action index: core * AI_ACTIONS_PER_CORE +
     * priority_adj * AI_SCHED_PREEMPT_OPTS + preempt. -1 means the
     * AI policy has not run on this task yet (or the last decision
     * fell back to the heuristic). ai_decode_action() in ai_types.h
     * splits the integer back into the three decision components.
     *
     * Placed at the end of the struct so enabling CONFIG_AI_SCHEDULER
     * does not shift TASK_CONTEXT_OFFSET for non-AI builds. */
    int32_t last_ai_action;             /* -1 when unset */
    uint32_t _ai_pad;                   /* alignment */

    /* Priority level the AI policy chose at this task's last decision
     * (#1069), or TASK_AI_PRIORITY_NONE. While set, it replaces
     * `priority` as the base of every effective-priority recompute
     * (update_deadline_boost), so the decision holds until the task's
     * next decision, as in the training simulator. Cleared at the start
     * of each scheduler_add_task and by task_set_priority. */
    uint8_t ai_priority;
    uint8_t _ai_prio_pad[7];            /* alignment */
#endif

    /* Blocking waits and kill (#1147, #1241). wait_lock is taken by the
     * rare operations on another task (task_kill, scheduler_terminate_task,
     * sched_migrate_task) through task_wait_lock_inspect(); the block and
     * wake paths do not take it (sched-1 S3 round 3: four lock pairs per
     * `bench ipc same` round trip cost +145 ns on pi-5-1 and +107 ns on
     * jetson-nano-2). Instead:
     *
     *  - a task blocks (RUNNING -> BLOCKED) only through task_block_begin(),
     *    with the wait's own lock W held: it records wait_kind / wait_obj,
     *    then moves `state` from anything but TERMINATED to BLOCKED with one
     *    compare-and-swap (release), so a kill's TERMINATED is never
     *    overwritten and wait_kind / wait_obj are visible to anyone that
     *    reads BLOCKED (acquire);
     *  - every other writer of TERMINATED on a task that may be RUNNING
     *    (scheduler_kill_task) uses a compare-and-swap from RUNNING, so it
     *    loses cleanly to a concurrent block and retries;
     *  - its waker leaves it (BLOCKED -> READY) only through
     *    task_wake_locked(), with W held: it stores READY, then
     *    task_wait_quiesce(): a full barrier and a wait until wait_lock is
     *    free, and only then clears wait_kind / wait_obj and returns (so
     *    before W is released and before the task is queued);
     *  - an inspector takes wait_lock and then a full barrier
     *    (task_wait_lock_inspect) before it reads `state`.
     *
     * The waker's (store READY; barrier; load lock word) and the
     * inspector's (store lock word; barrier; load state) are the two sides
     * of a store-buffering (Dekker) pair: at least one sees the other.
     * Either the inspector reads READY, or the waker sees wait_lock held
     * and waits, with W still held, until the inspector is done. So while
     * an inspector holds wait_lock and has read BLOCKED: the task stays
     * linked in W's wait, wait_kind / wait_obj stay as read, the wait
     * object cannot be freed (it has a linked or W-holding waiter;
     * msg_queue_destroy needs W) and a trylock of W through wait_obj is
     * safe; a placement hint it writes to assigned_cpu is seen by the
     * waker's later enqueue. A task can still go RUNNING -> BLOCKED under
     * an inspector (the compare-and-swaps above settle that race).
     *
     * pi_mutexes_held follows the same pattern: the task itself (fast path)
     * adds one atomically, then task_wait_quiesce() and a TERMINATED
     * check; task_kill reads it after its barrier, so either the kill sees
     * the count or the task sees the kill (pi_mutex.c).
     *
     * Lock order: W -> wait_lock -> rq_lock; never rq_lock -> wait_lock. An
     * inspector takes W only with a trylock. wait_kind is a TASK_WAIT_*
     * value, set before the task links into that wait; it is meaningful
     * only while state is BLOCKED. The lock is initialised once per slot
     * by task_table_init() and never re-initialised, so a reused slot
     * keeps a consistent lock word.
     *
     * Placement (spinlock.h, #1263): the lock has a cache line of its own
     * (spinlock_padded_t), at the end of the struct, away from on_cpu and
     * generation, which other CPUs write at every switch and reclaim.
     * wait_obj / wait_kind follow it. Reach the lock as &t->wait_lock.lock. */
    spinlock_padded_t wait_lock;
    void *wait_obj;
    uint8_t wait_kind;
    /* Nonzero while the task is READY on no run queue because a mover
     * (sched_try_steal, sched_rebalance_tick) or a waker (task_wake_locked,
     * pi_mutex hand-off) holds it between its dequeue or wake and its
     * enqueue (#1241, critic r2 defect 1). Set under the source rq_lock or
     * the wait's lock, before READY is visible; cleared by
     * add_to_cpu_queue_locked under the destination rq_lock (release,
     * once it is linked). scheduler_terminate_task and task_kill never
     * mark such a task TERMINATED: they retry until it is queued. A READY
     * task on no queue with it clear was removed by scheduler_remove_task
     * or never queued: its holder may terminate it. If no queue takes the
     * task (it is pinned to a CPU that is off for good), whoever holds it
     * marks it TERMINATED itself (sched_end_refused_task, sched.h).
     * A mover with interrupts masked stores its CPU's id + 1, by which
     * sched_settle_dead_cpu() finds a task that died in its hands. A waker may
     * itself move, so it stores 1: CPU 0, which nothing outlives. */
    uint8_t in_transit;
    uint8_t slot_fate;          /* enum task_slot_fate, set before the task is
                                 * over (task_is_over) */
    uint8_t _wait_pad[5];
};

/*
 * Who frees the slot of a task that has ended. One that the scheduler ended
 * (its CPU died, or no queue takes it) may still have an owner that waits for
 * it and will use the pointer, so its slot is not freed behind the owner's
 * back: task_destroy() by the owner frees it, or a kill of the task, or
 * task_create() when no other slot is left.
 */
enum task_slot_fate {
    TASK_SLOT_NORMAL = 0,       /* the run queue's zombie reaper, or the owner */
    TASK_SLOT_ORPHAN,           /* as above */
    TASK_SLOT_LOST,             /* nobody: a pi_mutex it holds points to it
                                 * (#1500), or its wait_lock died with the CPU */
};

/* switch_to (kernel/arch/{arm64,x86_64}/context.S) finds the saved
 * registers at TASK_CONTEXT_OFFSET from the task pointer. Any field
 * inserted, removed or resized before `context` moves it: fail the build
 * on every architecture instead of corrupting the first context switch. */
_Static_assert(offsetof(struct task, context) == TASK_CONTEXT_OFFSET,
               "struct task: context must be at TASK_CONTEXT_OFFSET (task_layout.h), "
               "the offset context.S uses");
_Static_assert(TASK_CONTEXT_OFFSET % 16 == 0,
               "struct cpu_context is 16-byte aligned (v[] / fxsave)");

#ifdef CONFIG_AI_SCHEDULER
#define TASK_AI_PRIORITY_NONE  0xFFu
#endif

/* Task function prototype */
typedef void (*task_entry_t)(void *arg);

/* ===== Stack canary diagnostic (#601 Bug B) =====
 *
 * 64-byte magic pattern at the LOW address of every task's stack
 * (i.e., at stack_base, the boundary stack overflow would smash
 * first since ARM64/x86 stacks grow DOWN). A wild pointer that
 * writes to the bottom of any task's stack will leave a recognizable
 * pattern in the corruption — comparing the actual contents to the
 * expected pattern lets us detect both stack overflow AND wild
 * cross-task writes.
 *
 * Diagnostic only: this is observation infrastructure, not a fix.
 * Once Bug B is root-caused we can decide whether to keep it. */
#define TASK_STACK_CANARY_BYTES   64u
#define TASK_STACK_CANARY_PATTERN 0xDEADBEEFCAFEBABEULL

/* Initialize the canary at stack bottom. Called from
 * `task_create_with_priority`. Any future task-creation path that
 * assigns stack_base directly must also call this so cmd_canary and
 * the panic-time inventory cover those tasks too. */
void task_canary_init(struct task *task);

/* Verify a single task's canary. Returns 0 if intact, 1 if broken.
 * On corruption logs the corrupted bytes with their offset within
 * the canary region. Uses the locked uart_printf path; safe from
 * normal task context but will deadlock if called from a panic
 * handler with the UART lock held. The panic-safe equivalent is
 * baked into `task_canary_check_all_unlocked`. */
int task_canary_check(struct task *task);

/* Iterate all live tasks and check each canary. Returns the number
 * of broken canaries found (0 = all intact). Logs each break.
 *
 * Uses the locked uart_printf path — safe from normal task context
 * (e.g., the `canary` shell command). Do NOT call from a panic
 * handler with locks unsafe; use `task_canary_check_all_unlocked`
 * instead. */
int task_canary_check_all(void);

/* Same as task_canary_check_all but uses uart_printf_unlocked, so
 * it's safe to call from contexts where the UART lock cannot be
 * held — specifically the panic handler, where IRQs are off and
 * locks are presumed corrupted. The output may interleave with
 * concurrent log output from other CPUs, so callers from normal
 * task context should prefer the locked variant above. */
int task_canary_check_all_unlocked(void);

/*
 * is_idle_task — return true if `t` is a per-CPU idle task.
 *
 * Used as an O(1) guard in state-mutation paths (terminate, destroy,
 * kill) to refuse operations that would corrupt a CPU's perpetual
 * idle. The flag is set once at idle creation and never cleared.
 *
 * Pattern ported from Linux's `is_idle_task` in
 * `include/linux/sched.h` (uses PF_IDLE there). NULL-safe for
 * callers that may not have validated the pointer.
 */
static inline bool is_idle_task(const struct task *t)
{
    return t && (t->flags & TASK_FLAG_IDLE);
}

/*
 * task_runs_masked — `t` is a non-idle task that runs with IRQs masked by
 * design: task_entry_trampoline left it masked (entry_masked) because
 * task_entry_unmasks_irq() was false where it started. A property of the
 * task, which keeps it wherever it runs (#1104; slm_task_runs_masked).
 */
static inline bool task_runs_masked(const struct task *t)
{
    return t && !is_idle_task(t) && t->entry_masked;
}

/*
 * Create a new task with specified priority.
 *
 * @name:     Human-readable task name (truncated to TASK_NAME_LEN-1)
 * @entry:    Task entry point function
 * @arg:      Argument passed to entry function
 * @priority: Priority level (0-7, use TASK_PRIORITY_* constants)
 *
 * Returns: Pointer to new task, or NULL on failure.
 */
struct task *task_create_with_priority(const char *name, task_entry_t entry,
                                       void *arg, uint8_t priority);

/*
 * Create a new task with default priority (TASK_PRIORITY_NORMAL).
 *
 * @name:  Human-readable task name (truncated to TASK_NAME_LEN-1)
 * @entry: Task entry point function
 * @arg:   Argument passed to entry function
 *
 * Returns: Pointer to new task, or NULL on failure.
 */
struct task *task_create(const char *name, task_entry_t entry, void *arg);

/*
 * True when a task starting on logical CPU `cpu` unmasks IRQs before
 * its entry function runs (#1047). See task.c for the per-build rules.
 */
bool task_entry_unmasks_irq(uint32_t cpu);

/*
 * Terminate the current task.
 *
 * Marks task as TERMINATED and yields to scheduler.
 * Does not return.
 */
void task_exit(void);

/*
 * Get the currently running task.
 */
struct task *task_current(void);

#if defined(CONFIG_RACE_INJECT)
/*
 * #1262/#1505 forcing and witness (scheduler-correctness gauntlet S4,
 * RACE_INJECT builds only; nothing here exists in other builds).
 *
 * Point 500 (RI_S4_TASK_CURRENT_GAP) is a filtered delay taken with the
 * caller's IRQ state: it runs only while a test has set a filter and the
 * filter accepts the task the sampled CPU names as current (the caller,
 * unless it already moved). With the #1505 fix it sits ahead of the
 * masked loads, so a caller preempted and moved during it is the event
 * that broke the unmasked read; the fixed read must still return the
 * caller. S2's point 320 (RI_S2_TASK_CURRENT) stays between the masked
 * loads for test_task_current_migration.
 *
 * Witness: after the load, every call (any caller, any IRQ state, filter
 * or not) compares the returned task with current_task[] read again with
 * IRQs masked, which names the caller. A mismatch is a misread; it is
 * counted and kept in a ring with the caller, the returned task, both CPU
 * numbers and the return address (which caller of task_current()). Each
 * record carries a sequence word, so a reader detects a record being
 * rewritten.
 */
#define RI_S4_TASK_CURRENT_GAP 500u
/* Point 501 (#1512 defect 4): in task_wake_sleepers(), between taking the
 * expired tasks off the sleep queue and queueing the woken ones; delays
 * only when this pass took the task set by task_sleep_ri_set_target(). */
#define RI_S4_WAKE_IN_FLIGHT 501u
void task_sleep_ri_set_target(struct task *t);
/* True if a waker's pass was delayed at point 501 while holding the target;
 * *cpu is that waker's CPU and *state_after the target's state (a
 * task_state_t) when the delay ended. Reset by task_sleep_ri_set_target(). */
bool task_sleep_ri_held(uint32_t *cpu, uint32_t *state_after);
typedef bool (*task_current_ri_filter_t)(const struct task *t);
void task_current_ri_set_filter(task_current_ri_filter_t f);
#define TASK_CURRENT_RI_LOG 64u
struct task_current_ri_record {
    uint32_t seq;               /* n + 1 once complete, 0 while written */
    uint32_t read_cpu, now_cpu; /* CPU number used for the load, CPU after */
    uint32_t caller_id, got_id;
    uint8_t caller_idle, got_idle;
    uintptr_t ret;              /* return address into the caller */
    uint64_t when;              /* timer_get_count() */
    char caller_name[16], got_name[16];
};
/* Misreads (returned task != caller) since boot. */
uint32_t task_current_ri_misread_count(void);
/* Calls in which the caller ran on another CPU after point 500's delay
 * than before it (positive control for the forcing tests). */
uint32_t task_current_ri_gap_moved_count(void);
/* Copy misread record n; false if it was overwritten or is being
 * written (seq check). */
bool task_current_ri_record_get(uint32_t n, struct task_current_ri_record *out);
#endif

/*
 * Mark the current task as waiting for console input (#1047). Ticks
 * that land while the marker is set are counted as idle by the
 * per-CPU utilization accounting (running_ticks), since the task is
 * only polling. Returns the previous value so calls nest; pass it to
 * task_input_wait_end.
 */
static inline uint8_t task_input_wait_begin(void)
{
    struct task *t = task_current();
    uint8_t prev = 0;
    if (t) {
        /* volatile: scheduler_tick reads this from IRQ context on the
         * same CPU, so the store must not be moved or elided. */
        volatile uint8_t *iw = &t->input_wait;
        prev = *iw;
        *iw = 1;
    }
    return prev;
}

static inline void task_input_wait_end(uint8_t prev)
{
    struct task *t = task_current();
    if (t) {
        *(volatile uint8_t *)&t->input_wait = prev;
    }
}

/* True when a tick on `t` should count as running time (#1047): not
 * the idle task and not polling for console input. */
static inline bool task_counts_as_running(const struct task *t)
{
    return t && !is_idle_task(t) &&
           !*(const volatile uint8_t *)&t->input_wait;
}

/*
 * Get the currently running task for a specific CPU.
 *
 * Returns NULL if the CPU index is out of range or no task is current.
 */
struct task *task_current_on_cpu(uint32_t cpu);

/* Whether `t` points to a slot of the task table, for a pointer that may be
 * damaged. */
bool task_is_slot(const struct task *t);

/*
 * Whether the task that had this slot at `generation` can never execute
 * another instruction: the slot was reclaimed, or the task has ended and no
 * CPU is in it any more (TERMINATED alone is not enough: such a task may still
 * be on its CPU until its next schedule()). A task that was running on a CPU
 * that died is ended by sched_settle_dead_cpu() (sched.h), so this is the one
 * test for it too. False says nothing.
 */
static inline bool task_is_over(const struct task *t, uint32_t generation)
{
    if (__atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != generation) {
        return true;
    }
    const task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    return (st == TASK_TERMINATED || st == TASK_DESTROYED) &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0;
}

/*
 * For the restart of a CPU that died (sched.c). task_clear_current_on: no task
 * is current on `cpu`, which is off or waits in secondary_init().
 * task_restart: let `task`, which no CPU runs, begin again at `entry` with an
 * empty stack; the caller queues it.
 */
void task_clear_current_on(uint32_t cpu);
void task_restart(struct task *task, task_entry_t entry);

/*
 * Create a user-mode (EL0) task.
 *
 * The task transitions from EL1 to EL0 via ERET on first schedule.
 * Syscalls (SVC #0) trap back to EL1. Faults terminate the task.
 *
 * ARM64 only (x86-64 not yet supported).
 */
#if !defined(PLATFORM_X86_64)
struct task *task_create_user(const char *name, task_entry_t user_entry,
                              void *arg, uint8_t priority);

/*
 * Create a new user-mode (EL0) task from a static ARM64 ELF blob.
 *
 * Parses the ELF, allocates a per-task L1, maps every PT_LOAD
 * segment via elf_load_user, allocates + maps a stack page at
 * USER_ELF_STACK_PAGE_VA, and registers a kernel-side task that
 * will ERET into the ELF's entry point on first schedule.
 *
 * Sibling of task_create_user — same is_user/per-task-L1 plumbing,
 * different VA layout (the embedded smoke binary lives at
 * USER_TEXT_VA + 1 page; ELF segments span multiple pages and need
 * the high stack VA so they don't collide).
 *
 * @name:     Task name (for debugging / shell output).
 * @blob:     Pointer to the ELF image (typically a kernel-VA pointer
 *            into an .incbin'd blob).
 * @blob_len: Size of the ELF image.
 * @priority: Scheduler priority.
 *
 * Returns the task pointer on success, NULL on failure (invalid
 * ELF, PMM exhausted, task table full, etc.). Failure paths free
 * any partial state — no leak. The caller adds the task to the
 * scheduler via scheduler_add_task.
 */
struct task *task_create_user_elf(const char *name,
                                  const void *blob, size_t blob_len,
                                  uint8_t priority);
#endif

/*
 * Get task by ID.
 *
 * Returns: Pointer to task, or NULL if not found.
 */
struct task *task_get(uint32_t id);

/*
 * Get task by table slot index (0..MAX_TASKS-1).
 *
 * Unlike task_get(), which searches by the monotonically-increasing
 * task ID, task_slot() returns the i-th entry of the task table
 * directly. Use this when iterating over all live tasks — task IDs
 * are NOT bounded by MAX_TASKS (they come from next_task_id), so
 * iterating with task_get(0..MAX_TASKS-1) misses any task whose ID
 * has grown past MAX_TASKS.
 *
 * Returns the raw slot pointer. Callers MUST check t->id == 0 to skip
 * empty slots — task_destroy() zeros the id field as its free-slot
 * marker (task.c "Clear task slot (marks as free: id == 0)"). The
 * t->state field is NOT reset on destroy (it stays TASK_TERMINATED)
 * so a state check alone is insufficient; id == 0 is authoritative.
 *
 * Returns NULL only if idx is out of range.
 */
struct task *task_slot(uint32_t idx);

/*
 * Sleep the current task for the given number of milliseconds (#319).
 *
 * Unlike the earlier busy-wait sleep_ms, this blocks the calling task
 * via TASK_BLOCKED + scheduler yield — the task is removed from the
 * run queue and another ready task (or the idle task, which can wfi
 * on CPU 0) runs while it sleeps. The task is woken by the next
 * scheduler_tick whose CNTPCT ≥ the computed deadline.
 *
 * Preconditions:
 *
 *   - Must be called from task context (NOT from an ISR).
 *   - IRQs must be enabled. Do NOT invoke from inside an
 *     interrupt-masked critical section; spin_unlock_irqrestore
 *     would restore IRQs as disabled and schedule() would then run
 *     with IRQs off, preventing the coop-preempt tick that drives
 *     task_wake_sleepers on Pi 5 / Jetson and leading to a silent
 *     hang on those platforms.
 *   - The task must not be holding a spinlock — the scheduler yield
 *     inside this call invalidates that invariant.
 *
 * ms == 0 returns immediately.
 */
void task_sleep_ms(uint32_t ms);

/*
 * task_sleep_ms for a lock back-off (Rust RtLock::lock_yielding, #1104):
 * a TASK_FLAG_WAKEUP_PENDING set before the call is kept rather than
 * consumed, and an early wake by task_sleep_wake during the sleep is
 * turned back into a pending wake (task_sleep_wake records it as
 * TASK_FLAG_SLEEP_WOKEN), so the caller's own later
 * task_sleep_ms wait still sees it. Same rules as task_sleep_ms
 * otherwise (task context, IRQs on, no spinlock held).
 */
void task_backoff_sleep_ms(uint32_t ms);

/*
 * Wake any tasks whose sleep deadline has expired.
 *
 * Called from scheduler_tick(). Walks the sleep queue, moves every
 * task whose CNTPCT deadline is past back to TASK_READY and onto its
 * assigned CPU's run queue. O(n) in the number of sleeping tasks.
 *
 * The caller must have interrupts masked: one that is killed and preempted
 * between the unlock and the queueing loses the tasks it woke (#1772).
 *
 * Renamed from the no-op stub in drivers/timer.c. Backing
 * implementation lives in kernel/sched/task_sleep.c (#319).
 */
void task_wake_sleepers(void);

/*
 * Take `t` off the sleep queue if it is linked there (#1512). task_exit()
 * calls it for the exiting task: a task that ends while still linked
 * would otherwise stay linked after task_destroy(), and the next
 * task_create() of its slot would leave the new task on the sleep queue
 * with wake_time_ns 0, to be woken and queued a second time by the next
 * task_wake_sleepers(). Returns true if `t` was linked.
 */
bool task_sleep_unlink(struct task *t);

/* True if `t` is linked on the sleep queue (takes sleep_queue_lock).
 * Defined only in SWO_DIAG, boot-test (ENABLE_BOOT_TESTS) and
 * RACE_INJECT kernels, whose tests call it; declared unconditionally so
 * tooling that parses the tests without them (make check-braces) sees it. */
bool task_sleep_queue_contains(const struct task *t);

/*
 * Test only (#1512 regression test, test_task_exit_leaves_sleep_queue):
 * link the running task `t` on the sleep queue with `deadline` (CNTPCT)
 * without blocking it, as the #1505 misread did to a running task.
 * Defined only in boot-test (ENABLE_BOOT_TESTS) and RACE_INJECT kernels.
 */
void task_sleep_link_running_for_test(struct task *t, uint64_t deadline);

#if defined(CONFIG_SWO_DIAG)
/*
 * #1512 / #1262 diagnostics (SWO_DIAG builds only). A task must never be
 * linked on the sleep queue when it exits or when its slot is handed to a
 * new task: a reused slot still linked there is woken by the next
 * task_wake_sleepers() (its wake_time_ns is 0) and queued a second time,
 * and its cleared sleep_next cuts the sleepers behind it off the list.
 * task_exit() and task_create*() check and record each such
 * slot here; tests print the records.
 */
#define TASK_SLOT_DIAG_EXIT   1u   /* exiting while linked */
#define TASK_SLOT_DIAG_CREATE 2u   /* slot reused while linked */
#define TASK_SLOT_DIAG_LOG    16u
struct task_slot_diag_record {
    uint32_t seq;                  /* n + 1 once complete */
    uint32_t kind, slot, id, cpu;
    uint64_t when;                 /* timer_get_count() */
    char name[16];
};
uint32_t task_slot_diag_count(void);
bool task_slot_diag_get(uint32_t n, struct task_slot_diag_record *out);
#endif

/*
 * Early-wake a specific task that is currently in task_sleep_ms (#332).
 *
 * If `t` is on the sleep queue, removes it, transitions to TASK_READY,
 * and re-adds it to its assigned CPU's run queue — same shape as a
 * deadline-expiry wake but for an arbitrary task at any time.
 *
 * If `t` is NOT on the sleep queue (because it has not yet entered
 * task_sleep_ms's enqueue critical section, or has already woken via
 * deadline expiry), sets TASK_FLAG_WAKEUP_PENDING. The next task_sleep_ms
 * call by `t` sees the flag, clears it, and returns immediately without
 * blocking. This closes the wake-before-sleep race.
 *
 * Safe to call from IRQ context (the sleep_queue_lock is acquired with
 * spin_lock_irqsave). Caller is responsible for `t` being a live task
 * pointer; passing NULL is a no-op, but a stale pointer is undefined
 * behaviour.
 *
 * Originally added to back hailo_control's MSI-driven response wakeup;
 * any consumer that needs to short-circuit a sleeper from outside that
 * task's context can use this. Each consumer is responsible for its
 * own "is this *my* waiter" matching — task_sleep_wake is generic.
 */
void task_sleep_wake(struct task *t);

/*
 * task_kill's detach from the sleep queue (#1147). Called with
 * t->wait_lock held and t BLOCKED with wait_kind TASK_WAIT_SLEEP. Takes
 * sleep_queue_lock with a trylock (the normal order is sleep_queue_lock ->
 * wait_lock).
 * Returns TASK_DETACH_BUSY if that lock is busy (the caller retries),
 * TASK_DETACH_INCONSISTENT if t is not linked there (reported by the
 * caller, outside its locks), else unlinks t, marks it TERMINATED and
 * returns TASK_DETACH_DONE (task.h).
 */
int task_sleep_kill_detach(struct task *t);

/*
 * Initialize sleep-queue state. Called once from scheduler_init.
 */
void task_sleep_init(void);

/*
 * Set task CPU affinity.
 *
 * @task:     Task to modify
 * @cpu:      CPU ID to pin to, or CPU_AFFINITY_ANY for any CPU
 *
 * Two uses only:
 *  - a task not on a run queue yet (between task_create and
 *    scheduler_add_task): cpu_affinity and, for a CPU pin, assigned_cpu are
 *    written without any rq_lock, which is safe because nothing else can
 *    reach the task yet;
 *  - the calling task itself (coherency.c pins and unpins the shell task
 *    this way): only cpu_affinity is written. A running task's assigned_cpu
 *    names the CPU it runs on (scheduler_kill_task locks that CPU's rq_lock
 *    to mark it TERMINATED, #1147), so it is left alone; schedule()
 *    requeues the task on the CPU it ran on, which a pin to that CPU keeps.
 * assigned_cpu of a queued task must name its queue (#1241). For any other
 * live task use sched_set_task_affinity(), which moves it under the
 * run-queue locks.
 */
void task_set_affinity(struct task *task, uint32_t cpu);

/*
 * Get task CPU affinity.
 *
 * @task: Task to query
 *
 * Returns: CPU ID or CPU_AFFINITY_ANY
 */
uint32_t task_get_affinity(struct task *task);

/*
 * Set task priority.
 *
 * @task:     Task to modify
 * @priority: Priority level (0-7, higher = more important)
 *
 * Note: Priority is clamped to valid range.
 */
void task_set_priority(struct task *task, uint8_t priority);

/*
 * Get task priority.
 *
 * @task: Task to query
 *
 * Returns: Priority level (0-7)
 */
uint8_t task_get_priority(struct task *task);

/*
 * Get effective task priority (includes deadline boost).
 *
 * @task: Task to query
 *
 * Returns: Effective priority level (0-7)
 */
uint8_t task_get_effective_priority(struct task *task);

/*
 * Set task deadline.
 *
 * @task:        Task to modify
 * @deadline_ns: Absolute deadline in nanoseconds (0 = no deadline)
 */
void task_set_deadline(struct task *task, uint64_t deadline_ns);

/*
 * Get task deadline.
 *
 * @task: Task to query
 *
 * Returns: Deadline in nanoseconds (0 = no deadline)
 */
uint64_t task_get_deadline(struct task *task);

/*
 * Destroy a terminated task and free its resources.
 *
 * @task: Task to destroy (must be in TERMINATED state)
 *
 * Note: The task must have been removed from the scheduler first.
 *       If a cleanup callback is set, it will be called before
 *       freeing the task's stack.
 */
void task_destroy(struct task *task);

/*
 * task_destroy for a slot the caller recorded earlier: reclaim only if the
 * slot still holds the same occupant, i.e. task->generation still equals
 * `generation` (#1213). The run-queue zombie reaper uses it, so that a
 * slot the task's owner has already destroyed, and that task_create may
 * already have handed to a new task, is left alone. Returns 1 if it
 * reclaimed the slot, 0 if the generation no longer matched (or the task
 * was not TERMINATED).
 */
int task_destroy_gen(struct task *task, uint32_t generation);

/* Free one TASK_SLOT_ORPHAN slot. False if there is none. */
bool task_reclaim_orphan(void);

/* What a BLOCKED task waits on (task->wait_kind, #1147). */
#define TASK_WAIT_NONE       0u
#define TASK_WAIT_PI_MUTEX   1u   /* wait_obj: pi_mutex_t * */
#define TASK_WAIT_SLEEP      2u   /* wait_obj: NULL (the global sleep queue) */
#define TASK_WAIT_MSGQ_SEND  3u   /* wait_obj: struct msg_queue * (send_waiters) */
#define TASK_WAIT_MSGQ_RECV  4u   /* wait_obj: struct msg_queue * (recv_waiters) */

/* Results of the per-wait detach functions (#1147). */
#define TASK_DETACH_DONE           0   /* unlinked and TERMINATED */
#define TASK_DETACH_BUSY           1   /* the wait's lock was busy: retry */
#define TASK_DETACH_INCONSISTENT  -1   /* not linked where wait_kind says */

/*
 * Take a BLOCKED task out of its wait and mark it TERMINATED (#1147).
 * Called with t->wait_lock held through task_wait_lock_inspect() and
 * t->state read as TASK_BLOCKED; dispatches on wait_kind to the wait's
 * detach function. Returns a TASK_DETACH_* value; never prints (IRQs are
 * masked): the caller reports INCONSISTENT once, after releasing
 * wait_lock. Used by task_kill and scheduler_terminate_task.
 */
int task_detach_wait_locked(struct task *t);

/*
 * Take t->wait_lock (IRQs saved and masked) and issue a full barrier, so
 * the lock-word store is ordered before every later load (the inspector
 * side of the pattern at struct task's wait_lock). Every reader of another
 * task's state that relies on wait_lock must take it this way. Release
 * with task_wait_unlock().
 */
irq_flags_t task_wait_lock_inspect(struct task *t);
/* The same, but false (nothing held, *flags untouched) if the lock is taken.
 * For inspectors that retry with a limit: a CPU that died in an inspection
 * keeps the lock for ever (#1883). */
bool task_wait_lock_try_inspect(struct task *t, irq_flags_t *flags);
void task_wait_unlock(struct task *t, irq_flags_t flags);

/*
 * The waker side: after a store the inspectors must see (READY, a held
 * mutex count), a full barrier, then wait until t->wait_lock is free.
 * Returns with the store visible to every later inspector and every earlier
 * inspector finished (its writes visible here). Each hold it waits out is
 * short (the inspector runs with IRQs masked and takes no lock the waker
 * holds), but nothing in this wait is fair: an inspector that retries
 * could take the lock again at once. The inspectors that retry
 * (task_kill, scheduler_terminate_task, sched_set_task_affinity) call
 * task_inspect_backoff() between attempts, so the word stays free for a
 * growing interval, and give up after their own limit (1 s, 1 s and
 * SCHED_AFFINITY_TRANSIT_US). That limit bounds this wait; for
 * sched_set_task_affinity add one back-off and one last attempt (#1731).
 */
void task_wait_quiesce(struct task *t);

/*
 * An inspector's pause between two task_wait_lock_inspect() attempts that
 * found the task busy (in transit, or a wait lock held by its owner): spin
 * *delay relax instructions with no lock held, then double *delay up to
 * TASK_INSPECT_BACKOFF_MAX. Start *delay at TASK_INSPECT_BACKOFF_MIN. A
 * waker polling wait_lock in task_wait_quiesce (IRQs masked, its wait's
 * lock held) then sees the word free for longer each time instead of
 * racing a relock one instruction after the unlock (sched-1 S3 r3 critic
 * defect 4).
 */
#define TASK_INSPECT_BACKOFF_MIN  16u
#define TASK_INSPECT_BACKOFF_MAX  4096u
void task_inspect_backoff(uint32_t *delay);

/*
 * Enter a wait (#1147). Called by the current task with its wait's lock
 * held (IRQs masked), just before it links itself into that wait. Records
 * kind/obj and moves state to TASK_BLOCKED with a compare-and-swap; if the
 * task has been killed (TASK_TERMINATED) it returns false and changes only
 * wait_kind / wait_obj (meaningless outside BLOCKED): the caller must not
 * link itself, must release its wait lock and call task_die_killed().
 */
bool task_block_begin(struct task *self, uint8_t kind, void *obj);

/*
 * Leave a wait (#1147). Called by the waker with the wait's lock held, after
 * unlinking `t`: stores TASK_READY, waits out any inspector
 * (task_wait_quiesce) and clears wait_kind / wait_obj; the caller then
 * queues `t` (scheduler_wake_task*). Must be called before the wait's lock
 * is released.
 */
void task_wake_locked(struct task *t);

/*
 * The current task found itself killed at a point where it would have
 * blocked or taken a lock. It holds no lock; it switches away for good
 * (schedule() never re-queues a TERMINATED task) and its killer or the
 * zombie reaper reclaims the slot.
 */
void task_die_killed(void) __attribute__((noreturn));

/* task_kill() results. */
#define TASK_KILL_OK            0
#define TASK_KILL_REFUSED      -1   /* current task or an idle task */
#define TASK_KILL_GONE         -2   /* the slot no longer holds that task */
#define TASK_KILL_ALREADY      -3   /* already TERMINATED */
#define TASK_KILL_HOLDS_LOCK   -4   /* holds a pi_mutex: refused */
#define TASK_KILL_BUSY         -5   /* never settled in a killable state */
#define TASK_KILL_LEAKED       -6   /* terminated, but the slot was not reclaimed */
#define TASK_KILL_INCONSISTENT -7   /* BLOCKED but not linked where wait_kind says */

/*
 * Kill `t` (the `kill` shell command, #1147) and reclaim its slot.
 * `generation` is t->generation as read when the caller looked the task up;
 * a different value means the slot was reused and nothing is done.
 *
 *  - BLOCKED in a pi_mutex wait queue, the sleep queue or a message-queue
 *    wait list: unlinked from that wait under the wait's lock and marked
 *    TERMINATED, so no later unlock, deadline or send can make it READY.
 *  - READY on a run queue: dequeued and marked TERMINATED under the rq_lock.
 *  - RUNNING: marked TERMINATED under its CPU's rq_lock; it stops at its next
 *    schedule() (or at its next attempt to block or take a pi_mutex) and the
 *    reclaim waits for it to leave the CPU (task_destroy's on_cpu wait).
 *  - Holding a pi_mutex: refused (TASK_KILL_HOLDS_LOCK), because the mutex
 *    would stay owned by a destroyed slot and every later locker would block
 *    forever. Exact: pi_mutex_lock/trylock count an acquisition, then
 *    wait out an inspector and re-check for TERMINATED
 *    (task_wait_quiesce), and task_kill reads the count under wait_lock
 *    after its barrier (struct task's wait_lock).
 *
 * A READY task on no run queue is taken to be in transit between two
 * queues and retried for up to 1 s, then TASK_KILL_BUSY. That includes a
 * task created but never added to a run queue: it belongs to its creator,
 * which still holds the pointer and will queue or destroy it, so kill
 * leaves it alone rather than reclaim a slot the creator is about to queue.
 *
 * Returns a TASK_KILL_* value. Must not be called with any spinlock held.
 */
int task_kill(struct task *t, uint32_t generation);

/*
 * Set task cleanup callback.
 *
 * The cleanup function will be called when the task is destroyed.
 * This is useful for freeing resources associated with the task,
 * such as ELF segment memory.
 *
 * @task:        Task to modify
 * @cleanup:     Cleanup function (or NULL to clear)
 * @cleanup_arg: Argument passed to cleanup function
 */
void task_set_cleanup(struct task *task, task_cleanup_t cleanup, void *cleanup_arg);

#if defined(ENABLE_BOOT_TESTS)
/*
 * Test helper (#1193): address of `cpu`'s current-task slot, so
 * test_nc_axis.c can check which mapping (NC block or cacheable)
 * holds it. NULL for an out-of-range CPU.
 */
const volatile void *task_current_slot_addr(uint32_t cpu);
#endif

#endif /* TASK_H */
